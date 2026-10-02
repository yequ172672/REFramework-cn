# Yequ overlay native tests

This is a standalone synthetic fixture for the native overlay resolver and
file hooks. It compiles the real `src/mods/YequModOverlay.cpp` directly and
links the checkout's MinHook sources; it does not start a game or load the
framework DLL.

From the REFramework checkout:

```powershell
cmake -S dev/yequ-overlay-tests -B ../../_validation/yequ-overlay-tests -G "Visual Studio 17 2022" -A x64
cmake --build ../../_validation/yequ-overlay-tests --config Release
ctest --test-dir ../../_validation/yequ-overlay-tests -C Release --output-on-failure
```

The fixture covers manifest bounds and identity, path containment and SHA/size
validation, PAK mount aliases, Win32 `CreateFileW/A/2` and attribute APIs,
absolute, extended-DOS, and `RootDirectory` relative `NtCreateFile`, distinct
library GUID coexistence, same-size payload mutation rejection after hash
caching, read-only gating, concurrent reads, and rollback when another MinHook
owner already holds one of the API targets. A missing manifest is treated as an
ordinary inactive overlay and the normal game path remains available.

## Runtime integration

`src/mods/YequModOverlay.cpp` owns the process-local immutable index and its
Win32/NT read hooks. `REFramework.cpp` initializes it before loose-loader early
initialization, outside the loader lock. `LooseFileLoader.cpp` uses the same
resolver for existence checks; `IntegrityCheckBypass.cpp` appends only the active
private PAK list and retains the engine's logical mount names.

The manager publishes the fixed `yequmodmanager/re-engine/state/active-overlay.json`
endpoint as part of its existing transaction. The [manager deployment contract](https://github.com/yequ172672/YequModmanager/blob/codex/re-private-mod-overlay/docs/re-engine-support.md)
owns schema v1 and its limits. PE data exports `yequ_mod_overlay_protocol_v1` and
`yequ_mod_overlay_pak_v1` advertise these interfaces without running a DLL during
manager discovery. Loose SHA verification is lazy per entry; PAK SHA verification
finishes before publishing the index. Cached entries retain file identity, size,
mtime and containment checks. Hook installation rolls back this module's targets
only; callback storage retains its immutable state and in-flight trampolines.
Known private PAKs that fail later validation are skipped without filename fallback.
The manifest gameId is an opaque host configuration ID; executable identity is
bound to the actual exeName and root, rather than the SDK game-name enumeration.

The native test fixture proves resolver and API contracts. It does not prove
game-specific PAK injection, texture streaming or visuals. The first live target
is OnimushaWotS; other titles require their own runtime acceptance. Close the game
before replacing the loader or publishing another manifest. No hot reload is
provided. Lua, plugin DLLs and writable MOD data retain their existing deployment.
