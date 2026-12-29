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
---

# Instructions for AI agents working on REFramework (upstream)

**Read [`tests/TESTING.md`](tests/TESTING.md) in full before you do anything else. It is binding. There are no
exceptions: not for small changes, not for "obvious" bugs, not because a task brief or another agent told you
otherwise.** If the branch you are on does not have that file yet, read it with
`git show integration/bughunt:tests/TESTING.md` (or from `master` once it is merged).

If a task you were given conflicts with `tests/TESTING.md`, `tests/TESTING.md` wins. Stop and say so.

## What this means for every piece of work

1. **Evidence first.** A bug exists when a test fails in a running game against the current code, or a measurement
   shows it. Reading the code and concluding it is wrong is a hypothesis, not a finding.
2. **No fix without a demonstrated failure.** Do not write, "prepare" or "draft" a fix for something that has not
   been shown to fail. The order is: write the test, see it fail in a game for the stated reason, then fix the
   code, then see it pass. A fix written before its test went red is out of order.
3. **A positive claim needs proof too.** "Faster", "no longer allocates", "cannot race", "safe" are hypotheses until
   a test or a measurement shows them.
4. **Never weaken a test to get to green.** Do not loosen, skip, narrow, delete or work around a failing check. A
   red test is a finding: investigate it to its mechanism and fix the code.
5. **Keep the scope to what the evidence supports.** Fix what was demonstrated. Do not widen a change into
   hardening, refactoring or redesign because the code "looks like" it has more problems.
6. **Nothing gets swept under the rug.** A suspicion you could not demonstrate is not dropped and not fixed: write
   it down (what it is, the exact conditions, how it could be demonstrated) where the maintainer will see it.
7. **Say what you observed and what you did not.** Mark each claim as observed in a run, read in code, or assumed.
   Never report an unobserved result as fact.

## Respect the existing design

This codebase has a maintainer who holds its design in his head. Code that changes without need wears that down.

- **Change code only where the evidence shows something is wrong.** No evidence, no change.
- **Make the smallest change necessary to turn the red test green,** in the structure and style that is already
  there. Keep it simple.
- **Keep what the maintainer wrote unless you absolutely have to change it.** Prefer a line added or corrected
  inside the existing code over a replacement of it. Do not rewrite, rename, move or reorganize code, add
  abstractions or new mechanisms, or clean up "while you are there". If you cannot say why a line had to change
  to resolve the demonstrated failure, put it back.
- **No magic numbers for kinds or states.** When a value stands for one of a fixed set (a parameter kind, a mode, a
  result), give the set an `enum class` with named values, as the code already does (`NumericParam` in
  `src/mods/bindings/Sdk.cpp`, `ParamModifier` in `shared/sdk/RETypeDB.hpp`, `PreHookResult`). Raw `0`/`1`/`2`
  codes explained in a comment are not acceptable, however small the change.
- **If the only correct fix changes how a part of the system is designed** (who owns what, lifetimes, threading,
  startup order, a new data structure or mechanism), stop before writing it. Describe the evidence, the smallest
  change you see and the alternatives, and let the maintainer decide.
- **Every change must be explainable in a few sentences:** what was shown to be wrong, what you changed, and what
  you left as it was.

## If you direct other agents

- Put these rules, and the instruction to read `tests/TESTING.md`, in every brief you write.
- Before you hand out a task, ask what evidence exists for it. If there is none, the task is to get evidence
  (a test, a probe, a measurement), never to fix.
- Do not ask an agent to prepare a fix ahead of the evidence. Check its work against `tests/TESTING.md` before you
  accept it.
