# Native D3D9 and optional DXVK

Grass and packet replay use D3D9 capabilities, readable state, and executable getters. Native tables can live on the heap. Grass checks shader limits, density, resource observers and render state. It reports use only after a successful batched draw. Packet setup checks palette limits, stride, texture stages and managed resources. Ordinary replay preserves callbacks and checks commands and buffer revisions. Early replay requires complete observation, matching initial state and intact callbacks. The recorder remains opt-in on both backends due to [previous losses](renderer-rc.md). Only the native windowed Present queue requires a system-specific patch contract and verified thread barriers.

## Reproduction

Follow the [short replay guide](README.md) with one private build, a recycled full fixture, the same recorded clip and both native and recorded backend options. For variant A add InstrumentationOnly=1 under [Benchmark] to the default INI. A keeps the ASI for offline playback, frame, window and raster instrumentation and skips the optimization installation. B uses the default INI. StartDisabled alone leaves optimization hooks installed. Alternate A/B and B/A at least three times per mode. Supply all run directories to the compare-matrix command. It checks archived evidence, settings, dependencies, workload checkpoints and camera sequences. It cannot requalify a consumed fixture. If visual passes are included, all groups need snapshots. The runner checks actual A8R8G8B8 surfaces without MSAA, a full viewport, one windowed discard buffer and immediate presentation. FPS counts successful frame submissions. The 1% low uses the reciprocal of the mean duration of the slowest 1% of frames rounded up.

## Validation

The initial 1,200-frame screen on an i7-14700KF and RTX 5070 failed because the native camera covered only part of the backbuffer and the DXVK viewpoints differed. The isolated native and DXVK device tests passed pixel equivalence, stream restoration and two resets. Live input latency, day/night, focus and mode changes, dense grass, ENB,
ReShade and other mod chains remain unverified.

## Follow-up with a common RenderWare video mode and camera

The private runner selects an enumerated 32-bit 2560 × 1440 RenderWare
mode before the game queries that mode. This prevents CameraSize from
restoring the native 1440 × 900 viewport after device creation. For a fixed
shot, set SAP_BENCH_CAMERA to six space-separated coordinates (eye XYZ and
target XYZ) before preparing every replay. The bench applies the shot after
game processing and before visibility. Version 3 saves the view and projection
per measured submission. Comparisons normalize signed zero and check the
entire camera sequence. The public ASI contains none of this setup.

One short A/B screen per backend completed on the same hardware and clip.
All four runs had identical view and projection across the 1,020 measured
frames and a full 2560 × 1440 viewport. Both B runs used shadow edges,
workers, stencil, opaque and packed shadows, rain, collision, bounds, ray,
placement, text and alpha ordering. Native additionally reported threaded
presentation. DXVK additionally reported visible and LOD layer use. Grass
was inactive and the packet recorder stayed disabled on both.

The full comparison failed. Native A lost its separate visual pass when a
visible window violated the hidden-run guard. Both backends transitioned
from 931 visible objects and 143 LODs to 473 and 33 at different times,
with visible differences in loaded detail. The earlier Native exit code 1
did not recur during this screen. Its cause and a definitive fix are unproven.

The last 180 frames had the same object counts in all runs. The following
post-hoc diagnostic uses only that interval. One percent low represents
just two frames. Do not extrapolate it to gameplay or use it to pick defaults.

| Backend | Mode | FPS | Mean ms | p95 ms | 1% low FPS |
| --- | --- | ---: | ---: | ---: | ---: |
| Native | A | 303.24 | 3.30 | 3.77 | 82.35 |
| Native | B | 356.66 | 2.80 | 3.54 | 94.20 |
| DXVK | A | 333.49 | 3.00 | 3.26 | 78.73 |
| DXVK | B | 315.61 | 3.17 | 3.68 | 59.70 |

For future performance work preselect a stable post-streaming interval
and repeat both orders, including independent visual controls.

## Visible and LOD status correction

The fixed-camera traces above recorded zero World and Lod selector frames
out of 1,020 on both backends. The old DXVK status was already used on
entry to measurement. It was set before RenderSpan could fall back, so it
does not establish reuse. No per-rejection reason was recorded. Both traces
contain a signed-zero change in the stationary view matrix.

The revised layer path counts only successful cached composition, compares
matrix components numerically without an epsilon, accepts D24X8 as well as
D24S8 with stencil disabled and retries failed initialization after a cooldown.
The public build compiled. Activation and performance after these changes
have not been measured.

## Layer trial timing

The selector previously started sampling after 12 candidate frames, even
when the layer was still building. A new camera, four settling frames, span
registration and six observations can consume all twelve before the first
reuse. A failed span search adds another 15 attempts. Four slow samples
could then trigger the long rejection cooldown without any reuse.

For baked Visible and LOD trials, each candidate block now waits up to 36
eligible frames for successful composition of an existing layer. The first
hit starts the normal warmup. Later misses count toward the measured cost.
No hit defers the trial for five seconds without recording a loss. Failed
device initialization backs off for two wall-clock seconds independently
of selector activity.

Grass and packet trials use the same bounded wait. Grass reports the first
successful multi-blade draw per pass. The private recorder reports a hit
only after successful submission. Normal replay while learning an early
key cannot start an early trial. A baked-layer fallback cannot start a
packet trial. Visible, LOD and alpha use distinct signals.

The saved traces do not record trial phases or rejection reasons. They
cannot establish that early rejection caused the zero selection counts.
Synthetic selector tests cover delayed, absent and expensive reuse across
all nine combinations of pass and cache type.

### Native observer setup

In the last private Native control, packet initialization was unavailable
with recording requested. Replay and early replay remained blocked. Grass
was installed with zero selected frames out of 1,020. The trace lacks
the failed device check and plant counts, so it cannot isolate either veto.

The initial fix checked parent method ownership independently of
table storage. At that revision an unsuccessful packet bootstrap got one retry before
presentation binds on the creation thread. Pre-existing unobserved buffers
remain ineligible. Packet recording remains private and opt-in.

Dense grass can initialize resource observers without a prior world cache
hit. Actual buffer tables must still match. Presentation accepts a wrapped
barrier only when the installed SAP observer still calls that exact barrier.
Benchmark-only markers distinguish setup stages. The isolated Native device
test covers copied tables, invalid methods, pixel equivalence, stream
restoration and two resets. In-game activation, queue coexistence, DXVK,
third-party wrappers and performance after these changes are unverified.

### Short control at f3a45de

Both private runs used the same camera digest, verified 2560x1440 render
contract, 180 warmup frames and 1,020 measured frames. Both qualified as
approximate gameplay. Functional checkpoints differed from capture, so
these are diagnostic samples only. No visual comparison was performed.

| Backend | FPS | Mean ms | 1% low FPS | Normal / early / grass used |
|---|---:|---:|---:|---|
| Native | 265.56 | 3.766 | 98.47 | no / no / no |
| DXVK | 262.84 | 3.805 | 90.45 | no / no / no |

Both recorded packet_device_contract_failed and packet_device_retry.
This groups several checks and does not identify a single failed predicate.
Grass reached candidate counting but never reached the 1,400 threshold.
The old trace cannot distinguish zero plants from a sparse pass.

After this control, replay checks executable getters and readable fill mode
without querying the parent factory. Intercepted commands must still share
the indexed draw owner. Grass can enter the adaptive trial at one full
palette (32 candidates) and stay eligible at 16. Successful submission
is still required for reuse. A new private marker distinguishes nonzero
plant counts. The revised checks passed isolated Native device and selector
tests. Activation and performance after these edits remain unmeasured.

## Recovery of normal replay on both devices

The private recorder now waits for an eligible render range. It no longer
patches the vertex-manager startup call. The original Native trace reported
creation flags 0x54 (including PUREDEVICE), but the actual fill-mode getter
succeeded with SOLID. The live read is checked at setup. Per-range state
reads, shader checks and the matrix palette limits still apply.

Across twelve consecutive Native frames the device table reverted all 51
command slots to their original functions. A one-time retry was insufficient.
SAP reattaches only on the same device and writable table, with all command
predecessors matching and all resource observers still in place. It rejects
foreign replacements, invalidates asset revisions and checks the installed
chain again. The private recorder reserves slots shared with the asynchronous
Present queue, so the queue is inactive during these tests. Public builds
keep the existing presentation path and exclude the recorder.

A dynamic default-pool vertex stream and a managed stream can have different
method tables. SAP observes both where needed and shares observers if their
tables coincide. After a gap in device creation observation, later writes on
the observed device may establish new buffer coverage. This never fills in
missing bytes. The original mirror lifetime, revision, DISCARD and presentation
guards still apply. Incomplete ranges use the stock path.

An intermediate build attempted first-write capture for every untracked
buffer. On DXVK three runs each had two frames over 33 ms and maxima of
159–165 ms. The final change restricts this work to a gap in creation
observation. No backend identification is involved.

### Verification

The following private runs used PacketRenderer=1, the same recorded clip,
a matching camera digest and verified 2560×1440 rendering. Each includes
180 warmup and 1,020 measured frames. These are approximate gameplay
diagnostics. They do not measure the incremental gain against SAP disabled.

| Order | Backend | FPS | Mean ms | 1% low FPS | Max ms |
|---:|---|---:|---:|---:|---:|
| 1 | DXVK | 244.63 | 4.088 | 83.79 | 32.52 |
| 2 | Native | 232.19 | 4.307 | 70.19 | 34.51 |
| 3 | Native | 253.39 | 3.947 | 79.62 | 30.80 |
| 4 | DXVK | 251.19 | 3.981 | 82.01 | 31.34 |

All four runs and two additional Native checks on the final build logged
`packet_normal_played` between measurement start and end. This confirms
successful playback during calibration, without establishing sustained use
or a net improvement. An earlier Native run lost a resource observer after
all command slots reverted. The exact conflicting slot was not logged.
Additional diagnostics now identify the observer or dispatch rejection.
The failure did not recur in the four final Native checks. An interrupted
run flagged by the launcher's concurrent-game guard was excluded.

Early replay remained external. Runtime code differed in both the pixel
shader setter (0x7F9FF0) and tag check (0x49CCE0). Normal playback preserves
these callbacks. Skipping either would require evidence of equivalent
side effects. Grass entered candidate counting but received no positive
plant triangle groups. A separate low camera trial also had none. Batching
still needs a vegetation workload. Neither reducing the threshold further
nor skipping callback checks would validate these paths.

The private and public Release suites passed 11/11 and 5/5 respectively.
The device test includes rejection of a single foreign command in a copied
table. In-game visual equivalence, sustained performance, and compatibility
with additional graphics mods remain unverified.

## Packet recorder default decision after dispatch recovery

Keep PacketRenderer private and opt-in. The earlier DXVK screen in
[renderer-rc](renderer-rc.md) found a cost even when replay was waiting.
The new screen confirmed normal replay during measurement in all six
accepted enabled runs. All six had lower throughput than their paired
disabled runs.

The same private ASI, game dependencies within each backend, recording,
fixed urban camera, hidden window and 2560x1440 render contract were used.
SAP stayed enabled throughout. Only PacketRenderer changed between 0 and 1.
Each run had 180 warmup and 1,020 measured frames. These are approximate
gameplay diagnostics. Functional checkpoint hashes differed, so this does
not establish deterministic simulation or visual equivalence.

The preliminary binary lost device observation twice on Native despite
all 51 command predecessors matching. The revised check accepts ordinary
and executable read/write mappings without changing their protections.
Read-only pages and changed methods still fail. Preliminary runs were
excluded. A separate Native pair with 619 vs 926 nearby objects was also
excluded. Replay comparison now rejects spreads over 10% of the larger
mean for either nearby or LOD counts, allowing one entity in sparse scenes.

| Backend | Pair | Recorder | FPS | Mean ms | p50 ms | p95 ms | 1% low FPS |
|---|---:|---|---:|---:|---:|---:|---:|
| Native | 1 | off | 287.25 | 3.48 | 3.38 | 4.03 | 151.98 |
| Native | 1 | on | 274.85 | 3.64 | 3.56 | 4.28 | 89.23 |
| Native | 2 | on | 276.48 | 3.62 | 3.48 | 4.14 | 85.71 |
| Native | 2 | off | 290.18 | 3.45 | 3.33 | 4.04 | 142.26 |
| Native | 3 | off | 292.43 | 3.42 | 3.34 | 3.86 | 156.43 |
| Native | 3 | on | 285.26 | 3.51 | 3.41 | 3.87 | 114.21 |
| DXVK | 1 | off | 281.92 | 3.55 | 3.44 | 4.13 | 152.54 |
| DXVK | 1 | on | 271.76 | 3.68 | 3.63 | 4.45 | 104.25 |
| DXVK | 2 | on | 275.06 | 3.64 | 3.63 | 4.26 | 107.57 |
| DXVK | 2 | off | 285.12 | 3.51 | 3.40 | 4.03 | 108.98 |
| DXVK | 3 | off | 282.41 | 3.54 | 3.41 | 4.20 | 149.22 |
| DXVK | 3 | on | 281.22 | 3.56 | 3.53 | 4.10 | 110.43 |

Total frames divided by total seconds gave 289.94 to 278.79 FPS on
Native (-3.85%) and 283.14 to 275.96 on DXVK (-2.54%). Median run
1% lows fell from 151.98 to 89.23 and from 149.22 to 107.57 respectively.
The selector requested the visible path for only 88–93 measured frames
and LOD for 90. These counts include trials, not just successful draws.
The recorder remains installed outside trials and reserves slots also
needed by the Native Present queue. That queue ran only with recording
disabled. These results include the cost of that trade-off. Early replay
remained external. No new visual or live UI validation was performed.

Before reconsidering a public default, test whether releasing observation
after rejected trials and restoring presentation eligibility can recover
the inactive cost. Verify a repeatable net gain in additional scenes.

## Releasing idle observers

The profiling-only packet recorder releases command and resource observers at a safe frame boundary when its trial ends without a win. An incomplete first capture can retry within ten seconds of selector time. Shared observers stay installed while another active consumer needs them. Lightweight eligibility checks remain.

Control runs showed normal packet playback followed by retirement on both backends. Native also resumed queued Present after retirement. In the final series only one Native pair passed workload checks. With recording off vs enabled it measured 261.68 vs 257.53 FPS, 3.821 vs 3.883 ms per frame and 95.46 vs 94.15 FPS for the 1% low. That pair had no playback. Visible workload differences invalidated the remaining Native pairs and all DXVK pairs. No repeatable gain was established, so packet recording remains excluded from public builds. Visual equivalence and third-party graphics chains were not verified in this series.
