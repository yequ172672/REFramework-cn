# Wardrobe adapter bridge tests

## Key Files
| File | Purpose |
| --- | --- |
| `CMakeLists.txt` | Standalone C++20 test target that compiles the real `src/WardrobeAdapterBridge.cpp` |
| `main.cpp` | Synthetic callback lifecycle, ownership, size-boundary and in-flight unregister tests |

## Dependencies

- A Windows C++20 compiler and CMake/Ninja or Visual Studio generator.
- Only the bridge header/source are compiled; the framework DLL, `dinput8.dll`, Lua and the game are not loaded.

## For AI Agents

- Build output belongs under `_validation/scarlet-manual-migration-20260915/native-bridge-tests`.
- Keep callback tests bounded and synthetic. Never load the installed native DLL or attach to the game to test this ABI.
- The bridge now has a thread-local re-entry guard. The recursive callback test must remain bounded and verify that the nested query returns the unavailable JSON while the outer query completes.
