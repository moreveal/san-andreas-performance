# San Andreas Performance

An ASI plugin for **GTA San Andreas 1.0 US** in single-player and SA-MP. SAP reduces CPU work in collision checks, pedestrian searches, shadow rendering and text layout while keeping the game's original graphics settings.

**Our goal is smoother play with the FPS counter hidden.** The most important test is moving through a crowded SA-MP market on a low-end PC.

[Download the ASI](https://github.com/moreveal/san-andreas-performance/releases/latest/download/SanAndreasPerformance.asi) · [Releases](https://github.com/moreveal/san-andreas-performance/releases) · [Performance](#performance) · [Build from source](#build-from-source)

## Install

1. Install an ASI loader if you don't already have one.
2. Place **one copy** of `SanAndreasPerformance.asi` next to `gta_sa.exe` or in your loader's `scripts` folder.
3. Start the game. SAP is enabled by default. Press **Ctrl+F12** to open the menu.

**FPS unlocker:** SAP does not unlock FPS. If you want uncapped FPS, install a separate unlocker compatible with your setup or keep your existing one. SAP leaves the foreground cap, VSync and simulation step alone.

**Native Direct3D 9 works out of the box.** DXVK is optional. If you already use DXVK, ENB or ReShade, leave your existing `d3d9.dll` in place. Compatibility with individual graphics mods still needs testing.

To uninstall, close the game and remove the ASI. You can also remove its optional `SanAndreasPerformance.ini` file.

## Check the difference on your PC

The menu updates FPS and mean frame time after each game frame over a rolling 100 ms window. The graph refreshes up to 40 times per second. One switch controls all optimizations.

Open the menu to see an automatic FPS estimate. SAP compares three seven-frame blocks in order (optimized, native, optimized). It discards two warm-up frames per block and compares the native median with the mean of the two optimized medians. A stable scene can show its first result in 21 frames. Each result stays on screen for at least 1.5 seconds while the menu stays open in the same mode. Noisy blocks, camera movement and drift between optimized blocks can delay the next estimate.

Both sides include the menu. The comparison covers switchable hot paths. Audio, input, weather timing, presentation and installed hooks stay in place. The master switch always reflects your choice. No extra native trials run with the menu closed.

A background comparison may appear while the menu gathers its first pair. **Shadows** covers just automatic shadow trials. A grey value with an age refers to a previous scene. A negative value means the optimized samples were slower in that comparison. Small differences can be noise.

Drag the header to move the menu. SAP follows the Windows display language when available and falls back to English. Choose **RU** or **EN** to save an override. Set `Language=auto` under `[Menu]` to follow Windows again.

## Design principles

1. **Keep frame times steady.** Prioritize fewer stalls and better 1% lows in crowds with vehicles, accessories, name tags and 3D text. A higher average FPS is worthwhile only if it preserves smoothness.
2. **Preserve the game and its mods.** Keep native D3D9, draw distance, visual effects, physics and simulation timing intact. Respect existing graphics wrappers and callbacks. If a compatibility check fails, fall back to the game for the affected work.
3. **Keep camera movement responsive.** SAP currently counts game frames only. Any future frame generation must be optional and improve motion without slowing down input, gameplay or browser-based interfaces such as CEF.
4. **Make one ASI enough.** Keep the menu compact and let SAP choose rendering paths automatically. It compares frame times at different scene densities and retries inconclusive comparisons later.
5. **Keep the code small.** Prefer the simplest change that delivers a repeatable improvement. Retire experiments that cost more than they save.

The public ASI excludes the profiler and experimental packet renderer. SAP leaves the foreground FPS limit, VSync and simulation step alone. It does not install an FPS unlocker. When the game continues running in the background, SAP limits it to about 60 FPS.

## Performance

### 1.3

Some heavily modified clients reported crashes during process shutdown. The cause remains unconfirmed. If this happens, compare with the ASI removed while keeping other mods unchanged. The menu switch leaves the plugin loaded.

One live SA-MP DEV session at 2560×1440 produced the following consecutive segments. The switch disables optimizations while keeping the plugin and recorder loaded. The 1% low uses the mean duration of the slowest 1% of intervals, rounded up to whole frames.

| SAP | Frames | FPS | 1% low | p95 / p99 (ms) | Max (ms) | >16.67 / >33.33 / >50 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| On | 3,529 | 160.3 | 83.2 | 7.78 / 9.00 | 41.25 | 3 / 1 / 0 |
| Off | 1,764 | 113.4 | 70.4 | 10.78 / 11.71 | 45.68 | 1 / 1 / 0 |
| On | 687 | 145.4 | 111.0 | 7.61 / 8.15 | 10.01 | 0 / 0 / 0 |

Camera routes and durations differed. Matching 162 one-to-one pairs by camera position (within 5 game units), heading (0.175 rad), near/LOD counts (60/15) and attachment queries (4) gave 140.1 FPS enabled and 108.9 disabled. Mean shadow processing fell from 0.63 to 0.27 ms. This short subset cannot establish tail latency or a general speedup.

An earlier off segment recorded a 4.96 s pause, including 4.95 s after ShowRaster returned. Both modes also showed occasional delays before ShowRaster. The trace cannot identify the responsible call. Backend-specific comparisons, low-end hardware, dense player crowds and compatibility with CEF, ENB and ReShade still need verification.

A separate 2560×1440 trace on a modified installation recorded 27 stalls over 50 ms across 26,568 intervals, including seven with optimizations disabled. The longest interval was 835.53 ms with 46.88 ms of main-thread CPU time. The world optimization declined an incompatible render callback. The cause of the waits remains open.

A later DEV recording included startup. SAP installation took 380 ms. Two early intervals spent 1.81 and 2.05 seconds on the main thread. After the first ten seconds, all five stalls over 50 ms coincided with over 1 MiB of process reads. Only 26 of 24,544 intervals crossed that read threshold. These counts include cached and asynchronous I/O. They cannot establish disk latency or name the responsible module.

SAP now checks forward and reverse collision scans independently. A patched group selector leaves grouped scans on the original path. If the game audio factory is redirected or cannot be verified, SAP leaves audio handling to the existing backend. Live activation, impact on exit stability and performance on this configuration remain unverified.

### Menu estimator check

Feeding 24,544 unchanged-mode frame intervals to both estimators reduced the median absolute apparent change from 5.82% to 2.24%. The new estimate still had 9.62% absolute error at p95 in this check. This tests measurement noise only. It does not measure an FPS improvement.

### CPU microbenchmarks

On an i7-14700KF (Win32 Release, seed 42), sorting 1,000 shuffled SA-MP object keys took 31.1–32.5 µs at p95 with comparison sort and 7.0 µs with stable radix sort (three alternating pairs of 2,048 samples). SAP keeps comparison sort for small or nearly ordered lists. This measures key sorting only. Live activation and frame-time impact remain unverified.

In a separate synthetic scan of 200 actor records with three accessories each, packing all ten slot flags together reduced p95 from 497–509 to 422–431 ns per lookup (three alternating pairs, 2,048 batches of 32 searches each). The scan excludes player-pool traversal and rendering.

### Earlier development measurements

In one short DXVK replay, median FPS rose from **175.25 to 230.32 (+31.42%)** when the SAP switch was enabled. The same diagnostic ASI stayed loaded in both modes.

| SAP switch | Median FPS | Run range | Median p99 frame time |
| --- | ---: | ---: | ---: |
| Off | 175.25 | 171.19–190.50 | 7.52 ms |
| On | 230.32 | 201.92–276.38 | 7.03 ms |

The test used a Core i7-14700KF and RTX 5070 at 2560×1440. Each mode ran three times with 180 warmup frames and 1,020 measured frames per run. Visible object counts varied, simulation checkpoints differed from the recording and one pair had worse p99 with SAP enabled. This test cannot predict live server FPS or establish which renderer is faster.

<details>
<summary>Why packet replay stays out of the public build</summary>

With SAP enabled throughout, turning on the experimental recorder reduced aggregate FPS over three pairs per backend. Native D3D9 went from 289.94 to 278.79 (−3.85%) and DXVK from 283.14 to 275.96 (−2.54%). Recording also competed with queued presentation on native D3D9.

The diagnostic build now releases idle observers. Only one subsequent native pair met workload checks, and it had no packet playback. No repeatable gain has been demonstrated. A separate retained-mesh experiment was removed after mean FPS fell from 234.59 to 206.54.

</details>

## Build from source

Use Windows, CMake 3.21 or newer and Visual Studio with the MSVC x86 C++ toolchain.

```powershell
git submodule update --init --recursive
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The public plugin is written to `build/Release/SanAndreasPerformance.asi`. Use a separate build directory for [profiling](dev/PROFILING.md).

[MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.txt)
