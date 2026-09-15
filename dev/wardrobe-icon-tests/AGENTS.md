# Wardrobe icon regressions

## Key Files
| File | Purpose |
| --- | --- |
| `CMakeLists.txt` | Standalone MSVC test target using existing native Release libraries |
| `main.cpp` | Synthetic RGBA and portrait/landscape fixtures, centered fixed item bounds, missing/corrupt input and atlas lifecycle checks |

## Dependencies
- Build the parent native Release target first. Match its static MSVC CRT; linking conflicting CRTs is not acceptable.

## For AI Agents
- Temporary fixture contains synthetic pixels, no game assets. Remove the exact fixture path after test completion.
- Test the real icon source. CPU atlas success is not DirectX or visual acceptance.
- Inspect emitted image quad positions and ImGui item bounds for non-square previews; preserve aspect ratio, centering and the requested click footprint independently of decoded dimensions.
- Card bounds regression runs real ImGui Selectable geometry with fixed image width and zero horizontal item spacing. `--card-old` reproduces the user's misaligned highlight; CTest uses `--card-fixed`. Keep list mode's full-width behavior separate.
