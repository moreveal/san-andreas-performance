# Stencil Shadow Fix

A GTA San Andreas 1.0 US ASI that replaces repeated linear edge searches in stencil shadows with an indexed lookup. Edge order, shadow limits, and frame timing are preserved. Use it alongside [High FPS Fixes](https://github.com/sonochiwa/sa-high-fps-fixes/releases) for high-FPS gameplay fixes.

## Installation

Place `StencilShadowFix.asi` in your ASI loader's plugin directory. Normal operation requires no INI. The plugin checks the original call sites before patching them.

Optional worker mode builds the sides of large world-object shadows from private snapshots. Put `StencilShadowFix.ini` beside the ASI and set `WorkerThreads=1` to test it. This mode requires the original stencil routines and defaults to off.

## Build

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Output is `build/Release/StencilShadowFix.asi`.
