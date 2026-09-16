#pragma once

#include <string>

namespace wardrobe_adapter {
// Managed callback writes UTF-8 bytes and returns their count, without a NUL.
// Register/unregister serialize with queries so the delegate can be released
// only after unregister returns. The managed owner enforces game-thread reads.
using SnapshotCallback = int(__cdecl*)(char*, int);
bool register_snapshot(SnapshotCallback callback) noexcept;
void unregister_snapshot(SnapshotCallback callback) noexcept;
std::string snapshot();
}
