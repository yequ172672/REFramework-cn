#define NOMINMAX
#define _WIN32_WINNT 0x0A00

#include "../../src/mods/YequModOverlay.hpp"

#include <windows.h>
#include <winternl.h>
#include <bcrypt.h>
#include <MinHook.h>
#include <json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace {

using yequ::overlay::PrivatePak;
using yequ::overlay::YequModOverlay;
using json = nlohmann::json;

constexpr std::wstring_view kGuid = L"0123456789abcdef0123456789abcdef";
constexpr std::wstring_view kGuidSecond = L"fedcba9876543210fedcba9876543210";
constexpr std::string_view kRevision = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

constexpr std::string_view kGuidAscii = "0123456789abcdef0123456789abcdef";
constexpr std::string_view kGuidSecondAscii = "fedcba9876543210fedcba9876543210";

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

struct HandleGuard final {
    HANDLE value{INVALID_HANDLE_VALUE};
    ~HandleGuard() {
        if (value != INVALID_HANDLE_VALUE && value != nullptr) CloseHandle(value);
    }
    HANDLE get() const noexcept { return value; }
    explicit operator bool() const noexcept { return value != INVALID_HANDLE_VALUE && value != nullptr; }
};

std::wstring current_executable_name() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1) {
            std::wstring value{buffer.data(), length};
            const auto slash = value.find_last_of(L"\\/");
            return slash == std::wstring::npos ? value : value.substr(slash + 1);
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr) != length) return {};
    return result;
}

std::optional<std::string> ansi(std::wstring_view value) {
    if (value.empty()) return std::nullopt;
    const auto length = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return std::nullopt;
    std::string result(static_cast<std::size_t>(length), '\0');
    BOOL used_default = FALSE;
    if (WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, &used_default) != length || used_default) return std::nullopt;
    return result;
}

std::array<std::uint8_t, 32> sha256(const std::filesystem::path& path) {
    HandleGuard file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (!file) throw std::runtime_error("cannot open SHA fixture");

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD object_size = 0, returned = 0;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &returned, 0) != 0) {
        throw std::runtime_error("cannot initialize SHA fixture");
    }
    std::vector<std::uint8_t> object(object_size);
    if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) != 0) throw std::runtime_error("cannot create SHA fixture");
    std::array<std::uint8_t, 32> result{};
    std::array<std::uint8_t, 4096> buffer{};
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) throw std::runtime_error("cannot read SHA fixture");
        if (read == 0) break;
        if (BCryptHashData(hash, buffer.data(), read, 0) != 0) throw std::runtime_error("cannot hash fixture");
    }
    if (BCryptFinishHash(hash, result.data(), static_cast<ULONG>(result.size()), 0) != 0) throw std::runtime_error("cannot finish SHA fixture");
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return result;
}

std::string hex(const std::array<std::uint8_t, 32>& value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (const auto byte : value) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0F]);
    }
    return result;
}

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output{path, std::ios::binary | std::ios::trunc};
    if (!output) throw std::runtime_error("cannot create fixture payload");
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

struct Fixture final {
    std::filesystem::path root;
    std::filesystem::path native_source;
    std::filesystem::path native_source_second;
    std::filesystem::path native_target;
    std::filesystem::path native_target_second;
    std::filesystem::path pak_target;
    std::filesystem::path pak_target_sub;
    std::string native_bytes{"overlay-native-payload"};
    std::string native_bytes_second{"overlay-second-payload"};
    std::string pak_bytes{"overlay-pak-payload"};
    std::string pak_bytes_sub{"overlay-sub-pak-payload"};

    Fixture() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() / (L"yequ-overlay-中文-" + std::to_wstring(stamp));
        native_source = root / L"natives" / L"fixture.bin";
        native_source_second = root / L"natives" / L"fixture-second.bin";
        native_target = root / L"yequmodmanager" / L"re-engine" / L"library" / std::wstring{kGuid} / L"natives" / L"fixture.bin";
        native_target_second = root / L"yequmodmanager" / L"re-engine" / L"library" / std::wstring{kGuidSecond} / L"natives" / L"fixture-second.bin";
        pak_target = root / L"yequmodmanager" / L"re-engine" / L"library" / std::wstring{kGuid} / L"paks" / L"private.pak";
        pak_target_sub = root / L"yequmodmanager" / L"re-engine" / L"library" / std::wstring{kGuid} / L"paks" / L"private-sub.pak";
        write_bytes(native_source, "original-native-payload");
        write_bytes(native_source_second, "original-second-native-payload");
        write_bytes(native_target, native_bytes);
        write_bytes(native_target_second, native_bytes_second);
        write_bytes(pak_target, pak_bytes);
        write_bytes(pak_target_sub, pak_bytes_sub);
    }

    ~Fixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    std::string target_native_manifest_path() const { return "yequmodmanager/re-engine/library/" + std::string{kGuidAscii} + "/natives/fixture.bin"; }
    std::string target_native_manifest_path_second() const { return "yequmodmanager/re-engine/library/" + std::string{kGuidSecondAscii} + "/natives/fixture-second.bin"; }
    std::string target_pak_manifest_path(const std::filesystem::path& path) const {
        const auto relative = std::filesystem::relative(path, root).generic_string();
        return relative;
    }

    json file_entry() const {
        return json{{"path", "natives/fixture.bin"}, {"target", target_native_manifest_path()}, {"sha256", hex(sha256(native_target))}, {"size", native_bytes.size()}};
    }

    json file_entry_second() const {
        return json{{"path", "natives/fixture-second.bin"}, {"target", target_native_manifest_path_second()}, {"sha256", hex(sha256(native_target_second))}, {"size", native_bytes_second.size()}};
    }

    json pak_entry(const std::filesystem::path& path, std::string_view bytes, std::string mount) const {
        return json{{"path", target_pak_manifest_path(path)}, {"mount", std::move(mount)}, {"sha256", hex(sha256(path))}, {"size", bytes.size()}};
    }

    void write_manifest(json document) const {
        const auto manifest = root / L"yequmodmanager" / L"re-engine" / L"state" / L"active-overlay.json";
        std::filesystem::create_directories(manifest.parent_path());
        std::ofstream output{manifest, std::ios::binary | std::ios::trunc};
        output << document.dump();
    }

    json valid_manifest() const {
        return json{
            {"schema", 1},
            {"gameId", "onimusha-wots"},
            {"exeName", utf8(current_executable_name())},
            {"revision", kRevision},
            {"files", json::array({file_entry(), file_entry_second()})},
            {"paks", json::array({pak_entry(pak_target, pak_bytes, "re_chunk_000.pak.patch_001.pak"), pak_entry(pak_target_sub, pak_bytes_sub, "re_chunk_000.pak.sub_000.pak.patch_031.pak")})},
        };
    }
};

std::string read_handle(HANDLE handle) {
    std::string result;
    std::array<char, 1024> buffer{};
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) return {};
        if (read == 0) break;
        result.append(buffer.data(), read);
    }
    return result;
}

std::string read_w(const std::filesystem::path& path) {
    HandleGuard handle{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    return handle ? read_handle(handle.get()) : std::string{};
}

std::optional<FILETIME> read_file_last_write_time(const std::filesystem::path& path) {
    HandleGuard handle{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (!handle) return std::nullopt;
    FILETIME value{};
    return GetFileTime(handle.get(), nullptr, nullptr, &value) ? std::optional<FILETIME>{value} : std::nullopt;
}

bool set_last_write_time(const std::filesystem::path& path, const FILETIME& value) {
    HandleGuard handle{CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    return handle && SetFileTime(handle.get(), nullptr, nullptr, &value) != FALSE;
}

using NtCreateFileFn = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);

UNICODE_STRING unicode_string(std::wstring& value) {
    UNICODE_STRING result{};
    result.Buffer = value.data();
    result.Length = static_cast<USHORT>(value.size() * sizeof(wchar_t));
    result.MaximumLength = result.Length;
    return result;
}

std::optional<std::string> nt_read_absolute(const std::filesystem::path& source, bool extended_dos = false) {
    auto* ntdll = GetModuleHandleW(L"ntdll.dll");
    auto nt_create = ntdll == nullptr ? nullptr : reinterpret_cast<NtCreateFileFn>(GetProcAddress(ntdll, "NtCreateFile"));
    if (nt_create == nullptr) return std::nullopt;
    auto path = (extended_dos ? L"\\\\?\\" : L"\\??\\") + source.wstring();
    auto name = unicode_string(path);
    OBJECT_ATTRIBUTES attributes{};
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK io{};
    HANDLE handle_value = INVALID_HANDLE_VALUE;
    const auto status = nt_create(&handle_value, FILE_GENERIC_READ | SYNCHRONIZE, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    HandleGuard handle{handle_value};
    if (status < 0 || !handle) return std::nullopt;
    return read_handle(handle.get());
}

std::optional<std::string> nt_read_relative(const std::filesystem::path& directory, std::wstring_view relative) {
    auto* ntdll = GetModuleHandleW(L"ntdll.dll");
    auto nt_create = ntdll == nullptr ? nullptr : reinterpret_cast<NtCreateFileFn>(GetProcAddress(ntdll, "NtCreateFile"));
    if (nt_create == nullptr) return std::nullopt;
    HandleGuard directory_handle{CreateFileW(directory.c_str(), FILE_GENERIC_READ | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
    if (!directory_handle) return std::nullopt;
    std::wstring relative_name{relative};
    auto name = unicode_string(relative_name);
    OBJECT_ATTRIBUTES attributes{};
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, directory_handle.get(), nullptr);
    IO_STATUS_BLOCK io{};
    HANDLE handle_value = INVALID_HANDLE_VALUE;
    const auto status = nt_create(&handle_value, FILE_GENERIC_READ | SYNCHRONIZE, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    HandleGuard handle{handle_value};
    if (status < 0 || !handle) return std::nullopt;
    return read_handle(handle.get());
}

json base_manifest(const Fixture& fixture) { return fixture.valid_manifest(); }

void test_manifest_bounds_and_identity() {
    Fixture fixture;

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["exeName"] = "wrong-process.exe";
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root) && !overlay.active(), "manifest rejects a different running exeName");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["revision"] = std::string(63, 'a');
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects a short revision");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["files"][0]["path"] = "natives/../escape.bin";
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects traversal in logical path");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["files"][0]["sha256"] = std::string(64, 'A');
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects uppercase SHA-256 text");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["paks"][0]["mount"] = "re_chunk_000.pak";
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects an unpatched base PAK mount");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        document["paks"][0]["mount"] = "re_chunk_000.pak.patch_032.pak";
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects patch number above 031");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        auto entries = json::array();
        for (int i = 0; i < 32; ++i) entries.push_back(document["paks"][0]);
        document["paks"] = std::move(entries);
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects more than 31 PAK entries");
    }

    {
        YequModOverlay overlay;
        auto document = base_manifest(fixture);
        auto entries = json::array();
        for (int i = 0; i < 200001; ++i) entries.push_back(json::object());
        document["files"] = std::move(entries);
        fixture.write_manifest(document);
        check(!overlay.initialize(fixture.root), "manifest rejects more than 200000 file entries");
    }
}

std::atomic<int> g_foreign_calls{0};
using AttributesWFn = DWORD(WINAPI*)(LPCWSTR);
AttributesWFn g_foreign_original = nullptr;
DWORD WINAPI foreign_attributes_hook(LPCWSTR path) {
    g_foreign_calls.fetch_add(1, std::memory_order_relaxed);
    return g_foreign_original == nullptr ? INVALID_FILE_ATTRIBUTES : g_foreign_original(path);
}

void test_foreign_hook_rollback() {
    Fixture fixture;
    fixture.write_manifest(fixture.valid_manifest());
    const auto target = reinterpret_cast<LPVOID>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetFileAttributesW"));
    check(target != nullptr, "GetFileAttributesW target exists for foreign hook test");
    if (target == nullptr) return;
    const auto init_status = MH_Initialize();
    check(init_status == MH_OK || init_status == MH_ERROR_ALREADY_INITIALIZED, "foreign MinHook initialization succeeds");
    g_foreign_original = nullptr;
    const auto create_status = MH_CreateHook(target, reinterpret_cast<LPVOID>(&foreign_attributes_hook), reinterpret_cast<LPVOID*>(&g_foreign_original));
    check(create_status == MH_OK, "foreign MinHook owner claims an attribute target");
    if (create_status != MH_OK) return;
    check(MH_EnableHook(target) == MH_OK, "foreign MinHook owner enables its target");

    YequModOverlay overlay;
    check(!overlay.initialize(fixture.root) || !overlay.active() || !overlay.hooks_installed(),
          "overlay becomes inactive when one own hook target is already owned");
    (void)MH_DisableHook(target);
    (void)MH_RemoveHook(target);
    g_foreign_original = nullptr;
}

void test_same_size_hash_mutation_rejected() {
    Fixture fixture;
    fixture.write_manifest(fixture.valid_manifest());
    YequModOverlay overlay;
    check(overlay.initialize(fixture.root), "hash mutation fixture initializes");
    check(overlay.resolve(L"natives/fixture.bin").has_value(), "initial payload resolves before hash mutation");

    const auto original_size = std::filesystem::file_size(fixture.native_target);
    const auto original_mtime = read_file_last_write_time(fixture.native_target);
    check(original_mtime.has_value(), "hash mutation fixture reads the original payload mtime");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const std::string tampered(original_size, 'X');
    write_bytes(fixture.native_target, tampered);
    if (original_mtime) {
        ULARGE_INTEGER ticks{};
        ticks.LowPart = original_mtime->dwLowDateTime;
        ticks.HighPart = original_mtime->dwHighDateTime;
        ticks.QuadPart += 10ULL * 10'000'000ULL;
        FILETIME forced_mtime{ticks.LowPart, ticks.HighPart};
        check(set_last_write_time(fixture.native_target, forced_mtime), "same-size mutation advances the payload mtime");
    }
    const auto tampered_mtime = read_file_last_write_time(fixture.native_target);
    check(original_mtime && tampered_mtime && CompareFileTime(&*original_mtime, &*tampered_mtime) != 0, "same-size mutation has a different payload mtime");
    check(std::filesystem::file_size(fixture.native_target) == original_size, "tampered payload keeps its original size");
    check(!overlay.resolve(L"natives/fixture.bin").has_value(), "same-size payload mutation after cached hash is rejected");
}

void test_private_pak_membership_survives_payload_change() {
    Fixture fixture;
    fixture.write_manifest(fixture.valid_manifest());
    YequModOverlay overlay;
    check(overlay.initialize(fixture.root), "private PAK membership fixture initializes");
    check(overlay.is_private_pak_path(fixture.pak_target.wstring()), "manifest PAK is recognized as private before mutation");
    check(overlay.pak_mount_for_path(fixture.pak_target.wstring()).value_or(L"") == L"re_chunk_000.pak.patch_001.pak",
        "manifest PAK has a valid mount before mutation");

    write_bytes(fixture.pak_target, std::string(fixture.pak_bytes.size(), 'X'));
    check(std::filesystem::file_size(fixture.pak_target) == fixture.pak_bytes.size(), "mutated PAK keeps its manifest size");
    check(overlay.is_private_pak_path(fixture.pak_target.wstring()),
        "known private PAK remains a manifest member after payload mutation");
    check(!overlay.pak_mount_for_path(fixture.pak_target.wstring()).has_value(),
        "mutated private PAK loses its validated mount");
}

void test_named_pak_patch_slot() {
    check(yequ::overlay::named_pak_patch_slot(L"re_chunk_000.pak.patch_001.pak", L"re_chunk_000.pak").value_or(-1) == 1,
        "named PAK helper accepts an explicit base-family patch");
    check(yequ::overlay::named_pak_patch_slot(L"re_chunk_000.pak.sub_000.pak.patch_031.pak", L"re_chunk_000.pak.sub_000.pak").value_or(-1) == 31,
        "named PAK helper accepts an explicit sub-family patch");
    check(!yequ::overlay::named_pak_patch_slot(L"re_chunk_000.pak.patch_001.pak", L"re_chunk_000.pak.sub_000.pak"),
        "named base-family patch cannot cross into the sub-family");
    check(!yequ::overlay::named_pak_patch_slot(L"re_chunk_000.pak.sub_000.pak.patch_031.pak", L"re_chunk_000.pak"),
        "named sub-family patch cannot cross into the base family");

    const std::array<std::wstring_view, 6> invalid_names{
        L"re_chunk_000.pak.patch_000.pak",
        L"re_chunk_000.pak.patch_032.pak",
        L"re_chunk_000.pak.patch_999.pak",
        L"re_chunk_000.pak.patch_-01.pak",
        L"re_chunk_000.pak.patch_0a1.pak",
        L"re_chunk_000.pak.patch_001.bin",
    };
    for (const auto name : invalid_names) {
        check(!yequ::overlay::named_pak_patch_slot(name, L"re_chunk_000.pak"), "named PAK helper rejects an invalid patch name");
    }
    check(!yequ::overlay::named_pak_patch_slot(L"re_chunk_000.pak.patch_0001.pak", L"re_chunk_000.pak"),
        "named PAK helper rejects an overlong patch number");
}

void test_resolver_and_native_hooks() {
    Fixture fixture;
    fixture.write_manifest(fixture.valid_manifest());
    YequModOverlay overlay;
    check(overlay.initialize(fixture.root), "valid Chinese-root manifest initializes");
    check(overlay.active(), "valid overlay is active");
    check(overlay.revision() == kRevision, "revision is exposed exactly");
    check(overlay.resolve(L"natives/fixture.bin").has_value(), "logical native path resolves");
    check(overlay.resolve(L"natives/fixture-second.bin").has_value(), "native payloads from different library GUIDs coexist");
    check(overlay.resolve(fixture.root.wstring() + L"\\natives\\fixture.bin").has_value(), "absolute native path resolves");
    check(!overlay.resolve(L"natives/../fixture.bin").has_value(), "runtime traversal does not resolve");

    const auto& paks = overlay.private_paks();
    check(paks.size() == 2, "both private PAK entries are exposed");
    if (paks.size() == 2) {
        check(overlay.pak_mount_for_path(paks[0].path.wstring()).value_or(L"") == L"re_chunk_000.pak.patch_001.pak", "base PAK mount is returned");
        check(overlay.pak_mount_for_path(paks[1].path.wstring()).value_or(L"") == L"re_chunk_000.pak.sub_000.pak.patch_031.pak", "sub PAK mount is returned");
    }

    check(overlay.install_file_hooks(), "own native hooks install atomically");
    check(overlay.hooks_installed(), "native hook state is observable");

    {
        HandleGuard handle{CreateFileW(fixture.native_source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        check(handle && read_handle(handle.get()) == fixture.native_bytes, "CreateFileW redirects read-only payload");
    }
    {
        HandleGuard handle{CreateFileW(fixture.native_source_second.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        check(handle && read_handle(handle.get()) == fixture.native_bytes_second, "CreateFileW redirects a payload from the second library GUID");
    }

    if (const auto path_a = ansi(fixture.native_source.wstring())) {
        HandleGuard handle{CreateFileA(path_a->c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        check(handle && read_handle(handle.get()) == fixture.native_bytes, "CreateFileA redirects read-only payload");
        check(GetFileAttributesA(path_a->c_str()) != INVALID_FILE_ATTRIBUTES, "GetFileAttributesA resolves redirected payload");
        WIN32_FILE_ATTRIBUTE_DATA data{};
        check(GetFileAttributesExA(path_a->c_str(), GetFileExInfoStandard, &data) != FALSE, "GetFileAttributesExA resolves redirected payload");
    } else {
        std::cerr << "SKIP: current ACP cannot represent Chinese fixture root for A APIs\n";
    }

    HandleGuard handle2{CreateFile2(fixture.native_source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING, nullptr)};
    check(handle2 && read_handle(handle2.get()) == fixture.native_bytes, "CreateFile2 redirects read-only payload");
    check(GetFileAttributesW(fixture.native_source.c_str()) != INVALID_FILE_ATTRIBUTES, "GetFileAttributesW resolves redirected payload");
    WIN32_FILE_ATTRIBUTE_DATA data{};
    check(GetFileAttributesExW(fixture.native_source.c_str(), GetFileExInfoStandard, &data) != FALSE, "GetFileAttributesExW resolves redirected payload");

    const auto absolute_nt = nt_read_absolute(fixture.native_source);
    check(absolute_nt.has_value() && *absolute_nt == fixture.native_bytes, "NtCreateFile absolute DOS path redirects");
    const auto extended_absolute_nt = nt_read_absolute(fixture.native_source, true);
    check(extended_absolute_nt.has_value() && *extended_absolute_nt == fixture.native_bytes, "NtCreateFile extended DOS path redirects");
    const auto relative_nt = nt_read_relative(fixture.root / L"natives", L"fixture.bin");
    check(relative_nt.has_value() && *relative_nt == fixture.native_bytes, "NtCreateFile RootDirectory relative path redirects");

    {
        HandleGuard write_handle{CreateFileW(fixture.native_source.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        const char marker[] = "write-through-original";
        DWORD written = 0;
        check(write_handle && WriteFile(write_handle.get(), marker, static_cast<DWORD>(sizeof(marker) - 1), &written, nullptr) && written == sizeof(marker) - 1, "write access remains on original path");
    }
    // Read both physical paths with the overlay detours removed; otherwise a
    // normal read of the source path is intentionally redirected again.
    overlay.uninstall_file_hooks();
    check(read_w(fixture.native_target) == fixture.native_bytes, "write attempt cannot mutate overlay payload");
    check(read_w(fixture.native_source).starts_with("write-through-original"), "write attempt reaches original source");
    check(overlay.install_file_hooks(), "native hooks can be reinstalled after the physical write assertion");

    std::atomic<int> successful_reads{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            for (int n = 0; n < 50; ++n) {
                HandleGuard handle{CreateFileW(fixture.native_source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
                if (handle && read_handle(handle.get()) == fixture.native_bytes) successful_reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    check(successful_reads == 400, "concurrent read-only redirects remain stable");
    overlay.uninstall_file_hooks();
}

void test_local_overlay_destroy_during_reads() {
    Fixture fixture;
    fixture.write_manifest(fixture.valid_manifest());
    auto overlay = std::make_unique<YequModOverlay>();
    check(overlay->initialize(fixture.root), "local overlay lifetime fixture initializes");
    check(overlay->install_file_hooks(), "local overlay lifetime fixture installs hooks");

    std::atomic<bool> stop{false};
    std::atomic<int> reads{0};
    std::atomic<int> redirected_reads{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            while (!stop.load(std::memory_order_acquire)) {
                HandleGuard handle{CreateFileW(
                    fixture.native_source.c_str(),
                    GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr)};
                if (handle) {
                    ++reads;
                    if (read_handle(handle.get()) == fixture.native_bytes) {
                        ++redirected_reads;
                    }
                }
            }
        });
    }

    for (int attempt = 0; attempt < 100 && redirected_reads.load(std::memory_order_acquire) == 0; ++attempt) {
        Sleep(1);
    }
    check(redirected_reads.load(std::memory_order_acquire) > 0, "local overlay receives reads before concurrent teardown");

    // Keep workers active across both hook removal and destruction. Any callback
    // already in flight must retain the immutable state and trampoline without
    // dereferencing the destroyed local overlay instance.
    overlay->uninstall_file_hooks();
    overlay.reset();
    stop.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    check(reads.load(std::memory_order_acquire) > 0, "concurrent reads survive local overlay destruction");
}

void test_missing_manifest_is_inactive() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = std::filesystem::temp_directory_path() / (L"yequ-overlay-missing-中文-" + std::to_wstring(stamp));
    std::filesystem::create_directories(root);
    YequModOverlay overlay;
    check(!overlay.initialize(root) && !overlay.active(), "missing manifest leaves ordinary file loading inactive");
    std::error_code error;
    std::filesystem::remove_all(root, error);
}

} // namespace

int main() {
    try {
        test_missing_manifest_is_inactive();
        test_manifest_bounds_and_identity();
        test_foreign_hook_rollback();
        test_same_size_hash_mutation_rejected();
        test_private_pak_membership_survives_payload_change();
        test_named_pak_patch_slot();
        test_resolver_and_native_hooks();
        test_local_overlay_destroy_during_reads();
    } catch (const std::exception& exception) {
        ++g_failures;
        std::cerr << "EXCEPTION: " << exception.what() << '\n';
    }

    if (g_failures == 0) {
        std::cout << "Yequ overlay native tests passed (" << g_checks << " checks)\n";
        return 0;
    }
    std::cerr << g_failures << " Yequ overlay native test(s) failed\n";
    return 1;
}
