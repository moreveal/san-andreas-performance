# Short replay screening

## Setup and acceptance

All runs used offline hidden DXVK at 2560x1440 and at most 6,000 recorded frames.
The first 180 frames were warmup. No frame generation or new graphics backend.
A cold full fixture took 73.39 s to prepare. Reusing verified private assets
took 4.72, 5.49, 5.01 and 4.60 s in the main series. These times cover
prepare-replay only. The game still boots for each run. See the [guide](README.md)
for donor lifetime and verification.

## Timing attribution

A separate 1,200-frame diagnostic with the CPU and indexed shadow experiments
enabled and the packet recorder off measured 3.892 ms per frame. All 1,020
measured frames reconciled to their recorded tick totals. The seven largest
intervals account for 87% of elapsed time. Each label names a boundary.
The intervals include intervening callbacks and waits. They do not measure
isolated GPU work or the CPU cost of one function.

| Interval | Mean ms |
| --- | ---: |
| World rendering | 0.821 |
| Fading entities | 0.651 |
| After shadow marker, including stencil | 0.505 |
| Presentation including client work | 0.470 |
| Game processing | 0.390 |
| Between frames including replay delivery | 0.292 |
| Render list | 0.257 |
| Other intervals | 0.507 |

The inclusive stencil timer was 0.443 ms inside the third row. PreRender
was 0.084 ms. Never add nested timers to the table.

## Default settings

A used the pre-experiment renderer with benchmark instrumentation. B used
the tuning and view gate through fddde00. Both used the same menu-only INI
and a closed menu. Instrumented builds include private code, with packet
recording, experimental CPU paths, indexed volumes and detail capture off.

| Order | FPS | p95 ms | p99 ms | Mean nearby | Mean LOD |
| --- | ---: | ---: | ---: | ---: | ---: |
| A1 | 238.803 | 5.193 | 6.178 | 801.1 | 128.4 |
| B1 | 242.347 | 5.035 | 6.048 | 796.3 | 127.9 |
| B2 | 229.427 | 5.444 | 6.545 | 795.4 | 127.8 |
| A2 | 222.820 | 5.431 | 6.380 | 794.8 | 127.7 |

The arithmetic means of run FPS differ by +2.20%. Both B runs selected
single-pass shadows in 5,818 of 5,820 frames. A1 selected packed submission
in 5,802 frames. A2 selected neither shadow accelerator for most frames.
Selector counts indicate decisions, not successful draws. World layer
hooks installed but reuse was not confirmed. The new gate avoids scheduling
baked layers on moving views. It does not speed up every native world draw.

The effect is smaller than the spread and B2 missed the p99 guard.
This is a screening result only. All four run reports qualified individually.
The consumed fixtures were not retained for a paired compare-replays audit.
Scene counts differ. Pixel equivalence, input latency, native D3D9 performance,
live server performance and compatibility across arbitrary ASIs remain unverified.

## Rejected defaults

* The 1,200-frame CPU experiment plus selector changes produced 219.38
  and 219.88 FPS against 269.27 and 257.16 in the controls. The experimental
  world transform changes a contract needed by packed shadows. These runs
  cannot isolate the cost of SSE2 alone. Removed WorldBasisTrial because it conflicted with packed shadows.
  Measure CopyBasis and FindNode separately before promoting either.
* A one-pass scratch gather plus default packed submission on the 6,000-frame
  clip measured 231.96 FPS and 6.88 ms p99 against 250.38 FPS and 5.35 ms p99
  in the next control. Both selected packed shadows for over 5,800 frames.
  Dropped both changes. A single pair cannot establish causality.

* Removed StaticPreRender and its preset entry. Of 90 archived startup
  logs, 17 had a saved INI requesting it and none recorded installation
  or use. These are mixed revisions, not 17 controlled tests. Keep timing
  the native PreRender stage. Reconsider skipping work only with a
  reproducible eligible scene and confirmed stock code contracts.
* Matrix and bone lookup markers each appeared in 30 startup logs.
  Run paired CPU-only trials in a dense scene with shadows held constant.
  For indexed shadows, hold CPU settings fixed and compare high-volume
  scenes. Activation alone does not establish a performance benefit.

## Checks and next measurement

The D3D9 test cycles textures, dynamic geometry and culling state around the
menu and stencil guard. It checks restored bindings and four device resets.
The compatibility test mutates observer entry bytes before and after the
simulated installation. These are controlled fixtures, not a live third-party
ASI suite. Next split world and fading by callback category and draw count
before changing command submission. Keep packet capture in DEV.
