# San Andreas Performance

An ASI plugin for **GTA San Andreas 1.0 US** in single-player and SA-MP. SAP reduces CPU work in collision checks, pedestrian searches, shadow rendering and text layout while keeping the game's original graphics settings.

**Our goal is smoother play with the FPS counter hidden.** The most important test is moving through a crowded SA-MP market on a low-end PC.

[Download the ASI](https://github.com/moreveal/san-andreas-performance/releases/latest/download/SanAndreasPerformance.asi) · [Releases](https://github.com/moreveal/san-andreas-performance/releases) · [Performance](#performance) · [Build from source](#build-from-source)

## Install

1. Install an ASI loader if you don't already have one.
2. Place **one copy** of `SanAndreasPerformance.asi` next to `gta_sa.exe` or in your loader's `scripts` folder.
3. Start the game. SAP is enabled by default. Press **Ctrl+F12** to open the menu.

**Native Direct3D 9 works out of the box.** DXVK is optional. If you already use DXVK, ENB or ReShade, leave your existing `d3d9.dll` in place. Compatibility with individual graphics mods still needs testing.

To uninstall, close the game and remove the ASI. You can also remove its optional `SanAndreasPerformance.ini` file.

## Check the difference on your PC

The menu updates FPS and mean frame time after each game frame over a rolling 100 ms window. The graph refreshes up to 40 times per second. One switch controls all optimizations.

1. Choose a representative scene and hold the camera still.
2. When prompted, toggle optimizations once. Keep the menu open while SAP measures the second sample.
3. Read the percentage. A negative result means the game ran slower with SAP enabled. Leave the switch in your preferred position.

Both samples include the menu's rendering cost. Moving the camera, closing the menu or a large change in visible objects resets the comparison. If the scene keeps changing, SAP may leave the estimate pending.

Drag the header to move the menu. SAP follows the Windows display language when available and falls back to English. Choose **RU** or **EN** to save an override. Set `Language=auto` under `[Menu]` to follow Windows again.

## Design principles

1. **Keep frame times steady.** Prioritize fewer stalls and better 1% lows in crowds with vehicles, accessories, name tags and 3D text. A higher average FPS is worthwhile only if it preserves smoothness.
2. **Preserve the game and its mods.** Keep native D3D9, draw distance, visual effects, physics and simulation timing intact. Respect existing graphics wrappers and callbacks. If a compatibility check fails, fall back to the game for the affected work.
3. **Keep camera movement responsive.** SAP currently counts game frames only. Any future frame generation must be optional and improve motion without slowing down input, gameplay or browser-based interfaces such as CEF.
4. **Make one ASI enough.** Keep the menu compact and let SAP choose rendering paths automatically. It compares frame times at different scene densities and retries inconclusive comparisons later.
5. **Keep the code small.** Prefer the simplest change that delivers a repeatable improvement. Retire experiments that cost more than they save.

The public ASI excludes the profiler and experimental packet renderer. SAP leaves the foreground FPS limit, VSync and simulation step alone. It does not install an FPS unlocker. When the game continues running in the background, SAP limits it to about 60 FPS.

## Performance

### Release measurements

Matched results for the current release candidate are pending. Each row will compare the same gameplay route with and without SAP optimizations.

| Renderer | Baseline FPS | SAP FPS | Change | SAP 1% low |
| --- | ---: | ---: | ---: | ---: |
| Native D3D9 | Pending | Pending | Pending | Pending |
| DXVK | Pending | Pending | Pending | Pending |

Dense multiplayer crowds, live CEF responsiveness, input latency and visual compatibility with ENB and ReShade still need release testing.

### Live DEV observations before RC1

One 2560×1440 session covered 5,218 intervals. Camera paths and scene density differed, so these segments cannot establish a speedup. The 1% low uses the mean duration of the slowest 1% of intervals.

| SAP | Frames | FPS | 1% low | p95 / p99 (ms) | Max (ms) |
| --- | ---: | ---: | ---: | ---: | ---: |
| On | 2,648 | 167.7 | 39.0 | 7.99 / 9.06 | 221.89 |
| Off | 877 | 106.2 | 57.3 | 10.85 / 11.40 | 36.05 |
| On | 1,693 | 156.6 | 63.6 | 7.53 / 8.08 | 51.79 |

The text cache reused 4,248 of 6,061 observed calls with SAP on. A 44-frame stock shadow probe had a 5.59 ms median between single-pass blocks at 4.22 and 3.92 ms. RC1 starts shadow comparisons on the incumbent and cuts costly stock trials short. The worst stall fell outside sampled hook timings. Its cause and the effect of RC1 need in-game verification.

### RC1 live follow-up

All 10,083 intervals at 2560×1440 had SAP enabled. With at least 800 near-list entries, RC1 averaged 128.3 FPS (1% low 29.9, p95/p99 8.77/10.07 ms), previously 138.7 FPS (50.2, 8.39/9.34 ms). The SA-MP sort workload ranges were disjoint (101–222 vs 44–63 items), preventing a matched comparison. All seven stalls over 50 ms spent under 0.6 ms each in ShowRaster. Three shorter stalls spent 27–41 ms there. The longest stalls remain unexplained.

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
