# San Andreas Performance

Performance fixes for GTA San Andreas 1.0 US and SA-MP. Speeds up collision checks, shadows, world rendering and SA-MP text.

SAP targets the largest measured reductions in frame time while preserving the original image, input response and D3D9 mod chain. We keep the ASI independent of custom graphics bridges and per-launcher workarounds. See the [architecture and acceptance rules](ARCHITECTURE.md).

## Installation

Requires an ASI loader.

1. Download [SanAndreasPerformance.asi](https://github.com/moreveal/san-andreas-performance/releases/latest/download/SanAndreasPerformance.asi).
2. Copy it to your GTA San Andreas folder or your ASI loader's `scripts` folder.

The plugin is enabled by default and works in fullscreen and windowed mode. Press **Ctrl+F12** to open or close the menu. Drag the header to move it and click the optimizations switch to change mode. The four tabs show component installation and observed use in the current session. Hover a row for details. The menu works without SA-MP and uses Windows Raw Input for captured movement and window coordinates when the system cursor is visible. Test your combination of plugins before relying on the preview.

The menu follows the Windows display language on first use (Russian or English, with English as fallback). Click **RU** or **EN** in the header to save your choice in the INI beside the ASI. Set `Language=auto` under `[Menu]` to follow Windows again. FPS counts successful game frame submissions, not monitor refreshes. The graph samples about eight times per second. Hover over it for frame generation status.

If GTA keeps running after it loses focus, the plugin caps it at about 60 FPS in the background.

**DXVK recommended.** If you already use a local `d3d9.dll` (for example ENB or ReShade), keep your existing setup. Copying DXVK over it can break your graphics mods. For a clean installation, copy `x32/d3d9.dll` from the [DXVK release](https://github.com/doitsujin/dxvk/releases) next to `gta_sa.exe`. DXVK enables additional optimizations for grass and world rendering. The ASI also works with Windows D3D9.

## What runs inside the game

The ASI keeps the existing D3D9 device and RenderWare callbacks. It accelerates collision and ray tests, shadow submission and repeated text layout. A frame-time selector tests rendering alternatives separately by scene density. Installation, first use and sustained gains are different observations. Check **Ctrl+F12** for installation and use, then compare frame times.

| Optional INI setting | Work avoided | Compatibility boundary |
| --- | --- | --- |
| `[World] RenderWareCPU=1` | Copies four matrix rows with SSE2 and searches four bone IDs per iteration | Independent code checks for each function. Preserves destination flags, calls the game matrix update and returns the first matching node. |
| `[World] StaticPreRender=1` | Skips a repeated visit whose native path has no remaining work | First visits, active effects, changed getters and unknown code stay native. |
| `[Shadows] IndexedVolumes=1` | Reuses triangle indices when repeated shadow vertices still match bit for bit | Fixed-function position-only batches. Current positions, winding and draw order are preserved. |
| `[World] PacketRenderer=1` | Reuses decoded meshes and groups adjacent same-material draws on DXVK | Experimental. Buffer lifetimes, revisions, coverage, sRGB, draw state and the device route must match. Early replay requires full observation. |

To try the fastest configuration in the table, copy [the preview INI](dev/presets/SanAndreasPerformance.ini) beside the ASI. If you have a custom configuration, merge the four settings above with values 1, 1, 1 and 0 respectively. The preview uses the same public binary and needs no profiler.

Restart after changing these options. They default to zero while testing continues. Packet capture can cost more than it saves. It does not replace the independently selected world layers. Where a stock geometry lock already has a supported direct detour, SAP preserves the previous handler in the call chain. Unknown changes disable dependent reuse. No renderer substitution, frame generation or additional presentation is included.

### Packet compatibility

Normal replay keeps game and plugin callbacks live. It compares commands, rechecks resource revisions and submits eligible adjacent draws in order using the native texture stage. Projection and fog stay under the current device state. Early replay requires unchanged callbacks. If a runtime patch changes one of them, hover over Early replay to see the first changed address. Normal replay remains independently eligible.

The packet renderer remains experimental and off by default. A 6,000-frame DXVK comparison measured **254.35 FPS** with recording off and **236.27 FPS** with forced packet processing. All 8,353 matches played, but the forced workload lost 7.11% FPS. A forced stress run encountered a read fault during offline event delivery. See the [packet investigation](dev/benchmark/renderer-rc.md#packet-timeouts-and-coverage) for reproduction limits, measured replay counts and timing. Keep the default for normal play.

## Short replay results

Each run used a hidden offline replay of the same multiplayer clip. We excluded 180 warmup frames and measured 5,820 game submissions at 2560×1440 with DXVK. The table compares development builds. A single baseline was shared by both candidates.

| Revision | FPS | Median ms | p95 ms | p99 ms |
| --- | ---: | ---: | ---: | ---: |
| Previous candidate | 249.29 | 3.80 | 5.22 | 6.50 |
| CPU and indexed shadows, packet recorder enabled | 242.36 | 3.97 | 5.05 | 5.83 |
| CPU and indexed shadows, static PreRender requested, recorder off | 259.81 | 3.70 | 4.66 | 5.64 |

The last configuration measured **+4.22%** versus the previous candidate. Its matrix, bone lookup and indexed shadow paths executed. PreRender activation was unconfirmed. The packet run preceded the private dynamic stream experiment and did not replay packets during measurement. These are exploratory single runs with differences in visible object counts. They do not predict live FPS or demonstrate identical pixels, interface latency or compatibility with every mod. See [measurements and limitations](dev/benchmark/renderer-rc.md) and the [short replay guide](dev/benchmark/README.md).

## Build

The public build defaults to SAP_PROFILE=OFF. For a private diagnostic build use a separate build directory and pass -DSAP_PROFILE=ON. See [PROFILING.md](PROFILING.md).

```powershell
git submodule update --init --recursive
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The output is `build/Release/SanAndreasPerformance.asi`. [MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.txt)
