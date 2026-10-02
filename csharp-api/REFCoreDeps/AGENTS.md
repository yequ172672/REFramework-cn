# REFCoreDeps guide

## Subdirectories
| Directory | Purpose |
| --- | --- |
| `tests` | Standalone real Roslyn compilation regression using a runtime-generated enum proxy |

## Key Files
| File | Purpose |
| --- | --- |
| `Compiler.cs` | Roslyn source plugin compilation and coherent running-runtime metadata references |
| `GarbageCollectionDisplay.cs` | Managed GC diagnostics |
| `HashHelper.cs` | Hash helpers |
| `PipeServer.cs` | Named-pipe diagnostics bridge |
| `AGENTS.md` | Compiler conventions and validation evidence |

## Dependencies
- Built through the parent C# API build; requires Roslyn and the installed REFramework.NET dependencies.
- Runtime game proxy assemblies can reference System.Private.CoreLib directly. Do not mix SDK reference assemblies with the runtime implementation metadata set.

## Common Patterns
- Preserve PE metadata filtering: runtime directories also contain native DLLs.
- SDK installation must not change whether an otherwise valid source plugin compiles.
- Run `dotnet run --project tests/CompilerRegression.csproj` from this directory to test the actual metadata selection method. RoslynDir can point at the deployed Roslyn dependencies for version-specific verification.
- OWOTS regression evidence (2026-09-14): SDK reference-only compilation failed CS0012 for generated enum types; reference + CoreLib failed CS0518; a coherent runtime reference set passed. After replacing only REFCoreDeps.dll, game restart and MCP compile_status returned status=ok/errorCount=0 for all source plugins.
- Local comparison harness and backed-up DLL live outside Git in `D:\CODE\re\_validation\owots-appearance-20260914`.
- Preserve unrelated Chinese localization changes in the repository.
