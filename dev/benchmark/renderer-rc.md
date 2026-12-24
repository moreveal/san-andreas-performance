# Packet recorder default and rendering checks

The private Win32 benchmark used the recorded 6,000-frame multiplayer clip, hidden window, full staged dependency set, 180 warmup frames and 5,820 measured submissions per run. Each row is one A/B pair in that order. The first pair isolates the setting, the next pair isolates the revision with recording off, and the final pair checks the native backend. Do not add the percentages or compare absolute rates across rows. The screening run overlapped some build work.

| A / B | FPS | Change | p50 ms | p95 ms | p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| DXVK, previous ASI, default vs packets off | 255.36 / 271.02 | +6.13% | 3.79 / 3.56 | 4.60 / 4.44 | 5.14 / 5.03 |
| DXVK, previous vs candidate, packets off in both | 300.16 / 298.46 | -0.57% | 3.32 / 3.35 | 3.81 / 4.00 | 4.32 / 4.58 |
| Native D3D9, previous vs candidate defaults | 312.83 / 314.53 | +0.54% | 3.20 / 3.19 | 3.79 / 3.73 | 4.32 / 4.25 |

## Decision

The DXVK screening baseline installed the recorder but reported both replay modes waiting. Default to no recorder, skip recorder-only trials when absent, and keep the independent world layers eligible. An explicit `[World] PacketRenderer=1` still opts in after restart. Before making recording automatic again, demonstrate actual reuse and repeatable net savings including recording overhead in multiple scenes. Reject unverified sRGB draws from packet compilation.

## Limits

Functional differences are counts per field, not a count of distinct frames.

- `screen.json` had 7356 checkpoints in A. Differences by field were frame 0, game_milliseconds 0, nearby 254, lods 46, time_step 0.
- `finaldx.json` had 7356 checkpoints in A. Differences by field were frame 0, game_milliseconds 0, nearby 447, lods 202, time_step 0.
- `finalnative.json` had 7356 checkpoints in A. Differences by field were frame 0, game_milliseconds 0, nearby 358, lods 93, time_step 0.

These are approximate replay comparisons, not tests of live CEF response, ENB, ReShade, multiplayer input latency or pixel equality. No in-game visual pass was performed. The D3D9 menu fixture tests both languages separately. Keep the candidate private until repeated comparisons, matched game captures and live UI checks meet the [acceptance rules](../../ARCHITECTURE.md).

## CPU and geometry preview

The next DXVK comparison reused one baseline across two candidates at 2560×1440. Each run covered 5,820 submissions after 180 frames of warmup. These development snapshots predate the final hook compatibility and diagnostic changes. The packaged ASI was rebuilt afterwards.

| Configuration | FPS | p50 ms | p95 ms | p99 ms |
| --- | ---: | ---: | ---: | ---: |
| Previous candidate, packets off | 249.288 | 3.797 | 5.224 | 6.501 |
| SSE2 matrices and bone lookup, indexed shadow volumes, packet recording | 242.357 | 3.966 | 5.051 | 5.832 |
| SSE2 and indexed volumes, static PreRender requested, packets off | 259.809 | 3.698 | 4.656 | 5.637 |

The preview preset yielded 4.22% more submissions and a 13.3% lower p99 time in this single comparison. It produced 210 nearby-count and 64 LOD-count differences across 7,356 checkpoints. The matrix, hierarchy and indexed shadow paths executed. PreRender use was unconfirmed. The packet candidate had zero measured packet trials. These results cannot isolate the contribution of individual changes.

### Diagnostic runs

Forcing packet selection produced 6,970 capture jobs and zero matches. Markers narrowed a rejection to missing vertex data. A private probe then mirrored additional declaration-based dynamic vertex streams and confirmed decoded mesh reuse. The combined normal and Early stress run exceeded 180 seconds. These probes change workload and cannot serve as timing comparisons. Public and DEV builds exclude the dynamic stream experiment.

A separate 1,200-frame probe with Early disabled reached packet matching and normal playback during warmup, then exceeded 100 seconds after measurement began. It had no overlapping game process. This does not isolate a cause or demonstrate sustained playback. Before promoting this path, bound capture work per frame and measure the cost of mirroring, validation and playback separately.
