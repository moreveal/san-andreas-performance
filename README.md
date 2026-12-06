# San Andreas Parallel

A performance ASI for GTA San Andreas 1.0 US. It reduces simulation and rendering work on the frame thread and moves independent work to CPU workers.

- **Collisions.** SIMD filters triangle planes and worker threads process large batches. The game resolves contacts in its original order.
- **Collision bounds.** Repeated checks reuse world-space sphere centres for unchanged placements and models.
- **Ray casts.** CPU workers build per-model plane indexes. The game filters materials and resolves contacts in its original order.
- **Crowds.** Nearby-entity scans compute each sector limit once and quickly reject candidates that cannot enter the nearest 16.
- **Transparency.** An index speeds up insertion into large render lists while preserving depth order and equal-distance ties.
- **Shadows.** Indexed edge lookup speeds up geometry generation. Large stencil batches use one unindexed draw per batch on supported D3D9 devices.
- **Audio.** Supported sound effects play on a dedicated worker using [Audio Runtime v2.4.2](https://github.com/sonochiwa/sa-audio-runtime/releases/tag/v2.4.2).

## Installation

Put `SanAndreasParallel.asi` in your ASI loader's plugin directory. Remove the previous `StencilShadowFix.asi` when upgrading. Install High FPS Fixes alongside it. [High FPS Fixes releases](https://github.com/sonochiwa/sa-high-fps-fixes/releases)

Press **Ctrl+F11** in game to switch between optimized and original engine paths. The ASI starts enabled every session. The HUD confirms each switch. High FPS Fixes runs independently.

Type `AUDIORUNTIME` while the ASI is enabled to toggle the embedded audio worker. A separately loaded `AudioRuntime.asi` keeps its own switch. Set `WorkerThreads=1` in `SanAndreasParallel.ini` to move large world-object shadow meshes to workers. Settings from `StencilShadowFix.ini` carry over. Incompatible patch sites use the game's existing code.

## Build

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Output is `build/Release/SanAndreasParallel.asi`. Include `THIRD_PARTY_NOTICES.txt` when distributing the binary.
