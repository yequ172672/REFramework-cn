#include "WardrobeAdapterBridge.hpp"

#include <array>
#include <mutex>

namespace {
std::mutex g_snapshot_mutex;
wardrobe_adapter::SnapshotCallback g_snapshot_callback{};
thread_local bool g_inside_snapshot{};
constexpr const char* unavailable = R"({"schemaVersion":1,"ready":false,"reason":"managed_snapshot_unavailable"})";
}

namespace wardrobe_adapter {
bool register_snapshot(SnapshotCallback callback) noexcept {
    if (callback == nullptr) return false;
    const std::lock_guard lock{g_snapshot_mutex};
    if (g_snapshot_callback != nullptr && g_snapshot_callback != callback) return false;
    g_snapshot_callback = callback;
    return true;
}

void unregister_snapshot(SnapshotCallback callback) noexcept {
    const std::lock_guard lock{g_snapshot_mutex};
    if (g_snapshot_callback == callback) g_snapshot_callback = nullptr;
}

std::string snapshot() {
    // A managed/native getter can itself be hooked by another Lua script.
    // Reentrant queries fail closed instead of deadlocking the owner mutex.
    if (g_inside_snapshot) return unavailable;
    // Keep callback ownership pinned until it returns; unregister waits here.
    const std::lock_guard lock{g_snapshot_mutex};
    if (g_snapshot_callback == nullptr) return unavailable;
    struct QueryScope {
        QueryScope() { g_inside_snapshot = true; }
        ~QueryScope() { g_inside_snapshot = false; }
    } scope;
    std::array<char, 65536> buffer{};
    int count{};
    try { count = g_snapshot_callback(buffer.data(), static_cast<int>(buffer.size())); }
    catch (...) { return unavailable; }
    if (count <= 0 || count >= static_cast<int>(buffer.size())) return unavailable;
    return {buffer.data(), static_cast<size_t>(count)};
}
}

extern "C" __declspec(dllexport) bool __cdecl owots_adapter_register_snapshot(wardrobe_adapter::SnapshotCallback callback) noexcept {
    return wardrobe_adapter::register_snapshot(callback);
}

extern "C" __declspec(dllexport) void __cdecl owots_adapter_unregister_snapshot(wardrobe_adapter::SnapshotCallback callback) noexcept {
    wardrobe_adapter::unregister_snapshot(callback);
}
