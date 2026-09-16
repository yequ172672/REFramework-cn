# Development helpers

## Subdirectories
| Directory | Purpose |
| --- | --- |
| `wardrobe-icon-tests` | Standalone CPU decoder/ImGui atlas lifecycle regression executable |
| `wardrobe-adapter-tests` | Standalone callback bridge lifecycle and concurrency regression executable |

## For AI Agents
- Preserve existing development tools. Icon tests compile the actual native source and link the checkout's Release ImGui/freetype libraries; build output belongs under workspace `_validation`.
- Tests do not validate GPU upload or game visuals. Do not load the framework DLL into a test host just to test decoding; that would invoke its game hooks.
