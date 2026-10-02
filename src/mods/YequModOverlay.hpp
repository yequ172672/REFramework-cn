#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace yequ::overlay {

// A private PAK described by active-overlay.json.  The returned path is an
// absolute, containment-checked path below the game executable root.
struct PrivatePak {
    std::filesystem::path path{};
    std::wstring mount{};
};

// Immutable, process-local view of Yequ's active overlay index.
//
// initialize() is deliberately one-shot.  The loader calls it during early
// initialization, before handing the view to path hooks.  A failed manifest,
// a failed payload check, or a failed own-hook transaction leaves the object
// inactive and all resolver calls fail closed.
class YequModOverlay final {
public:
    struct State;

    YequModOverlay() = default;
    ~YequModOverlay();

    YequModOverlay(const YequModOverlay&) = delete;
    YequModOverlay& operator=(const YequModOverlay&) = delete;
    YequModOverlay(YequModOverlay&&) = delete;
    YequModOverlay& operator=(YequModOverlay&&) = delete;

    // Loads <exe_root>/yequmodmanager/re-engine/state/active-overlay.json.
    // The call is safe to make from an early-init routine and never lets an
    // exception cross the caller boundary.
    bool initialize(const std::filesystem::path& exe_root) noexcept;

    // Resolves a manifest logical path such as natives/foo/bar.tex, or an
    // absolute path rooted at <exe_root>/natives.  The returned target is
    // read-only validated (containment, reparse state, size, and lazy SHA-256)
    // and is empty when the original path must be used.
    std::optional<std::filesystem::path> resolve(std::wstring_view logical_or_absolute_natives_path) const noexcept;

    // The span refers to the immutable index owned by this object.  Consume it
    // before another initialize call (normal use initializes exactly once).
    const std::vector<PrivatePak>& private_paks() const noexcept;

    // Returns the PAK mount alias for a manifest PAK target path.  Relative
    // target paths (yequmodmanager/.../paks/...) are accepted as well as the
    // absolute paths returned by private_paks().
    std::optional<std::wstring> pak_mount_for_path(std::wstring_view path) const noexcept;

    bool is_private_pak_path(std::wstring_view path) const noexcept;

    bool active() const noexcept;
    bool hooks_installed() const noexcept;
    std::string_view revision() const noexcept;
    std::string_view game_id() const noexcept;
    std::filesystem::path manifest_path() const noexcept;
    std::string_view last_error() const noexcept;

    // Installs only this module's CreateFile[A/W], GetFileAttributes[A/W],
    // GetFileAttributesEx[A/W], and NtCreateFile hooks.  No MH_ALL_HOOKS or
    // global MinHook shutdown is used.  A partial install rolls back all of
    // this module's hooks and invalidates the active index.
    bool install_file_hooks() noexcept;
    void uninstall_file_hooks() noexcept;

private:
    std::shared_ptr<const State> m_state{};
    std::string m_last_error{};
    std::filesystem::path m_manifest_path{};
    bool m_initialize_attempted{false};
    bool m_hooks_installed{false};

    void deactivate(std::string_view reason) noexcept;
};

YequModOverlay& instance() noexcept;

// Process-global convenience API used by the REFramework early-init and
// existing loose-file integrations.
bool initialize(const std::filesystem::path& exe_root) noexcept;
std::optional<std::filesystem::path> resolve(std::wstring_view path) noexcept;
const std::vector<PrivatePak>& private_paks() noexcept;
std::optional<std::wstring> pak_mount_for_path(std::wstring_view absolute_path) noexcept;
// Named archives belong only to their explicit family. A null result rejects
// the name for that family; callers must not auto-assign it to another family.
std::optional<int> named_pak_patch_slot(std::wstring_view filename, std::wstring_view family) noexcept;
bool is_private_pak_path(std::wstring_view path) noexcept;

bool active() noexcept;
std::string revision();

// These are intentionally data exports.  Consumers inspect the PE export
// table and never execute a manager-provided DLL as part of discovery.
extern "C" __declspec(dllexport) const char yequ_mod_overlay_protocol_v1[];
extern "C" __declspec(dllexport) const char yequ_mod_overlay_pak_v1[];

} // namespace yequ::overlay
