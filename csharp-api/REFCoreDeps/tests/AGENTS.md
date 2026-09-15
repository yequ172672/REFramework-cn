# Compiler regression

## Key Files
| File | Purpose |
| --- | --- |
| `CompilerRegression.csproj` | SDK-only console test; links production Compiler.cs and SDK Roslyn without NuGet packages |
| `Program.cs` | Generates a CoreLib-referencing enum proxy and compiles a consuming plugin using production reference discovery |
| `AGENTS.md` | Test scope |

## Dependencies
- .NET 10 SDK; optional RoslynDir build property selects deployed Roslyn binaries.

## For AI Agents
- This test requires no game assets and does not start or attach to the game.
- Keep testing the production reference discovery method instead of copying its implementation into the assertion path.
