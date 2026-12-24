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

Forcing packet selection produced 6,970 capture jobs and zero matches. Markers narrowed a rejection to missing vertex data. A private probe then mirrored additional declaration-based dynamic vertex streams and confirmed decoded mesh reuse. The combined normal and Early stress run exceeded 180 seconds. These probes change workload and cannot serve as timing comparisons. At this checkpoint the dynamic stream experiment was private.

A separate 1,200-frame probe with Early disabled reached packet matching and normal playback during warmup, then exceeded 100 seconds after measurement began. It had no overlapping game process. This does not isolate a cause or demonstrate sustained playback. Before promoting this path, bound capture work per frame and measure the cost of mirroring, validation and playback separately.

## Packet timeouts and coverage

These are separate diagnostic runs. All used short clips with the recorded backend. The forced workload bypasses timing selection. It cannot establish the expected speedup of an ordinary installation.

The 100-second timeout was reproducible with Early disabled. Frame counters continued advancing. In 40-frame blocks, the original ShowRaster call and surrounding work took about 75–119 ms per frame even during blocks without packet playback. Range preparation took about 0.25 ms. Replacing the eight-sampler shader alone did not resolve this. The working change stopped copying mapped uploads during presentation and invalidated old buffer coverage. ShowRaster returned to 0.32–0.54 ms in the measured portion of a 320-frame probe. A separate recorder-off control observed 0.31–0.45 ms. These timings identify an expensive interaction with presentation. They do not identify a specific overlay.

| Development run | Measured frames | Matches | Normal plays | Early plays | FPS | p99 ms | Worst ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Skip all DISCARD and NOOVERWRITE copies | 1,020 | 0 | 0 | 0 | 232.82 | 5.86 | 31.56 |
| Ordered replay, initial dynamic upload allowed | 1,020 | 3,527 | 3,527 | 0 | 240.29 | 5.48 | 137.66 |
| Recorder off, concurrent build activity | 1,020 | 0 | 0 | 0 | 220.85 | 8.21 | 31.27 |

In ordered replay 8,396 ranges entered the recorder. The two largest spikes were measured at zero-based frame indices 77 and 629. Neither recorded a capture job and the second had no replay at all. The timings do not attribute the spikes to a specific operation. The concurrent build invalidates the last row as a speedup baseline.

The disk image matched the expected 1.0 US code regions. Runtime validation found a changed pixel shader setter at 0x7F9FF0. All asset observers installed, but skipping callbacks could suppress the external change. Normal packet playback remained available.

The subsequent build excluded dynamic DISCARD ranges over 64 KiB and retired repeatedly discarded streams. Its first forced 6,000-frame attempt ended in a read fault. The private module's code section matched a relinked symbol map. The call stack included the benchmark control hook and semantic event pump. No timing from the failed run is included. This does not establish a fault in either the renderer or the replay engine. Keep the experiment opt-in until repeated tests, live UI checks and matched visual captures succeed.

### Same-binary stress comparison

Recorded DXVK backend at 2560×1440, hidden window, 6,000-frame input and 180 warmup frames. Both configurations used the same private ASI, CPU preset and asset set. The control followed the failed attempt. The candidate ran again in a fresh fixture. The CLI qualified this pair for approximate gameplay only. One successful pair does not establish a stable speedup or a crash rate.

| Configuration | FPS | p50 ms | p95 ms | p99 ms | Worst ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| PacketRenderer=0 | 254.35 | 3.78 | 4.81 | 5.71 | 31.23 |
| PacketRenderer=1, ProbePackets=1 | 236.27 | 4.05 | 5.14 | 5.82 | 32.69 |

Forced replay lost 7.11% FPS and added 0.301 ms per frame on average. Of 36,167 accepted ranges, 27,571 stayed native, 243 were capture jobs and all 8,353 matches played normally. Zero Early plays were expected with the changed shader setter. Both runs submitted 5,820 measured frames with zero frames over 33 ms. Of 7,356 checkpoints, nearby counts differed at 330 and LOD counts at 131. Frame number, game clock and time step matched. No paired images were captured.

Keep PacketRenderer off by default. Normal replay still pays for native callbacks, scanning about 3 million eligible objects in this run and validating actual commands. The 40-frame diagnostic blocks suggest range preparation alone can cost about 0.25 ms per frame. Measure range reuse and validation separately before spending more time expanding the GPU batch. Reproduce the intermittent offline delivery fault independently of packet rendering.

The Win32 compatibility and renderer tests passed 100 repetitions each. They exercise changed entry points, 8,193 relative jump offsets, concurrent cross-page reads, 10,000 rewrites per repetition, resource recreation, invalidation and repeated device resets. These are synthetic tests. They do not model arbitrary runtime patch semantics.
