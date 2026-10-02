#define NOMINMAX

#include "YequModOverlay.hpp"

#include <windows.h>
#include <winternl.h>
#include <bcrypt.h>
#include <MinHook.h>
#include <json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace yequ::overlay {

struct YequModOverlay::State {
    struct Payload {
        std::filesystem::path path{};
        std::array<std::uint8_t, 32> sha256{};
        std::uint64_t size{};
    };

    struct FileEntry {
        Payload payload{};
        std::wstring logical{};
        mutable std::once_flag verify_once{};
        mutable bool verified{false};
        mutable BY_HANDLE_FILE_INFORMATION identity{};
    };

    struct PakEntry {
        PrivatePak public_view{};
        std::shared_ptr<FileEntry> payload{};
    };

    std::wstring root{};
    std::string game_id{};
    std::string exe_name{};
    std::string revision{};
    std::filesystem::path manifest{};
    std::unordered_map<std::wstring, std::shared_ptr<FileEntry>> files{};
    std::unordered_map<std::wstring, std::shared_ptr<FileEntry>> targets{};
    std::unordered_map<std::wstring, std::shared_ptr<PakEntry>> paks_by_path{};
    std::vector<PrivatePak> paks{};
};

namespace {

using json = nlohmann::json;

constexpr std::uint64_t kMaxManifestBytes = 32ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxEntries = 200'000;
constexpr std::size_t kMaxPakEntries = 31;
constexpr std::size_t kMaxPathChars = 32'767;
constexpr std::size_t kMaxMetadataStringChars = 4'096;
constexpr std::size_t kPayloadReadChunk = 1024U * 1024U;

constexpr wchar_t kManifestRelative[] = L"yequmodmanager\\re-engine\\state\\active-overlay.json";
constexpr wchar_t kOverlayRelativePrefix[] = L"yequmodmanager/re-engine/library/";

thread_local bool g_hook_recursion = false;
std::atomic<YequModOverlay*> g_hook_overlay{nullptr};
std::atomic<std::uint32_t> g_logged_hits{0};

struct HookRecursionGuard final {
    bool entered{false};

    HookRecursionGuard() noexcept {
        if (!g_hook_recursion) {
            g_hook_recursion = true;
            entered = true;
        }
    }

    ~HookRecursionGuard() {
        if (entered) {
            g_hook_recursion = false;
        }
    }

    explicit operator bool() const noexcept { return entered; }
};

void assign_error(std::string& target, std::string_view message) noexcept {
    try {
        target.assign(message.data(), message.size());
    } catch (...) {
        try {
            target = "overlay initialization failed";
        } catch (...) {
        }
    }
}

void debug_trace(std::wstring_view message) noexcept {
    try {
        std::wstring line{L"[YequModOverlay] "};
        line.append(message);
        line.push_back(L'\n');
        OutputDebugStringW(line.c_str());
    } catch (...) {
    }
}

bool is_control(wchar_t c) noexcept {
    return c < 0x20 || c == 0x7F;
}

bool is_hex_lower(wchar_t c) noexcept {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
}

bool is_hex_lower(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

bool is_drive_absolute(std::wstring_view value) noexcept {
    return value.size() >= 3 &&
        ((value[0] >= L'a' && value[0] <= L'z') || (value[0] >= L'A' && value[0] <= L'Z')) &&
        value[1] == L':' && (value[2] == L'\\' || value[2] == L'/');
}

bool is_unc_absolute(std::wstring_view value) noexcept {
    return value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\';
}

bool is_native_absolute(std::wstring_view value) noexcept {
    return value.size() >= 4 && value[0] == L'\\' && value[1] == L'?' && value[2] == L'?' && value[3] == L'\\';
}

bool is_absolute_path(std::wstring_view value) noexcept {
    return is_drive_absolute(value) || is_unc_absolute(value) || is_native_absolute(value);
}

std::wstring strip_nt_dos_prefix(std::wstring_view value) {
    if (value.starts_with(L"\\\\?\\UNC\\") || value.starts_with(L"\\??\\UNC\\")) {
        return L"\\\\" + std::wstring{value.substr(8)};
    }
    if (value.starts_with(L"\\\\?\\")) {
        return std::wstring{value.substr(4)};
    }
    if (value.starts_with(L"\\??\\")) {
        return std::wstring{value.substr(4)};
    }

    if (value.starts_with(L"\\DosDevices\\")) {
        return std::wstring{value.substr(12)};
    }

    return std::wstring{value};
}

std::optional<std::wstring> utf8_to_wide(std::string_view value) {
    if (value.empty() || value.size() > kMaxPathChars) {
        return std::nullopt;
    }

    if (value.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }

    const auto length = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0);

    if (length <= 0 || length > static_cast<int>(kMaxPathChars)) {
        return std::nullopt;
    }

    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            result.data(),
            length) != length) {
        return std::nullopt;
    }

    return result;
}

std::string wide_to_utf8(std::wstring_view value) noexcept {
    try {
        if (value.empty()) return {};
        const auto length = WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            nullptr,
            0,
            nullptr,
            nullptr);
        if (length <= 0) return {};
        std::string result(static_cast<std::size_t>(length), '\0');
        if (WideCharToMultiByte(
                CP_UTF8,
                WC_ERR_INVALID_CHARS,
                value.data(),
                static_cast<int>(value.size()),
                result.data(),
                length,
                nullptr,
                nullptr) != length) {
            return {};
        }
        return result;
    } catch (...) {
        return {};
    }
}

std::wstring lower_ordinal(std::wstring value) {
    if (value.empty()) {
        return value;
    }

    const auto length = static_cast<int>(std::min<std::size_t>(value.size(), std::numeric_limits<int>::max()));
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(), length, value.data(), length, nullptr, nullptr, 0) != length) {
        for (auto& c : value) {
            if (c >= L'A' && c <= L'Z') {
                c = static_cast<wchar_t>(c + (L'a' - L'A'));
            }
        }
    }

    return value;
}

bool equal_ordinal_ci(std::wstring_view left, std::wstring_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }

    return CompareStringOrdinal(
               left.data(),
               static_cast<int>(left.size()),
               right.data(),
               static_cast<int>(right.size()),
               TRUE) == CSTR_EQUAL;
}

bool starts_with_ordinal_ci(std::wstring_view value, std::wstring_view prefix) noexcept {
    if (value.size() < prefix.size()) {
        return false;
    }

    return equal_ordinal_ci(value.substr(0, prefix.size()), prefix);
}

bool is_safe_segment(std::wstring_view segment) noexcept try {
    if (segment.empty() || segment == L"." || segment == L"..") {
        return false;
    }

    if (segment.back() == L'.' || segment.back() == L' ') {
        return false;
    }

    for (const auto c : segment) {
        if (is_control(c) || c == L':' || c == L'\\' || c == L'/' ||
            c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|') {
            return false;
        }
    }

    const auto upper = lower_ordinal(std::wstring{segment});
    if (upper == L"con" || upper == L"prn" || upper == L"aux" || upper == L"nul") {
        return false;
    }

    if (upper.size() == 4 && (upper.starts_with(L"com") || upper.starts_with(L"lpt")) &&
        upper[3] >= L'1' && upper[3] <= L'9') {
        return false;
    }

    return true;
} catch (...) { return false; }

bool validate_relative_manifest_path(std::wstring_view value) noexcept {
    if (value.empty() || value.size() > kMaxPathChars || value.front() == L'/' || value.back() == L'/' ||
        value.find(L'\\') != std::wstring_view::npos) {
        return false;
    }

    std::size_t begin = 0;
    while (begin < value.size()) {
        const auto end = value.find(L'/', begin);
        const auto length = end == std::wstring_view::npos ? value.size() - begin : end - begin;
        if (!is_safe_segment(value.substr(begin, length))) {
            return false;
        }

        if (end == std::wstring_view::npos) {
            break;
        }

        begin = end + 1;
        if (begin == value.size()) {
            return false;
        }
    }

    return true;
}

bool validate_runtime_relative_path(std::wstring value, std::wstring& canonical) noexcept {
    if (value.empty() || value.size() > kMaxPathChars) {
        return false;
    }

    for (auto& c : value) {
        if (is_control(c) || c == L':') {
            return false;
        }
        if (c == L'\\') {
            c = L'/';
        }
    }

    if (!validate_relative_manifest_path(value)) {
        return false;
    }

    if (!starts_with_ordinal_ci(value, L"natives/")) {
        return false;
    }

    canonical = std::move(value);
    return true;
}

std::optional<std::wstring> full_path(std::wstring value) {
    value = strip_nt_dos_prefix(value);
    if (value.empty()) {
        return std::nullopt;
    }

    std::vector<wchar_t> buffer(512);
    for (;;) {
        const auto length = GetFullPathNameW(value.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
        if (length == 0) {
            return std::nullopt;
        }
        if (length < buffer.size()) {
            return std::wstring{buffer.data(), length};
        }
        if (buffer.size() >= kMaxPathChars + 1) {
            return std::nullopt;
        }
        buffer.resize(std::min<std::size_t>(buffer.size() * 2, kMaxPathChars + 1));
    }
}

std::optional<std::wstring> current_executable_name() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return std::nullopt;
        if (length < buffer.size() - 1) {
            std::wstring full{buffer.data(), length};
            const auto slash = full.find_last_of(L"\\/");
            return slash == std::wstring::npos ? full : full.substr(slash + 1);
        }
        if (buffer.size() >= kMaxPathChars + 1) return std::nullopt;
        buffer.resize(std::min<std::size_t>(buffer.size() * 2, kMaxPathChars + 1));
    }
}

bool path_contained(std::wstring_view root, std::wstring_view candidate) noexcept {
    if (!starts_with_ordinal_ci(candidate, root)) {
        return false;
    }

    if (candidate.size() == root.size()) {
        return true;
    }

    return candidate[root.size()] == L'\\' || candidate[root.size()] == L'/';
}

std::wstring trim_trailing_separators(std::wstring value) {
    while (value.size() > 3 && !value.empty() && (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    return value;
}

bool no_reparse_components(std::wstring_view full) noexcept try {
    // Drive roots (C:\) and UNC roots are handled by walking the complete
    // string.  A missing component is rejected; callers use this only for
    // files that must already exist.
    std::wstring current;
    current.reserve(full.size());
    std::size_t position = 0;

    if (is_drive_absolute(full)) {
        current.assign(full.substr(0, 3));
        position = 3;
    } else if (is_unc_absolute(full)) {
        const std::size_t server_begin = 2;
        const auto server_end = full.find_first_of(L"\\/", server_begin);
        if (server_end == std::wstring_view::npos || server_end == server_begin) return false;
        const auto share_begin = server_end + 1;
        const auto share_end = full.find_first_of(L"\\/", share_begin);
        if (share_end == std::wstring_view::npos || share_end == share_begin) return false;
        current.assign(full.substr(0, share_end));
        position = share_end;
    } else {
        return false;
    }

    auto check = [](std::wstring_view path) {
        const auto attributes = GetFileAttributesW(std::wstring{path}.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
    };

    if (!check(current)) {
        return false;
    }

    while (position < full.size()) {
        while (position < full.size() && (full[position] == L'\\' || full[position] == L'/')) {
            ++position;
        }
        if (position >= full.size()) {
            break;
        }

        const auto end = full.find_first_of(L"\\/", position);
        const auto count = end == std::wstring_view::npos ? full.size() - position : end - position;
        const auto segment = full.substr(position, count);
        if (!is_safe_segment(segment)) {
            return false;
        }

        if (!current.empty() && current.back() != L'\\') {
            current.push_back(L'\\');
        }
        current.append(segment);
        if (!check(current)) {
            return false;
        }

        position = end == std::wstring_view::npos ? full.size() : end + 1;
    }

    return true;
} catch (...) { return false; }

// The fork normally gets wil::unique_handle transitively.  Keep the module
// independent of that optional utility by using a tiny local RAII wrapper.
struct HandleGuard final {
    HANDLE value{INVALID_HANDLE_VALUE};
    ~HandleGuard() {
        if (value != INVALID_HANDLE_VALUE && value != nullptr) {
            CloseHandle(value);
        }
    }
    HANDLE get() const noexcept { return value; }
    explicit operator bool() const noexcept { return value != INVALID_HANDLE_VALUE && value != nullptr; }
};

bool regular_file_with_size_local(std::wstring_view path, std::uint64_t expected_size) noexcept try {
    const auto attributes = GetFileAttributesW(std::wstring{path}.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }

    HandleGuard handle{
        CreateFileW(
            std::wstring{path}.c_str(),
            FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr)};
    if (!handle) {
        return false;
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle.get(), &size) || size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) != expected_size) {
        return false;
    }

    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(handle.get(), &information)) {
        return false;
    }

    return (information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
} catch (...) { return false; }

bool parse_sha256(std::string_view text, std::array<std::uint8_t, 32>& output) noexcept {
    if (text.size() != 64) {
        return false;
    }

    for (std::size_t i = 0; i < output.size(); ++i) {
        const auto high = text[i * 2];
        const auto low = text[i * 2 + 1];
        if (!is_hex_lower(high) || !is_hex_lower(low)) {
            return false;
        }

        auto nibble = [](char c) -> std::uint8_t {
            if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
            return static_cast<std::uint8_t>(c - 'a' + 10);
        };
        output[i] = static_cast<std::uint8_t>((nibble(high) << 4U) | nibble(low));
    }

    return true;
}

std::optional<std::vector<std::uint8_t>> read_manifest_bytes(std::wstring_view path) {
    HandleGuard handle{
        CreateFileW(
            std::wstring{path}.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr)};
    if (!handle) {
        return std::nullopt;
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle.get(), &size) || size.QuadPart <= 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > kMaxManifestBytes) {
        return std::nullopt;
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto remaining = bytes.size() - offset;
        const auto request = static_cast<DWORD>(std::min<std::size_t>(remaining, 1024U * 1024U));
        DWORD read = 0;
        if (!ReadFile(handle.get(), bytes.data() + offset, request, &read, nullptr) || read == 0) {
            return std::nullopt;
        }
        offset += read;
    }

    return bytes;
}

std::optional<std::wstring> json_string(const json& object, const char* key, std::size_t max_size = kMaxMetadataStringChars) {
    if (!object.is_object() || !object.contains(key) || !object.at(key).is_string()) {
        return std::nullopt;
    }

    const auto& value = object.at(key).get_ref<const std::string&>();
    if (value.empty() || value.size() > max_size) {
        return std::nullopt;
    }

    return utf8_to_wide(value);
}

bool validate_metadata_name(std::wstring_view value, bool executable_name) noexcept {
    if (value.empty() || value.size() > kMaxMetadataStringChars) {
        return false;
    }

    for (const auto c : value) {
        if (is_control(c) || c == L'/' || c == L'\\' || c == L':') {
            return false;
        }
    }

    if (executable_name && !value.ends_with(L".exe") && !value.ends_with(L".EXE")) {
        return false;
    }

    return true;
}

bool get_unsigned_size(const json& object, const char* key, std::uint64_t& value) noexcept {
    if (!object.is_object() || !object.contains(key) || !object.at(key).is_number_unsigned()) {
        return false;
    }

    try {
        value = object.at(key).get<std::uint64_t>();
        return true;
    } catch (...) {
        return false;
    }
}

bool target_has_guid_and_suffix(
    std::wstring_view target,
    std::wstring_view kind,
    std::wstring_view suffix,
    std::wstring& guid) {
    // Files below natives can contain additional path segments.  PAKs are
    // intentionally one basename below paks so mount aliases cannot hide a
    // second directory traversal.
    std::vector<std::wstring_view> segments;
    std::size_t begin = 0;
    while (begin < target.size()) {
        const auto end = target.find(L'/', begin);
        const auto count = end == std::wstring_view::npos ? target.size() - begin : end - begin;
        segments.push_back(target.substr(begin, count));
        if (end == std::wstring_view::npos) break;
        begin = end + 1;
    }

    if (segments.size() < 6 || segments[0] != L"yequmodmanager" || segments[1] != L"re-engine" ||
        segments[2] != L"library" || segments[4] != kind) {
        return false;
    }

    if (segments[3].size() != 32 || !std::all_of(segments[3].begin(), segments[3].end(), [](wchar_t c) { return is_hex_lower(c); })) {
        return false;
    }

    if (kind == L"paks" && segments.size() != 6) {
        return false;
    }

    if (!suffix.empty()) {
        if (segments.size() < 6) return false;
        std::wstring actual;
        for (std::size_t i = 4; i < segments.size(); ++i) {
            if (!actual.empty()) actual.push_back(L'/');
            actual.append(segments[i]);
        }
        if (!equal_ordinal_ci(actual, suffix)) {
            return false;
        }
    }

    guid.assign(segments[3]);
    return true;
}

bool is_valid_pak_mount(std::wstring_view mount) noexcept {
    constexpr std::wstring_view base_prefix = L"re_chunk_000.pak.patch_";
    constexpr std::wstring_view sub_prefix = L"re_chunk_000.pak.sub_000.pak.patch_";
    constexpr std::wstring_view suffix = L".pak";
    const auto prefix = mount.starts_with(sub_prefix) ? sub_prefix : base_prefix;
    if (!mount.starts_with(prefix) || !mount.ends_with(suffix)) {
        return false;
    }

    const auto number = mount.substr(prefix.size(), mount.size() - prefix.size() - suffix.size());
    if (number.size() != 3 || !std::all_of(number.begin(), number.end(), [](wchar_t c) {
        return c >= L'0' && c <= L'9';
    })) {
        return false;
    }

    const auto patch_number = (number[0] - L'0') * 100 + (number[1] - L'0') * 10 + (number[2] - L'0');
    return patch_number >= 1 && patch_number <= 31;
}

std::wstring make_target_path(std::wstring_view root, std::wstring_view target) {
    std::wstring result{root};
    if (!result.empty() && result.back() != L'\\') {
        result.push_back(L'\\');
    }
    for (const auto c : target) {
        result.push_back(c == L'/' ? L'\\' : c);
    }
    return result;
}

std::optional<std::wstring> source_path_from_input(const YequModOverlay::State& state, std::wstring_view value) {
    if (!is_absolute_path(value)) {
        std::wstring canonical;
        if (!validate_runtime_relative_path(std::wstring{value}, canonical)) {
            return std::nullopt;
        }
        return canonical;
    }

    auto absolute = full_path(std::wstring{value});
    if (!absolute) {
        return std::nullopt;
    }

    auto root_natives = state.root + L"\\natives";
    auto normalized_root_natives = full_path(root_natives);
    if (!normalized_root_natives) {
        return std::nullopt;
    }
    *normalized_root_natives = trim_trailing_separators(std::move(*normalized_root_natives));

    if (!path_contained(*normalized_root_natives, *absolute) || absolute->size() <= normalized_root_natives->size() + 1) {
        return std::nullopt;
    }

    std::wstring relative = L"natives/";
    relative.append(absolute->substr(normalized_root_natives->size() + 1));
    std::replace(relative.begin(), relative.end(), L'\\', L'/');

    std::wstring canonical;
    if (!validate_runtime_relative_path(std::move(relative), canonical)) {
        return std::nullopt;
    }
    return canonical;
}

std::wstring absolute_key(std::wstring value) {
    std::replace(value.begin(), value.end(), L'/', L'\\');
    return lower_ordinal(std::move(value));
}

std::optional<std::array<std::uint8_t, 32>> calculate_sha256(std::wstring_view path) noexcept try {
    HandleGuard file{
        CreateFileW(
            std::wstring{path}.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr)};
    if (!file) {
        return std::nullopt;
    }

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::vector<std::uint8_t> object;
    std::array<std::uint8_t, 32> result{};

    auto cleanup = [&]() noexcept {
        if (hash != nullptr) {
            BCryptDestroyHash(hash);
            hash = nullptr;
        }
        if (algorithm != nullptr) {
            BCryptCloseAlgorithmProvider(algorithm, 0);
            algorithm = nullptr;
        }
    };

    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return std::nullopt;
    }

    struct Cleanup { decltype(cleanup)& run; ~Cleanup() { run(); } } cleanup_guard{cleanup};
    DWORD object_length = 0;
    DWORD result_length = 0;
    if (BCryptGetProperty(
            algorithm,
            BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&object_length),
            sizeof(object_length),
            &result_length,
            0) != 0 || object_length == 0) {
        cleanup();
        return std::nullopt;
    }

    object.resize(object_length);
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_length, nullptr, 0, 0) != 0) {
        cleanup();
        return std::nullopt;
    }

    std::vector<std::uint8_t> buffer(kPayloadReadChunk);
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            cleanup();
            return std::nullopt;
        }
        if (read == 0) {
            break;
        }
        if (BCryptHashData(hash, buffer.data(), read, 0) != 0) {
            cleanup();
            return std::nullopt;
        }
    }

    if (BCryptFinishHash(hash, result.data(), static_cast<ULONG>(result.size()), 0) != 0) {
        cleanup();
        return std::nullopt;
    }

    cleanup();
    return result;
} catch (...) { return std::nullopt; }

bool verify_payload(const YequModOverlay::State::Payload& payload) noexcept {
    if (!regular_file_with_size_local(payload.path.native(), payload.size)) {
        return false;
    }

    const auto actual = calculate_sha256(payload.path.native());
    return actual.has_value() && std::equal(actual->begin(), actual->end(), payload.sha256.begin());
}

bool verify_file_entry(const std::shared_ptr<YequModOverlay::State::FileEntry>& entry) noexcept {
    try {
        const auto& path = entry->payload.path;
        if (!no_reparse_components(path.native())) return false;
        HandleGuard handle{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION current{};
        if (!handle || !GetFileInformationByHandle(handle.get(), &current) ||
            (current.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) return false;
        std::call_once(entry->verify_once, [&]() {
            entry->verified = verify_payload(entry->payload);
            entry->identity = current;
        });
        const auto& known = entry->identity;
        return entry->verified && current.dwVolumeSerialNumber == known.dwVolumeSerialNumber &&
            current.nFileIndexHigh == known.nFileIndexHigh && current.nFileIndexLow == known.nFileIndexLow &&
            current.nFileSizeHigh == known.nFileSizeHigh && current.nFileSizeLow == known.nFileSizeLow &&
            current.ftLastWriteTime.dwHighDateTime == known.ftLastWriteTime.dwHighDateTime &&
            current.ftLastWriteTime.dwLowDateTime == known.ftLastWriteTime.dwLowDateTime;
    } catch (...) { return false; }
}

std::wstring to_nt_absolute_path(std::wstring value) {
    value = strip_nt_dos_prefix(value);
    if (value.starts_with(L"\\\\?\\UNC\\")) {
        value.erase(0, 8);
        value.insert(0, L"\\??\\UNC\\");
        return value;
    }
    if (value.starts_with(L"\\\\?\\")) {
        value.erase(0, 4);
        value.insert(0, L"\\??\\");
        return value;
    }
    if (is_unc_absolute(value)) {
        value.erase(0, 2);
        value.insert(0, L"\\??\\UNC\\");
        return value;
    }
    if (is_drive_absolute(value)) {
        value.insert(0, L"\\??\\");
        return value;
    }
    return {};
}

bool win32_read_only_open(DWORD desired_access, DWORD creation_disposition, DWORD flags) noexcept {
    constexpr DWORD write_access = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA |
        FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC | WRITE_OWNER;
    return (desired_access & write_access) == 0 && creation_disposition == OPEN_EXISTING &&
        (flags & FILE_FLAG_DELETE_ON_CLOSE) == 0;
}

bool nt_read_only_open(ACCESS_MASK desired_access, ULONG create_disposition, ULONG create_options) noexcept {
    constexpr ACCESS_MASK write_access = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA |
        FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC | WRITE_OWNER;
    return (desired_access & write_access) == 0 && create_disposition == FILE_OPEN &&
        (create_options & FILE_DELETE_ON_CLOSE) == 0;
}

using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFile2Fn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD, LPCREATEFILE2_EXTENDED_PARAMETERS);
using GetFileAttributesWFn = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesAFn = DWORD(WINAPI*)(LPCSTR);
using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetFileAttributesExAFn = BOOL(WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using NtCreateFileFn = NTSTATUS(NTAPI*)(
    PHANDLE,
    ACCESS_MASK,
    POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK,
    PLARGE_INTEGER,
    ULONG,
    ULONG,
    ULONG,
    ULONG,
    PVOID,
    ULONG);

std::optional<std::wstring> ansi_to_wide(LPCSTR value) noexcept try {
    if (value == nullptr) {
        return std::nullopt;
    }
    const auto length = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, value, -1, nullptr, 0);
    if (length <= 1 || length > static_cast<int>(kMaxPathChars + 1)) {
        return std::nullopt;
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, value, -1, result.data(), length) <= 0) {
        return std::nullopt;
    }
    result.resize(static_cast<std::size_t>(length - 1));
    return result;
} catch (...) { return std::nullopt; }


std::optional<std::filesystem::path> resolve_from_state(const std::shared_ptr<const YequModOverlay::State>& state, std::wstring_view value) noexcept {
    try {
        if (!state || value.empty()) return std::nullopt;
        const auto logical = source_path_from_input(*state, value);
        if (!logical) return std::nullopt;
        const auto it = state->files.find(lower_ordinal(*logical));
        if (it == state->files.end() || !it->second || !verify_file_entry(it->second)) return std::nullopt;
        return it->second->payload.path;
    } catch (...) { return std::nullopt; }
}

std::optional<std::wstring> pak_key_from_input(const YequModOverlay::State& state, std::wstring_view value) {
    if (value.empty()) return std::nullopt;
    std::wstring absolute;
    if (is_absolute_path(value)) {
        const auto full = full_path(std::wstring{value});
        if (!full || !path_contained(state.root, *full)) return std::nullopt;
        absolute = *full;
    } else {
        auto relative = std::wstring{value};
        std::replace(relative.begin(), relative.end(), L'\\', L'/');
        if (!validate_relative_manifest_path(relative)) return std::nullopt;
        const auto full = full_path(make_target_path(state.root, relative));
        if (!full || !path_contained(state.root, *full)) return std::nullopt;
        absolute = *full;
    }
    return absolute_key(std::move(absolute));
}

void trace_hit(const YequModOverlay::State& state, std::wstring_view logical, const std::filesystem::path& target) noexcept;

} // namespace


namespace {

bool validate_payload_target(
    std::wstring_view root,
    std::wstring_view target,
    std::wstring_view logical,
    std::uint64_t expected_size,
    std::wstring& guid,
    std::filesystem::path& absolute) {
    if (!validate_relative_manifest_path(target) || !starts_with_ordinal_ci(target, kOverlayRelativePrefix) ||
        !target_has_guid_and_suffix(target, L"natives", logical, guid)) {
        return false;
    }

    const auto path = make_target_path(root, target);
    auto normalized = full_path(path);
    if (!normalized || !path_contained(root, *normalized) || !no_reparse_components(*normalized) ||
        !regular_file_with_size_local(*normalized, expected_size)) {
        return false;
    }

    absolute = std::filesystem::path{*normalized};
    return true;
}

bool validate_pak_target(
    std::wstring_view root,
    std::wstring_view target,
    std::uint64_t expected_size,
    std::wstring& guid,
    std::filesystem::path& absolute) {
    if (!validate_relative_manifest_path(target) || !starts_with_ordinal_ci(target, kOverlayRelativePrefix) ||
        !target_has_guid_and_suffix(target, L"paks", std::wstring_view{}, guid)) {
        return false;
    }

    const auto path = make_target_path(root, target);
    auto normalized = full_path(path);
    if (!normalized || !path_contained(root, *normalized) || !no_reparse_components(*normalized) ||
        !regular_file_with_size_local(*normalized, expected_size)) {
        return false;
    }

    absolute = std::filesystem::path{*normalized};
    return true;
}

std::shared_ptr<YequModOverlay::State> parse_state(
    const std::wstring& root,
    const std::filesystem::path& manifest,
    const std::vector<std::uint8_t>& bytes,
    std::string& error) {
    json document;
    try {
        const auto* data = reinterpret_cast<const char*>(bytes.data());
        document = json::parse(std::string_view{data, bytes.size()}, nullptr, true, true);
    } catch (const std::exception& exception) {
        assign_error(error, std::string{"manifest JSON: "} + exception.what());
        return nullptr;
    } catch (...) {
        assign_error(error, "manifest JSON parse failed");
        return nullptr;
    }

    if (!document.is_object() || !document.contains("schema") || !document.at("schema").is_number_integer() ||
        document.at("schema").get<int>() != 1 || !document.contains("files") || !document.at("files").is_array() ||
        !document.contains("paks") || !document.at("paks").is_array()) {
        assign_error(error, "manifest schema must be 1 with files and paks arrays");
        return nullptr;
    }

    const auto game_id = json_string(document, "gameId");
    const auto exe_name = json_string(document, "exeName");
    const auto revision = json_string(document, "revision", 64);
    if (!game_id || !exe_name || !revision || !validate_metadata_name(*game_id, false) ||
        !validate_metadata_name(*exe_name, true) || revision->size() != 64 ||
        !std::all_of(revision->begin(), revision->end(), [](wchar_t c) { return is_hex_lower(c); })) {
        assign_error(error, "manifest metadata is invalid");
        return nullptr;
    }

    const auto running_executable = current_executable_name();
    if (!running_executable || !equal_ordinal_ci(*running_executable, *exe_name)) {
        assign_error(error, "manifest exeName does not match the running executable");
        return nullptr;
    }

    const auto& files = document.at("files");
    const auto& paks = document.at("paks");
    if (files.size() > kMaxEntries || paks.size() > kMaxPakEntries) {
        assign_error(error, "manifest entry limit exceeded");
        return nullptr;
    }

    auto state = std::make_shared<YequModOverlay::State>();
    state->root = root;
    state->manifest = manifest;
    state->game_id = document.at("gameId").get<std::string>();
    state->exe_name = document.at("exeName").get<std::string>();
    state->revision = document.at("revision").get<std::string>();
    state->files.reserve(files.size());
    state->targets.reserve(files.size() + paks.size());
    state->paks_by_path.reserve(paks.size());
    state->paks.reserve(paks.size());

    std::unordered_set<std::wstring> target_keys;
    std::unordered_set<std::wstring> mount_keys;
    target_keys.reserve(files.size() + paks.size());
    mount_keys.reserve(paks.size());

    for (const auto& item : files) {
        if (!item.is_object()) {
            assign_error(error, "file entry is not an object");
            return nullptr;
        }

        const auto logical_utf8 = json_string(item, "path");
        const auto target_utf8 = json_string(item, "target");
        if (!logical_utf8 || !target_utf8 || !starts_with_ordinal_ci(*logical_utf8, L"natives/") ||
            !validate_relative_manifest_path(*logical_utf8) || !validate_relative_manifest_path(*target_utf8)) {
            assign_error(error, "invalid native file path");
            return nullptr;
        }

        const auto sha_text = item.contains("sha256") && item.at("sha256").is_string()
            ? item.at("sha256").get<std::string>()
            : std::string{};
        std::array<std::uint8_t, 32> sha{};
        if (!parse_sha256(sha_text, sha)) {
            assign_error(error, "invalid native file sha256");
            return nullptr;
        }

        std::uint64_t size = 0;
        if (!get_unsigned_size(item, "size", size)) {
            assign_error(error, "invalid native file size");
            return nullptr;
        }

        std::wstring guid;
        std::filesystem::path absolute;
        if (!validate_payload_target(root, *target_utf8, *logical_utf8, size, guid, absolute)) {
            assign_error(error, "native file target failed containment or size checks");
            return nullptr;
        }

        const auto logical_key = lower_ordinal(*logical_utf8);
        const auto target_key = absolute_key(absolute.wstring());
        if (!state->files.emplace(logical_key, nullptr).second || !target_keys.insert(target_key).second) {
            assign_error(error, "duplicate native logical or target path");
            return nullptr;
        }

        auto entry = std::make_shared<YequModOverlay::State::FileEntry>();
        entry->logical = *logical_utf8;
        entry->payload.path = absolute;
        entry->payload.sha256 = sha;
        entry->payload.size = size;
        state->files[logical_key] = entry;
        state->targets[target_key] = entry;
    }

    for (const auto& item : paks) {
        if (!item.is_object()) {
            assign_error(error, "PAK entry is not an object");
            return nullptr;
        }

        const auto target_utf8 = json_string(item, "path");
        const auto mount_utf8 = json_string(item, "mount");
        if (!target_utf8 || !mount_utf8 || !validate_relative_manifest_path(*target_utf8) ||
            !is_valid_pak_mount(*mount_utf8)) {
            assign_error(error, "invalid PAK path or mount");
            return nullptr;
        }

        const auto sha_text = item.contains("sha256") && item.at("sha256").is_string()
            ? item.at("sha256").get<std::string>()
            : std::string{};
        std::array<std::uint8_t, 32> sha{};
        if (!parse_sha256(sha_text, sha)) {
            assign_error(error, "invalid PAK sha256");
            return nullptr;
        }

        std::uint64_t size = 0;
        if (!get_unsigned_size(item, "size", size)) {
            assign_error(error, "invalid PAK size");
            return nullptr;
        }

        std::wstring guid;
        std::filesystem::path absolute;
        if (!validate_pak_target(root, *target_utf8, size, guid, absolute)) {
            assign_error(error, "PAK target failed containment or size checks");
            return nullptr;
        }

        const auto target_key = absolute_key(absolute.wstring());
        const auto mount_key = lower_ordinal(*mount_utf8);
        if (!target_keys.insert(target_key).second || !mount_keys.insert(mount_key).second) {
            assign_error(error, "duplicate PAK target or mount");
            return nullptr;
        }

        auto payload = std::make_shared<YequModOverlay::State::FileEntry>();
        payload->payload.path = absolute;
        payload->payload.sha256 = sha;
        payload->payload.size = size;

        auto pak = std::make_shared<YequModOverlay::State::PakEntry>();
        pak->payload = payload;
        pak->public_view.path = absolute;
        pak->public_view.mount = *mount_utf8;
        state->paks.push_back(pak->public_view);
        state->paks_by_path[target_key] = pak;
        state->targets[target_key] = payload;
        // PAKs are injected before any resolver lookup, so verify them eagerly.
        if (!verify_file_entry(payload)) {
            assign_error(error, "private PAK payload hash mismatch");
            return nullptr;
        }
    }

    return state;
}

} // namespace

// Hook storage is kept out of the public header so the integration surface
// stays small. Each callback retains storage and immutable state independently
// of the lifetime of its owning overlay instance.
struct HookStorage final {
    // Every callback retains both the immutable index and its trampolines.
    std::shared_ptr<const YequModOverlay::State> state{};
    struct Hook final {
        LPVOID target{};
        LPVOID destination{};
        LPVOID original{};
        bool created{false};
        bool enabled{false};

        bool create() noexcept {
            if (target == nullptr || destination == nullptr) return false;
            const auto status = MH_CreateHook(target, destination, &original);
            created = status == MH_OK;
            return created;
        }

        bool enable() noexcept {
            if (!created || original == nullptr) return false;
            const auto status = MH_EnableHook(target);
            enabled = status == MH_OK;
            return enabled;
        }

        void disable() noexcept {
            if (enabled && (MH_DisableHook(target) == MH_OK)) enabled = false;
        }

        void remove() noexcept {
            disable();
            if (created) {
                (void)MH_RemoveHook(target);
                created = false;
                original = nullptr;
            }
        }

        ~Hook() { remove(); }

        template <typename Function>
        Function original_as() const noexcept {
            return reinterpret_cast<Function>(original);
        }
    };

    std::unique_ptr<Hook> create_file_w{};
    std::unique_ptr<Hook> create_file_a{};
    std::unique_ptr<Hook> create_file_2{};
    std::unique_ptr<Hook> get_attributes_w{};
    std::unique_ptr<Hook> get_attributes_a{};
    std::unique_ptr<Hook> get_attributes_ex_w{};
    std::unique_ptr<Hook> get_attributes_ex_a{};
    std::unique_ptr<Hook> nt_create_file{};

    void disable_all() noexcept {
        // Keep the trampoline alive while every detour is disabled.  The
        // callback dispatches through this storage during rollback.
        if (create_file_w) create_file_w->disable();
        if (create_file_a) create_file_a->disable();
        if (create_file_2) create_file_2->disable();
        if (get_attributes_w) get_attributes_w->disable();
        if (get_attributes_a) get_attributes_a->disable();
        if (get_attributes_ex_w) get_attributes_ex_w->disable();
        if (get_attributes_ex_a) get_attributes_ex_a->disable();
        if (nt_create_file) nt_create_file->disable();
    }
};

// The private implementation map is keyed by object address to avoid adding
// hook-library types to the public ABI.  The map is touched only by the owning
// thread during early initialization and teardown.
std::mutex g_hook_storage_mutex;
std::unordered_map<YequModOverlay*, std::shared_ptr<HookStorage>> g_hook_storage;
std::once_flag g_minhook_once;
bool g_minhook_ready{false};

bool ensure_minhook() noexcept {
    std::call_once(g_minhook_once, []() noexcept {
        const auto status = MH_Initialize();
        g_minhook_ready = status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED;
    });
    return g_minhook_ready;
}

namespace {

std::shared_ptr<HookStorage> hooks_for(YequModOverlay* overlay) noexcept {
    std::scoped_lock lock{g_hook_storage_mutex};
    const auto it = g_hook_storage.find(overlay);
    return it == g_hook_storage.end() ? nullptr : it->second;
}

void trace_hit(const YequModOverlay::State& state, std::wstring_view logical, const std::filesystem::path& target) noexcept {
    try {
        // At most 128 distinct successful reads per launch, without hot-path flushing.
        static std::mutex mutex;
        static std::unordered_set<std::wstring> seen;
        const auto key = lower_ordinal(std::wstring{logical});
        { std::scoped_lock lock{mutex}; if (seen.size() >= 128 || !seen.insert(key).second) return; }
        spdlog::info("[YequModOverlay] read revision={} logical={} target={}",
            state.revision, wide_to_utf8(logical), wide_to_utf8(target.wstring()));
    } catch (...) {}
}

std::optional<std::filesystem::path> resolve_for_hook(const HookStorage* hooks, LPCWSTR path) noexcept {
    // No callback dereferences its former owning overlay object. The shared
    // HookStorage keeps the immutable resolver alive during concurrent teardown.
    return hooks && path ? resolve_from_state(hooks->state, path) : std::nullopt;
}

HANDLE WINAPI create_file_w_hook(
    LPCWSTR path,
    DWORD desired_access,
    DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes,
    DWORD creation_disposition,
    DWORD flags_and_attributes,
    HANDLE template_file) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->create_file_w != nullptr
        ? hooks->create_file_w->original_as<CreateFileWFn>()
        : nullptr;
    if (original == nullptr) {
        { SetLastError(ERROR_INVALID_FUNCTION); return INVALID_HANDLE_VALUE; }
    }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr || !win32_read_only_open(desired_access, creation_disposition, flags_and_attributes)) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }

    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), path);
    SetLastError(saved_error);
    if (!target) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }

    const auto result = original(target->c_str(), desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    const auto final_error = GetLastError();
    if (result != INVALID_HANDLE_VALUE) trace_hit(*hooks->state, path, *target);
    SetLastError(final_error);
    return result;
}

HANDLE WINAPI create_file_a_hook(
    LPCSTR path,
    DWORD desired_access,
    DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes,
    DWORD creation_disposition,
    DWORD flags_and_attributes,
    HANDLE template_file) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->create_file_a != nullptr
        ? hooks->create_file_a->original_as<CreateFileAFn>()
        : nullptr;
    if (original == nullptr) {
        { SetLastError(ERROR_INVALID_FUNCTION); return INVALID_HANDLE_VALUE; }
    }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr || !win32_read_only_open(desired_access, creation_disposition, flags_and_attributes)) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }

    const auto wide = ansi_to_wide(path);
    if (!wide) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }

    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), wide->c_str());
    SetLastError(saved_error);
    if (!target) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }

    auto w_hooks = hooks_for(overlay);
    const auto original_w = w_hooks != nullptr && w_hooks->create_file_w != nullptr
        ? w_hooks->create_file_w->original_as<CreateFileWFn>()
        : nullptr;
    if (original_w == nullptr) {
        return original(path, desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    }
    const auto result = original_w(target->c_str(), desired_access, share_mode, security_attributes, creation_disposition, flags_and_attributes, template_file);
    const auto final_error = GetLastError();
    if (result != INVALID_HANDLE_VALUE) trace_hit(*hooks->state, *wide, *target);
    SetLastError(final_error);
    return result;
}

HANDLE WINAPI create_file_2_hook(
    LPCWSTR path,
    DWORD desired_access,
    DWORD share_mode,
    DWORD creation_disposition,
    LPCREATEFILE2_EXTENDED_PARAMETERS extended_parameters) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->create_file_2 != nullptr
        ? hooks->create_file_2->original_as<CreateFile2Fn>()
        : nullptr;
    if (original == nullptr) {
        { SetLastError(ERROR_INVALID_FUNCTION); return INVALID_HANDLE_VALUE; }
    }

    const auto flags = extended_parameters == nullptr ? 0U : extended_parameters->dwFileFlags;
    HookRecursionGuard guard;
    if (!guard || overlay == nullptr || !win32_read_only_open(desired_access, creation_disposition, flags)) {
        return original(path, desired_access, share_mode, creation_disposition, extended_parameters);
    }

    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), path);
    SetLastError(saved_error);
    if (!target) {
        return original(path, desired_access, share_mode, creation_disposition, extended_parameters);
    }

    const auto result = original(target->c_str(), desired_access, share_mode, creation_disposition, extended_parameters);
    const auto final_error = GetLastError();
    if (result != INVALID_HANDLE_VALUE) trace_hit(*hooks->state, path, *target);
    SetLastError(final_error);
    return result;
}

DWORD WINAPI get_attributes_w_hook(LPCWSTR path) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->get_attributes_w != nullptr
        ? hooks->get_attributes_w->original_as<GetFileAttributesWFn>()
        : nullptr;
    if (original == nullptr) { SetLastError(ERROR_INVALID_FUNCTION); return INVALID_FILE_ATTRIBUTES; }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr) return original(path);
    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), path);
    SetLastError(saved_error);
    if (!target) return original(path);
    return original(target->c_str());
}

DWORD WINAPI get_attributes_a_hook(LPCSTR path) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->get_attributes_a != nullptr
        ? hooks->get_attributes_a->original_as<GetFileAttributesAFn>()
        : nullptr;
    if (original == nullptr) { SetLastError(ERROR_INVALID_FUNCTION); return INVALID_FILE_ATTRIBUTES; }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr) return original(path);
    const auto wide = ansi_to_wide(path);
    if (!wide) return original(path);
    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), wide->c_str());
    SetLastError(saved_error);
    if (!target) return original(path);

    auto w_hooks = hooks_for(overlay);
    const auto original_w = w_hooks != nullptr && w_hooks->get_attributes_w != nullptr
        ? w_hooks->get_attributes_w->original_as<GetFileAttributesWFn>()
        : nullptr;
    if (original_w == nullptr) return original(path);
    return original_w(target->c_str());
}

BOOL WINAPI get_attributes_ex_w_hook(LPCWSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID data) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->get_attributes_ex_w != nullptr
        ? hooks->get_attributes_ex_w->original_as<GetFileAttributesExWFn>()
        : nullptr;
    if (original == nullptr) { SetLastError(ERROR_INVALID_FUNCTION); return FALSE; }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr) return original(path, level, data);
    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), path);
    SetLastError(saved_error);
    if (!target) return original(path, level, data);
    return original(target->c_str(), level, data);
}

BOOL WINAPI get_attributes_ex_a_hook(LPCSTR path, GET_FILEEX_INFO_LEVELS level, LPVOID data) noexcept {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->get_attributes_ex_a != nullptr
        ? hooks->get_attributes_ex_a->original_as<GetFileAttributesExAFn>()
        : nullptr;
    if (original == nullptr) { SetLastError(ERROR_INVALID_FUNCTION); return FALSE; }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr) return original(path, level, data);
    const auto wide = ansi_to_wide(path);
    if (!wide) return original(path, level, data);
    const auto saved_error = GetLastError();
    const auto target = resolve_for_hook(hooks.get(), wide->c_str());
    SetLastError(saved_error);
    if (!target) return original(path, level, data);

    auto w_hooks = hooks_for(overlay);
    const auto original_w = w_hooks != nullptr && w_hooks->get_attributes_ex_w != nullptr
        ? w_hooks->get_attributes_ex_w->original_as<GetFileAttributesExWFn>()
        : nullptr;
    if (original_w == nullptr) return original(path, level, data);
    return original_w(target->c_str(), level, data);
}

NTSTATUS NTAPI nt_create_file_hook(
    PHANDLE file_handle,
    ACCESS_MASK desired_access,
    POBJECT_ATTRIBUTES object_attributes,
    PIO_STATUS_BLOCK io_status,
    PLARGE_INTEGER allocation_size,
    ULONG file_attributes,
    ULONG share_access,
    ULONG create_disposition,
    ULONG create_options,
    PVOID ea_buffer,
    ULONG ea_length) noexcept try {
    auto* overlay = g_hook_overlay.load(std::memory_order_acquire);
    auto hooks = hooks_for(overlay);
    const auto original = hooks != nullptr && hooks->nt_create_file != nullptr
        ? hooks->nt_create_file->original_as<NtCreateFileFn>()
        : nullptr;
    if (original == nullptr) {
        return static_cast<NTSTATUS>(0xC0000001L);
    }

    HookRecursionGuard guard;
    if (!guard || overlay == nullptr || object_attributes == nullptr || object_attributes->ObjectName == nullptr ||
        !nt_read_only_open(desired_access, create_disposition, create_options)) {
        return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                        share_access, create_disposition, create_options, ea_buffer, ea_length);
    }

    const auto& name = *object_attributes->ObjectName;
    if (name.Buffer == nullptr || name.Length == 0 || (name.Length % sizeof(wchar_t)) != 0 || name.Length > 0xFFFE) {
        return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                        share_access, create_disposition, create_options, ea_buffer, ea_length);
    }

    std::wstring native_name{name.Buffer, name.Length / sizeof(wchar_t)};
    std::wstring win32_name;
    if (native_name.front() == L'\\') {
        win32_name = strip_nt_dos_prefix(native_name);
    } else if (object_attributes->RootDirectory != nullptr) {
        // NtCreateFile accepts a name relative to RootDirectory.  Resolve the
        // handle only to a final path, reject traversal components, and keep
        // the original OBJECT_ATTRIBUTES on every failure path.
        const auto root_length = GetFinalPathNameByHandleW(object_attributes->RootDirectory, nullptr, 0, FILE_NAME_NORMALIZED);
        if (root_length == 0 || root_length > kMaxPathChars) {
            return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                            share_access, create_disposition, create_options, ea_buffer, ea_length);
        }
        std::wstring root_path(static_cast<std::size_t>(root_length + 1), L'\0');
        if (GetFinalPathNameByHandleW(object_attributes->RootDirectory, root_path.data(), static_cast<DWORD>(root_path.size()), FILE_NAME_NORMALIZED) == 0) {
            return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                            share_access, create_disposition, create_options, ea_buffer, ea_length);
        }
        root_path.resize(wcslen(root_path.c_str()));
        std::replace(native_name.begin(), native_name.end(), L'\\', L'/');
        if (!validate_relative_manifest_path(native_name)) {
            return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                            share_access, create_disposition, create_options, ea_buffer, ea_length);
        }
        win32_name = std::move(root_path);
        if (!win32_name.empty() && win32_name.back() != L'\\') win32_name.push_back(L'\\');
        win32_name.append(native_name);
    }

    if (win32_name.starts_with(L"\\Device\\") || !is_absolute_path(win32_name)) {
        return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                        share_access, create_disposition, create_options, ea_buffer, ea_length);
    }

    const auto target = resolve_for_hook(hooks.get(), win32_name.c_str());
    if (!target) {
        return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                        share_access, create_disposition, create_options, ea_buffer, ea_length);
    }

    auto redirected_name = to_nt_absolute_path(target->wstring());
    if (redirected_name.empty() || redirected_name.size() > 0x7FFF) {
        return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                        share_access, create_disposition, create_options, ea_buffer, ea_length);
    }

    UNICODE_STRING redirected_unicode{};
    redirected_unicode.Buffer = redirected_name.data();
    redirected_unicode.Length = static_cast<USHORT>(redirected_name.size() * sizeof(wchar_t));
    redirected_unicode.MaximumLength = redirected_unicode.Length;
    OBJECT_ATTRIBUTES redirected_attributes = *object_attributes;
    redirected_attributes.ObjectName = &redirected_unicode;
    redirected_attributes.RootDirectory = nullptr;
    const auto result = original(file_handle, desired_access, &redirected_attributes, io_status, allocation_size, file_attributes,
                    share_access, create_disposition, create_options, ea_buffer, ea_length);
    const auto final_error = GetLastError();
    if (result >= 0) trace_hit(*hooks->state, win32_name, *target);
    SetLastError(final_error);
    return result;
} catch (...) {
    auto hooks = hooks_for(g_hook_overlay.load(std::memory_order_acquire));
    const auto original = hooks && hooks->nt_create_file ? hooks->nt_create_file->original_as<NtCreateFileFn>() : nullptr;
    if (!original) return static_cast<NTSTATUS>(0xC0000001L);
    return original(file_handle, desired_access, object_attributes, io_status, allocation_size, file_attributes,
                    share_access, create_disposition, create_options, ea_buffer, ea_length);

}

} // namespace

YequModOverlay::~YequModOverlay() {
    uninstall_file_hooks();
}

void YequModOverlay::deactivate(std::string_view reason) noexcept {
    std::atomic_store_explicit(&m_state, std::shared_ptr<const State>{}, std::memory_order_release);
    m_hooks_installed = false;
    assign_error(m_last_error, reason);
}

bool YequModOverlay::initialize(const std::filesystem::path& exe_root) noexcept {
    if (m_initialize_attempted) {
        return active();
    }
    m_initialize_attempted = true;

    try {
        const auto root_value = exe_root.wstring();
        const auto root_full = full_path(root_value);
        if (!root_full) {
            deactivate("invalid executable root");
            return false;
        }

        const auto normalized_root = trim_trailing_separators(*root_full);
        const auto root_attributes = GetFileAttributesW(normalized_root.c_str());
        if (root_attributes == INVALID_FILE_ATTRIBUTES || (root_attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (root_attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || !no_reparse_components(normalized_root)) {
            deactivate("executable root is not a regular directory");
            return false;
        }

        const auto manifest_full = full_path(normalized_root + L"\\" + kManifestRelative);
        if (!manifest_full || !path_contained(normalized_root, *manifest_full) ||
            !no_reparse_components(*manifest_full)) {
            deactivate("manifest path failed containment or reparse checks");
            return false;
        }

        const auto bytes = read_manifest_bytes(*manifest_full);
        if (!bytes) {
            deactivate("active-overlay.json could not be read");
            return false;
        }

        std::string error;
        auto state = parse_state(normalized_root, std::filesystem::path{*manifest_full}, *bytes, error);
        if (!state) {
            deactivate(error.empty() ? "manifest rejected" : error);
            return false;
        }

        m_manifest_path = state->manifest;
        m_last_error.clear();
        std::wstring trace{L"active revision="};
        trace.append(std::wstring{state->revision.begin(), state->revision.end()});
        debug_trace(trace);
        try {
            spdlog::info(
                "[YequModOverlay] active revision={} files={} paks={} hooks=not-installed",
                state->revision,
                state->files.size(),
                state->paks.size());
        } catch (...) {
        }
        spdlog::info("[YequModOverlay] manifest revision={} files={} paks={}", state->revision, state->files.size(), state->paks.size());
        std::atomic_store_explicit(&m_state, std::shared_ptr<const State>{std::move(state)}, std::memory_order_release);
        return true;
    } catch (const std::exception& exception) {
        deactivate(exception.what());
        return false;
    } catch (...) {
        deactivate("overlay initialization threw an unknown exception");
        return false;
    }
}

std::optional<std::filesystem::path> YequModOverlay::resolve(std::wstring_view value) const noexcept {
    return resolve_from_state(std::atomic_load_explicit(&m_state, std::memory_order_acquire), value);
}

const std::vector<PrivatePak>& YequModOverlay::private_paks() const noexcept {
    static const std::vector<PrivatePak> empty;
    const auto state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
    return state ? state->paks : empty;
}

std::optional<std::wstring> YequModOverlay::pak_mount_for_path(std::wstring_view value) const noexcept {
    try {
        const auto state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
        if (!state) return std::nullopt;
        const auto key = pak_key_from_input(*state, value);
        if (!key) return std::nullopt;
        const auto it = state->paks_by_path.find(*key);
        if (it == state->paks_by_path.end() || !it->second || !verify_file_entry(it->second->payload)) return std::nullopt;
        return it->second->public_view.mount;
    } catch (...) { return std::nullopt; }
}

bool YequModOverlay::is_private_pak_path(std::wstring_view value) const noexcept {
    try {
        const auto state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
        if (!state) return false;
        const auto key = pak_key_from_input(*state, value);
        return key && state->paks_by_path.contains(*key);
    } catch (...) { return false; }
}

bool YequModOverlay::active() const noexcept {
    return std::atomic_load_explicit(&m_state, std::memory_order_acquire) != nullptr;
}

bool YequModOverlay::hooks_installed() const noexcept {
    return m_hooks_installed && g_hook_overlay.load(std::memory_order_acquire) == this;
}

std::string_view YequModOverlay::revision() const noexcept {
    const auto state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
    return state ? std::string_view{state->revision} : std::string_view{};
}

std::string_view YequModOverlay::game_id() const noexcept {
    const auto state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
    return state ? std::string_view{state->game_id} : std::string_view{};
}

std::filesystem::path YequModOverlay::manifest_path() const noexcept {
    return m_manifest_path;
}

std::string_view YequModOverlay::last_error() const noexcept {
    return m_last_error;
}

bool YequModOverlay::install_file_hooks() noexcept {
    if (!active()) {
        assign_error(m_last_error, "cannot install hooks without an active overlay");
        return false;
    }
    if (hooks_installed()) return true;

    try {
        if (!ensure_minhook()) {
            deactivate("MinHook initialization failed");
            return false;
        }

        auto storage = std::make_shared<HookStorage>();
        storage->state = std::atomic_load_explicit(&m_state, std::memory_order_acquire);
        if (!storage->state) return false;
        auto kernel32 = GetModuleHandleW(L"kernel32.dll");
        auto ntdll = GetModuleHandleW(L"ntdll.dll");
        if (kernel32 == nullptr || ntdll == nullptr) {
            deactivate("kernel modules unavailable for overlay hooks");
            return false;
        }

        const auto create = [&](const char* name, void* destination, std::unique_ptr<HookStorage::Hook>& output, HMODULE module) {
            auto* target = reinterpret_cast<void*>(GetProcAddress(module, name));
            if (target == nullptr) return false;
            output = std::make_unique<HookStorage::Hook>();
            output->target = target;
            output->destination = destination;
            return output != nullptr && output->create();
        };

        if (!create("CreateFileW", reinterpret_cast<void*>(&create_file_w_hook), storage->create_file_w, kernel32) ||
            !create("CreateFileA", reinterpret_cast<void*>(&create_file_a_hook), storage->create_file_a, kernel32) ||
            !create("CreateFile2", reinterpret_cast<void*>(&create_file_2_hook), storage->create_file_2, kernel32) ||
            !create("GetFileAttributesW", reinterpret_cast<void*>(&get_attributes_w_hook), storage->get_attributes_w, kernel32) ||
            !create("GetFileAttributesA", reinterpret_cast<void*>(&get_attributes_a_hook), storage->get_attributes_a, kernel32) ||
            !create("GetFileAttributesExW", reinterpret_cast<void*>(&get_attributes_ex_w_hook), storage->get_attributes_ex_w, kernel32) ||
            !create("GetFileAttributesExA", reinterpret_cast<void*>(&get_attributes_ex_a_hook), storage->get_attributes_ex_a, kernel32) ||
            !create("NtCreateFile", reinterpret_cast<void*>(&nt_create_file_hook), storage->nt_create_file, ntdll)) {
            deactivate("overlay hook target unavailable or already owned");
            return false;
        }

        {
            std::scoped_lock lock{g_hook_storage_mutex};
            g_hook_storage[this] = std::move(storage);
        }
        g_hook_overlay.store(this, std::memory_order_release);

        auto owned = hooks_for(this);
        const bool enabled = owned != nullptr && owned->create_file_w->enable() && owned->create_file_a->enable() &&
            owned->create_file_2->enable() && owned->get_attributes_w->enable() &&
            owned->get_attributes_a->enable() && owned->get_attributes_ex_w->enable() &&
            owned->get_attributes_ex_a->enable() && owned->nt_create_file->enable();
        if (!enabled) {
            // Keep g_hook_overlay and the storage map live while the
            // individual detours are disabled/removed.  A callback that was
            // already in flight can still call its original trampoline.
            if (owned != nullptr) owned->disable_all();
            g_hook_overlay.store(nullptr, std::memory_order_release);
            std::scoped_lock lock{g_hook_storage_mutex};
            g_hook_storage.erase(this);
            deactivate("overlay hook transaction failed and was rolled back");
            return false;
        }

        m_hooks_installed = true;
        try {
            spdlog::info("[YequModOverlay] hooks=installed revision={}", std::string{revision()});
        } catch (...) {
        }
        return true;
    } catch (const std::exception& exception) {
        if (auto owned = hooks_for(this); owned != nullptr) owned->disable_all();
        g_hook_overlay.store(nullptr, std::memory_order_release);
        {
            std::scoped_lock lock{g_hook_storage_mutex};
            g_hook_storage.erase(this);
        }
        deactivate(exception.what());
        return false;
    } catch (...) {
        if (auto owned = hooks_for(this); owned != nullptr) owned->disable_all();
        g_hook_overlay.store(nullptr, std::memory_order_release);
        {
            std::scoped_lock lock{g_hook_storage_mutex};
            g_hook_storage.erase(this);
        }
        deactivate("overlay hook install failed");
        return false;
    }
}

void YequModOverlay::uninstall_file_hooks() noexcept {
    // Keep the owning dispatch pointer until all of this module's detours are
    // disabled and removed; this avoids fallback recursion through a still
    // installed CreateFileW detour.
    if (auto owned = hooks_for(this); owned != nullptr) owned->disable_all();
    if (g_hook_overlay.load(std::memory_order_acquire) == this) {
        g_hook_overlay.store(nullptr, std::memory_order_release);
    }
    std::scoped_lock lock{g_hook_storage_mutex};
    g_hook_storage.erase(this);
    m_hooks_installed = false;
}

std::optional<int> named_pak_patch_slot(std::wstring_view filename, std::wstring_view family) noexcept {
    const auto marker = filename.rfind(L".patch_");
    if (marker == std::wstring_view::npos || filename.substr(0, marker) != family || !filename.ends_with(L".pak")) {
        return std::nullopt;
    }
    const auto begin = marker + 7;
    const auto end = filename.size() - 4;
    if (end <= begin || end - begin > 3) return std::nullopt;
    int slot = 0;
    for (auto index = begin; index < end; ++index) {
        const auto digit = filename[index];
        if (digit < L'0' || digit > L'9') return std::nullopt;
        slot = slot * 10 + (digit - L'0');
    }
    return slot > 0 && slot < 32 ? std::optional<int>{slot} : std::nullopt;
}
YequModOverlay& instance() noexcept {
    static YequModOverlay value;
    return value;
}

bool initialize(const std::filesystem::path& exe_root) noexcept {
    auto& overlay = instance();
    if (!overlay.initialize(exe_root)) {
        // No manager manifest is the normal, backward-compatible framework mode.
        std::error_code ec;
        if (std::filesystem::exists(exe_root / kManifestRelative, ec)) {
            try { spdlog::error("[YequModOverlay] manifest rejected: {}", overlay.last_error()); } catch (...) {}
        }
        return false;
    }
    if (!overlay.install_file_hooks()) {
        try { spdlog::error("[YequModOverlay] hooks rejected: {}", overlay.last_error()); } catch (...) {}
        return false;
    }
    return true;
}

std::optional<std::filesystem::path> resolve(std::wstring_view path) noexcept {
    return instance().resolve(path);
}

const std::vector<PrivatePak>& private_paks() noexcept {
    return instance().private_paks();
}

std::optional<std::wstring> pak_mount_for_path(std::wstring_view absolute_path) noexcept {
    return instance().pak_mount_for_path(absolute_path);
}

bool is_private_pak_path(std::wstring_view path) noexcept {
    return instance().is_private_pak_path(path);
}

bool active() noexcept {
    return instance().active();
}

std::string revision() {
    return std::string{instance().revision()};
}

extern "C" __declspec(dllexport) const char yequ_mod_overlay_protocol_v1[] = "1";
extern "C" __declspec(dllexport) const char yequ_mod_overlay_pak_v1[] = "1";

} // namespace yequ::overlay
