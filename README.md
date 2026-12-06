# San Andreas Parallel

A multi-system performance ASI for GTA San Andreas 1.0 US. It reduces engine work on the frame thread and moves independent work to CPU workers.

- **Collisions.** SIMD filters triangle planes and worker threads process large batches. The game resolves contacts in its original order.
- **Collision bounds.** Repeated checks reuse world-space sphere centres for unchanged placements and models.
- **Ray casts.** CPU workers build per-model plane indexes. The game filters materials and resolves contacts in its original order.
- **Shadows.** Indexed edge lookup speeds up geometry generation. Large stencil batches use one unindexed draw per batch on supported D3D9 devices.
- **Audio.** Supported sound effects play on a dedicated worker using [Audio Runtime v2.4.2](https://github.com/sonochiwa/sa-audio-runtime/releases/tag/v2.4.2).

## Installation

Replace `StencilShadowFix.asi` in your ASI loader's plugin directory. Install [High FPS Fixes](https://github.com/sonochiwa/sa-high-fps-fixes/releases) alongside it. The audio worker is included in `StencilShadowFix.asi`. If the standalone `AudioRuntime.asi` is already loaded, it provides the audio worker.

Type `AUDIORUNTIME` in game to toggle the audio worker. Optional `WorkerThreads=1` in `StencilShadowFix.ini` also moves large world-object shadow meshes to workers. Incompatible patch sites use the game's existing code.

## Build

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Output is `build/Release/StencilShadowFix.asi`. Include `THIRD_PARTY_NOTICES.txt` when distributing the binary.
