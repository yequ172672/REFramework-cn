# Custom Chinese REFramework workspace

## Subdirectories
| Directory | Purpose |
| --- | --- |
| `src` | Native framework, rendering and input routing |
| `csharp-api` | Managed runtime, generated bindings and source plugin compiler |
| `build` | Existing local build output; do not commit binaries |
| `dev` | Development tools and standalone icon/Yequ overlay regression projects |

## Key Files
| File | Purpose |
| --- | --- |
| `src/REFramework.cpp` | Frame rendering, native message routing and independent ImGui input capture |
| `src/REFramework.hpp` | Framework state including independent-window capture lifetime |
| `src/WardrobeIcons.cpp` | Private PNG/JPEG decoder and render-thread ImGui atlas icon handles |
| `src/WardrobeIcons.hpp` | Deferred-release collection and atlas-reset hooks |
| `src/WardrobeAdapterBridge.cpp` | Synchronized managed snapshot callback ownership and bounded UTF-8 transfer for dedicated Lua adapters |
| `src/WardrobeAdapterBridge.hpp` | Private callback ABI and read-only snapshot contract |
| `csharp-api/REFrameworkNET/PluginManager.cpp` | Managed plugin lifecycle, unload preflight and guarded source/DLL reload |
| `csharp-api/REFrameworkNET/PluginManager.hpp` | Plugin lifecycle and unload guard declarations |
| `src/mods/YequModOverlay.cpp` | Immutable private MOD index, payload validation and owned Win32/NT read hooks |
| `dev/yequ-overlay-tests/README.md` | Native overlay fixture gate and runtime integration boundary |
| `CMakePresets.json` | Existing Visual Studio configurations |

## Dependencies
- Preserve this checkout's configured CMake game and custom Chinese branch.
- Managed compiler reference changes already exist; do not overwrite or revert unrelated work.
- Wardrobe icons compile the existing bundled stb_image PNG/JPEG decoder; no new package or game texture loader dependency. CMake/cmkr's src glob includes the new module after regeneration.

## For AI Agents
- Before changing private MOD lookup, early initialization or PAK integration, read [overlay integration and tests](dev/yequ-overlay-tests/README.md). The manager owns publication; this runtime owns read-only resolution. Preserve its protocol exports and existing framework hooks. Game files and tested builds remain stable during user acceptance.
- Dedicated adapter bridge exposes `owots_appearance_lab.get_scarlet_adapter_snapshot()` in Lua. It returns a JSON string and defaults to ready=false without a registered owner. Unregister waits for in-flight callbacks; managed delegates remain rooted until it returns. Reentrant reads fail closed. Do not add model/equipment mutation to this bridge.
- `owots_appearance_lab.get_adapter_snapshot()` is the generic alias of the same read-only contract, usable by independent adapters such as 2B. Both aliases require the uninstalled companion runtime candidate.
- User authorized changes/build/install for OWOTS. Native DLL replacement requires the game to be closed; preserve the installed DLL before replacement.
- Independent ImGui windows must not force the REF main menu open. Input handling must cover window messages, DirectInput, cursor unlock and restoration when capture ends, while respecting Input Passthrough.
- `m_external_ui_active` follows ImGui capture while the main menu is hidden. Current changes are a candidate, not live input acceptance. Test close, focus loss, text entry, gamepad and plugin unload before claiming completeness.
- Native Release build passed via `cmake --build build --config Release --target REFramework --parallel 4`. Candidate copied to sibling `_validation/owots-appearance-20260914/ref-independent-input/dinput8.dll`; not installed. Do not overwrite the running game's DLL.
- Icon ABI exports owots_ui_icon_load/release/draw. Release marks handles for render-thread collection; reset_atlas runs before controlled ImGui context destruction. Read fresh UV/TexRef on each draw, cap input size/dimensions and cache count. Source-only: font atlas reset outside the framework path and final visual/resize acceptance remain unverified.
- `src/WardrobeIcons.cpp` compiles stb_image with `STBI_ONLY_PNG`/`STBI_ONLY_JPEG` plus `STBI_ONLY_BMP`/`STBI_ONLY_TGA` (added 2026-09-17 so MOD icons need not be PNG). WEBP is intentionally unsupported (no libwebp dependency). Built candidate `build/bin/REFramework/dinput8.dll` SHA256 `f6f79c762a9f0c2f376e4d5189cc1725128347c62226e70cf1b43d7e4b495792` was installed to the game after closing it; the previous DLL is backed up at workspace `_validation/reframework-native-20260917/dinput8.pre-tga-bmp.dll`.
- Native icon candidate builds successfully. `dev/wardrobe-icon-tests` passes synthetic RGBA decode, missing/corrupt fallback, CPU atlas growth/reset and deferred release. GPU/backend and visual tests remain outstanding; no installation yet.
- Installation update: after normal game exit on 2026-09-14 14:14 UTC, the combined input/icon DLL was installed (SHA256 4c018316ff972b27d15648548b8f48f5a9368f87d8d4a09163fe0ab7586b369e). Original is backed up at sibling `_validation/owots-appearance-20260914/pre-wardrobe-native-dinput8.dll`. Game has not restarted; input, GPU/backend and visual acceptance are still outstanding. See sibling re-engine-mcp-CN/OWOTS_APPEARANCE_HANDOFF.md.
- 2026-09-15: user accepted basic independent menu operation after restart. New uninstalled boxed-image candidate reserves requested item bounds, centers aspect-preserved pixels with letterboxing and rejects nonfinite bounds. Portrait/landscape image-quad and ImGui item tests plus native Release build pass. Candidate lives in sibling `_validation/owots-appearance-20260914/ref-wardrobe-boxed/dinput8.dll`; do not replace the running game's DLL while user tests C# wardrobe V2.
- Keep game files and private extracted assets out of Git. The appearance lab and requirements live in the sibling re-engine-mcp-CN repository.
- PluginManager reload/unload runs the optional exact `public static bool CanUnload()` contract for every loaded assembly before invoking any exit point or unloading a context. A missing method remains compatible; a false result, reflection failure or exception cancels the whole operation and retains plugin states. Exit-point cleanup failures also stop the affected context unload, and reload only loads new plugins after a successful unload.
