# San Andreas Performance

Performance fixes for GTA San Andreas 1.0 US and SA-MP. Speeds up collision checks, shadows, world rendering and SA-MP text.

SAP targets the largest measured reductions in frame time while preserving the original image, input response and D3D9 mod chain. We keep the ASI independent of custom graphics bridges and per-launcher workarounds. See the [architecture and acceptance rules](ARCHITECTURE.md).

## Installation

Requires an ASI loader.

1. Download [SanAndreasPerformance.asi](https://github.com/moreveal/san-andreas-performance/releases/latest/download/SanAndreasPerformance.asi).
2. Copy it to your GTA San Andreas folder or your ASI loader's `scripts` folder.

SAP starts enabled. Press **Ctrl+F12** to open or close the menu. Drag the header to move it. The public menu shows FPS, frame time, recent history and one optimizations switch. The four diagnostic tabs are exclusive to DEV builds.

For a local estimate, hold the camera still until the switch prompt appears, then change mode once and wait for a percentage. A negative value means lower FPS with SAP enabled. Both windows include the cost of the open menu. Moving the camera, changing the visible population significantly or closing the menu discards the comparison. A fluctuating scene can leave the estimate pending.

The menu follows the Windows display language on first use (Russian or English, with English as fallback). Click **RU** or **EN** in the header to save your choice in the INI beside the ASI. Set `Language=auto` under `[Menu]` to follow Windows again. FPS counts successful game frame submissions, not monitor refreshes. The graph samples about eight times per second.

If GTA keeps running after it loses focus, the plugin caps it at about 60 FPS in the background.

**DXVK recommended.** If you already use a local `d3d9.dll` (for example ENB or ReShade), keep your existing setup. Copying DXVK over it can break your graphics mods. For a clean installation, copy `x32/d3d9.dll` from the [DXVK release](https://github.com/doitsujin/dxvk/releases) next to `gta_sa.exe`. DXVK enables additional optimizations for grass and world rendering. The ASI also works with Windows D3D9.

## What runs inside the game

The ASI keeps the existing D3D9 device and RenderWare callbacks. It accelerates collision and ray tests, shadow submission and repeated text layout. A frame-time selector tests rendering alternatives separately by scene density. On ambiguous paired measurements it keeps the current decision and retries later. Baked world layers wait for a stationary view before querying targets and scanning object lists. Changes to known entry points disable dependent reuse where the original call chain cannot be preserved.

### Private experiments

The public build excludes the command recorder and packet renderer. The [DEV preset](dev/presets/SanAndreasPerformance.ini) is for diagnostic builds only. RenderWare CPU routines, static PreRender skipping and indexed shadow volumes are still under evaluation. The additional world-transform experiment requires both RenderWareCPU=1 and WorldBasisTrial=1 with packet recording off. It changes the code contract checked by the packed shadow path and can prevent that path from installing.

### Packet compatibility in DEV

Normal replay keeps game and plugin callbacks live. It compares commands, rechecks resource revisions and submits eligible adjacent draws in order using the native texture stage. Projection and fog stay under the current device state. Early replay requires unchanged callbacks. If a runtime patch changes one of them, hover over Early replay to see the first changed address. Normal replay remains independently eligible.

The packet renderer remains experimental and off by default. A 6,000-frame DXVK comparison measured **254.35 FPS** with recording off and **236.27 FPS** with forced packet processing. All 8,353 matches played, but the forced workload lost 7.11% FPS. A forced stress run encountered a read fault during offline event delivery. See the [packet investigation](dev/benchmark/renderer-rc.md#packet-timeouts-and-coverage) for reproduction limits, measured replay counts and timing. Keep the default for normal play.

## Short replay results

### Whole-plugin effect

With one private ASI and the master switch OFF/ON, median run FPS on a short
DXVK replay went from **175.25 to 230.32 (+31.42%)**. Three runs per mode,
1,020 measured frames each. The ON runs ranged from 201.92 to 276.38 FPS.
One pair had worse p99. Object counts differed and functional checkpoints
diverged from the recording. This is a local estimate for the whole switch.
See the [six runs and world draw analysis](dev/benchmark/world-rendering.md).

### Earlier tuning changes

The earlier A/B/B/A screen used DXVK at 2560x1440 with public settings in private benchmark binaries. Each replay measured 5,820 submissions after 180 warmup frames. Mean run FPS moved from **230.81 to 235.89 (+2.20%)**. Run-to-run spread was larger than the difference. One pair had worse p99. The 5% target without a tail regression remains open.

| Run | FPS | p95 ms | p99 ms |
| --- | ---: | ---: | ---: |
| A1 baseline | 238.80 | 5.19 | 6.18 |
| B1 adaptive changes | 242.35 | 5.04 | 6.05 |
| B2 adaptive changes | 229.43 | 5.44 | 6.55 |
| A2 baseline | 222.82 | 5.43 | 6.38 |

World and fading intervals together accounted for 1.47 ms of a 3.89 ms diagnostic frame. See [timings, discarded variants and limits](dev/benchmark/frame-cost.md), [earlier renderer experiments](dev/benchmark/renderer-rc.md) and [replay instructions](dev/benchmark/README.md).

## Build

The public build defaults to SAP_PROFILE=OFF. For a private diagnostic build use a separate build directory and pass -DSAP_PROFILE=ON. See [PROFILING.md](PROFILING.md).

```powershell
git submodule update --init --recursive
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The output is `build/Release/SanAndreasPerformance.asi`. [MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.txt)
