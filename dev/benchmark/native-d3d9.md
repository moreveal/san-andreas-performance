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
table storage. An unsuccessful packet bootstrap gets one retry before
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
