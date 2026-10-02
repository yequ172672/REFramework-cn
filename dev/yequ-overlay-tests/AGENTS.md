# Yequ overlay native tests

## Purpose

This directory is an independent, synthetic Windows test target for
`src/mods/YequModOverlay.cpp`. It does not load `dinput8.dll`, the framework,
any manager DLL, or the game.

## Rules

- Build output belongs under `_validation/yequ-overlay-tests`.
- Fixtures are temporary directories with a Chinese path component and are
  deleted by the test after each case. Never use the real game directory.
- The manifest `exeName` is taken from the running test executable, so tests
  exercise the runtime identity check rather than a hard-coded game name.
- The test owns only its MinHook hooks and removes them before exit. It must
  not call `MH_Uninitialize`, because the framework's process-wide MinHook
  lifetime is owned by the host.
