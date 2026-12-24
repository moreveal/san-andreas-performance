# SAP private benchmark development

The development instrumentation is enabled explicitly with `SAP_BENCHMARK=ON`.
The default public module contains none of the benchmark sources or dependencies.
The benchmark ASI is built under the private output directory and retains the
normal ASI and INI names.

## Fixture storage

The staging commands historically copied selected game files to isolate writes
and give each run a verifiable dependency inventory. This duplicated large
archives across runs. Do not clone the game installation or stage another copy
of its asset trees for each A/B variant or retry.

Reuse a verified fixture for sequential work where supported. For new fixture
implementations, share only explicitly allowlisted, read-only assets from one
local asset store. Hard links share the same file contents and require the
same volume. Directory junctions and symlinks expose their targets to writes,
so keep their targets limited to verified read-only asset directories. Keep
ASIs, INIs, scripts, saves, caches and logs private wherever a run can write
them. Keep dependency hash checks and never use the live install as a writable
target. If a link is unavailable, stop staging instead of falling back to a
bulk copy.

The existing staging CLI still copies files on a cold stage and rejects
symlinks and junctions in its asset inventory. Use its supported transfer
below where applicable. The cold-staging examples document the existing CLI
interface. Running them as written duplicates assets, so skip those steps
for routine iterations and use existing prepared fixtures.

Finish comparison and retain any needed reports, recordings and recovery
backups before removing a completed run's generated fixture. Verify that
the target is inside the local benchmark output directory, that no process
uses it and that it contains no reparse points before recursive removal.

## Fast sequential iterations

Set `SAP_BENCH_RECYCLE` to the **name** of a completed sibling run before
preparing a new full replay. This consumes the old fixture. Finish any
`compare-replays` verification on it first. Its reports and measurements
remain available, but you cannot launch or requalify it afterwards. Use
separate existing donors for A/B pairs that must coexist.
Only private copies of large audio, model and animation files are moved.
Scripts, executables, configs and logs are never shared. Staging and launch
still verify all dependency hashes. A changed asset fails verification.
After an interrupted transfer, inspect both fixtures before retrying.

## Short replay workflow

Use **only short clips** for iteration. Set `SAP_GAME_ROOT` to the local game
directory and `SAP_REPLAY_CLIP` to a prepared 6,000-frame recording directory.
For optional static mod assets, set `SAP_BENCH_ASSET_DIRS` to a semicolon-separated list of top-level asset directory names. Use identical settings for both variants.
Keep all recordings, fixtures, raw reports, local paths and game identifiers
outside version control. The agent should use the current environment and
never embed machine paths in source. Use the same backend, resolution, clip,
window mode and warmup in each pair. The `--full` switch selects a complete
dependency fixture, not a long recording. See the [published measurements](../../README.md#performance).

```powershell
$game = $env:SAP_GAME_ROOT
$clip = $env:SAP_REPLAY_CLIP
if (!$game -or !$clip) { throw "Set SAP_GAME_ROOT and SAP_REPLAY_CLIP first" }
$probe = 'build/bench/Release/sapbench_game_probe.exe'
$a = $env:SAP_BASELINE_ASI
$b = $env:SAP_CANDIDATE_ASI
$aIni = $env:SAP_BASELINE_INI
$bIni = $env:SAP_CANDIDATE_INI
python -B dev/benchmark/sapbench.py prepare-replay $game --recording $clip --full --asi $a --ini $aIni --variant A --window hidden --directory build/bench/iteration-a
python -B dev/benchmark/sapbench.py prepare-replay $game --recording $clip --full --asi $b --ini $bIni --variant B --window hidden --directory build/bench/iteration-b
python -B dev/benchmark/sapbench.py run-suite build/bench/iteration-a build/bench/iteration-b --executable $probe --timeout 180 --output build/bench/iteration-result.json
```

Use fresh run directories for subsequent builds. The JSON comparison reports
FPS, frametime percentiles, input coverage, feature activity and functional
checkpoint diagnostics. Add `--visual` for a separate image-validation pass.

## Build and tests

```powershell
cmake -S . -B build/bench -A Win32 -DSAP_BENCHMARK=ON
cmake --build build/bench --config Release --parallel
ctest --test-dir build/bench -C Release --output-on-failure
python -B dev/benchmark/test_orchestration.py
python -B dev/benchmark/test_record_deployment.py
```

Private ASI: `build/bench/private/Release/SanAndreasPerformance.asi`.

The tests verify frame trace serialization, parsing, interruption handling,
merged tape ordering, replay measurement boundaries, deployment and restoration
transactions, orchestration gates, and the x86 by-value vector calling convention
in local test fixtures.
They do not measure GTA performance.

## Record one real gameplay session

First prepare a deployment in a fresh directory outside the selected installation.
This command identifies the existing SAP ASI at the game root or under `scripts`,
backs up every file the recorder will replace, creates the private replacements,
and records exact original and deployment SHA-256 values. The selected game is
unchanged by preparation.

```powershell
$game = $env:SAP_GAME_ROOT
$asi = 'build/bench/private/Release/SanAndreasPerformance.asi'
$ini = 'SanAndreasPerformance.ini'
$record = 'build/bench/live-record-01'
python -B dev/benchmark/sapbench.py prepare-live-record $game --asi $asi --ini $ini --directory $record --seconds 300
```

Once the private recording build is ready, close GTA and explicitly apply the
deployment. It refuses to modify the game while any `gta_sa.exe` process is
running, checks every target before replacing any file, and activates the
recording sidecar last. A failed partial application rolls back the files it can
still safely identify.

```powershell
python -B dev/benchmark/sapbench.py apply-live-record "$record/deployment-plan.json"
```

Start the usual game launcher once and play for the selected duration. The
root `SAPBenchRecord.ini` explicitly configures the destination paths and
duration. The private recorder must attach before SA-MP initialization and see
the initial world and spawn. It records processed native clock/controls and
decoded gameplay events, excluding transport authentication and outgoing
commands. The measured segment starts after initial spawn. A late attachment,
unknown required incoming event, or unsuccessful recording results in an
incomplete strict capture. A full-duration capture with complete native tape and
measurement boundaries, known decoded events, and an intact shared ordering may
be ready for an approximate gameplay replay even when initialization or some
opaque incoming events are absent. The inspection reports these coverage gaps.

After the session, close GTA and restore the original deployment before starting
the game again. Restoration checks the exact deployed hashes, disarms the sidecar
first, restores verified backups and removes newly installed recorder files only
when they match the deployment manifest. A concurrent modification is preserved
and reported.

```powershell
python -B dev/benchmark/sapbench.py restore-live-record "$record/deployment-plan.json"
python -B dev/benchmark/sapbench.py inspect-session --native "$record/capture/native.sapctrl" --events "$record/capture/events.sapevent" --output "$record/capture/session.json"
```

The `capture` directory contains `native.sapctrl`, `events.sapevent`,
`functional.sapchkp`, `functional.sapchkp.runtime.jsonl` when measured gameplay
starts and finishes, and `record-plan.json`. An interrupted or invalid recording
cannot be prepared for replay. `inspect-session` verifies the paired tape
contract and reports attachment time relative to native capture start, first
and last decoded event metadata, measurement boundaries, footer readiness
failures, incoming event identifier counts and runtime inventory availability.
It does not print gameplay payloads. Replay preparation also verifies the functional checkpoint format,
count and selected static dependency inventory. The tapes remain local and may
contain gameplay data from the recorded session.

## Prepare and execute offline replay

Prepare a fresh, separate fixture for each run. The full selected-installation
staging strategy preserves the copied static assets, graphics backend, third-party
plugins, scripts and configuration while excluding volatile, account, browser,
security-related or unclassified private data. Each exclusion and exact copied
dependency hash is recorded in the fixture marker. The minimal fixture provided
by the same CLI is suitable for diagnostics only. A full fixture still needs to
prove its actual loaded gameplay inventory and functional equivalence.

The early private replay ASI is staged as `! 000 SAPBench.asi`, with its matching
INI, before the existing client loader. The game launcher creates a separate
local user-files directory and uses a fixed dummy loopback address solely to
initialize the original local client pools. The native transport blocker is
installed before the SA-MP client loads and blocks connection/send operations.
The replay
is intended to run on a trusted local machine with no server traffic. This is
not a general sandbox for untrusted plugins or other processes.

Keep the graphics backend and window mode fixed within each comparison.
Keep the same warmup in every compared run. The default retains up to 180
measured warmup frames while leaving at least 60 frames when available.
The following example accepts explicit baseline and candidate private ASI builds
and INIs, and uses the same recording for a first A/B measurement:

```powershell
$a = $env:SAP_BASELINE_ASI
$b = $env:SAP_CANDIDATE_ASI
$aIni = $env:SAP_BASELINE_INI
$bIni = $env:SAP_CANDIDATE_INI
$probe = 'build/bench/Release/sapbench_game_probe.exe'
$capture = $env:SAP_REPLAY_CLIP
python -B dev/benchmark/sapbench.py prepare-replay $game --recording $capture --full --asi $a --ini $aIni --variant A --window hidden --directory build/bench/a1
python -B dev/benchmark/sapbench.py prepare-replay $game --recording $capture --full --asi $b --ini $bIni --variant B --window hidden --directory build/bench/b1
python -B dev/benchmark/sapbench.py run-suite build/bench/a1 build/bench/b1 --executable $probe --timeout 180 --output build/bench/replay-suite.json
```

For diagnosing one prepared fixture, use `run-replay <directory> --executable
<probe> --timeout 180`. `run-suite` executes two A/B or four A/B/B/A prepared
fixtures in sequence. For repeatability prepare two additional fresh fixtures
with the same B and A identities and use all four directories in the run order.
Use `compare-replays <A1> <B1>` or `compare-replays <A1> <B1> <B2> <A2>` to recheck
existing run artifacts without launching the game. The report states the actual
number of observations per variant; a single A/B pair does not establish run-to-run
repeatability. Both replay execution and comparison return nonzero for unqualified results.

For shorter subsequent benchmarks, derive a measured prefix of the original
complete recording:

```powershell
python -B dev/benchmark/sapbench.py clip-record --recording $env:SAP_RECORDING --frames 6000 --directory build/bench/clip-6000
```

Pass the clip directory as `--recording` to `prepare-replay`. The clip preserves
the original initialization preamble and actual native and decoded semantic
inputs through the selected measured prefix. Only benchmark duration, cutoff,
and footer metadata are derived. Unknown incoming coverage counts conservatively
describe the full recording, since their event timestamps were never captured.
Short clips may characterize only that part of gameplay. If an independently
measured live baseline FPS is available, `compare-replays` or `run-suite` accepts
`--live-baseline-fps <value>` to report the replay-ratio extrapolation as an
estimate, with absolute live FPS explicitly unverified.

Replay preparation retains the recorded graphics backend by default. To test
native system D3D9 when the recording used an identified DXVK root wrapper,
prepare a separate fixture with `--backend native --window hidden`. This option
verifies the captured DXVK identity and hash, then omits only that root DLL from
the staged copy. The selected installation and the rest of the staged rendering
chain are preserved. The deliberate backend difference is recorded, and native
comparisons require observed system D3D9 module evidence. Use the same backend
choice for every A/B input. Check the actual feature activity in the report. Packet rendering requires DXVK.

Each attempted replay preserves the actual launcher logs and status, native replay
status, observations and functional checkpoints that were produced. A successful
timed replay can be followed by a separate validation-only replay at a measured
checkpoint, with an image and a snapshot status, by passing `--visual`. GPU
readback is excluded from the timed trace. The comparison requires all A/B (or
A/B/B/A) runs to have complete and
consistent runtime evidence, including:

- Matching input tape hashes and native sequence/record consumption, successful
  semantic delivery, window state, transport protection and observed absence of
  server connections.
- Expected recorded measurement frame count, warmup and timing configuration,
  actual local-world execution with no foreground or overlapping game, and no
  diagnostic-only replay status.
- Exact static dependency, ASI/INI and tape hashes shared as appropriate between
  repeated variants.

Functional checkpoint differences, visual snapshots and repeatability checks,
observed runtime module identity, renderer ownership and coverage gaps are
reported separately. An approximate gameplay comparison can provide observed
FPS and frame-time deltas without asserting identical simulation or visuals.

The private runtime captures actual loaded-module inventories at gameplay start
and completion. The CLI compares their observed included game module identities
and file hashes, records excluded loaded modules, and checks the renderer code
owner. The current native launcher does not yet emit the full asset-override,
renderer-chain and activation evidence required by the qualification gate.
These are required for claiming full equivalence. An actual completed local-world
measurement may qualify only as `qualified_approximate_gameplay_comparison`, with
`replay_validated=false`. Incomplete or diagnostic-only replay produces
`unqualified_workload` without performance deltas. Static manifest hashes alone
cannot establish that the same modules and asset overrides executed.

## Environment diagnosis

```powershell
python -B dev/benchmark/sapbench.py identify $env:SAP_GAME_ROOT
python -B dev/benchmark/sapbench.py fingerprint $env:SAP_GAME_ROOT --output build/bench/environment.json
```

The inventory hashes the selected installation's game modules, configuration,
and asset files. It identifies the GTA frame contract and supported SA-MP
object contracts directly from the on-disk PE images. The game is not started.
Hashes record file identities without storing configuration contents. The
inventory is preliminary until the loaded runtime modules and asset overrides
are verified.

```powershell
python -B dev/benchmark/sapbench.py probe-desktop --executable build/bench/Release/sapbench_desktop_probe.exe --backend native --mode appcontainer --directory build/bench/native-isolation
python -B dev/benchmark/sapbench.py probe-desktop --executable build/bench/Release/sapbench_desktop_probe.exe --backend (Join-Path $env:SAP_GAME_ROOT "d3d9.dll") --mode appcontainer --directory build/bench/dxvk-isolation
```

The probe renders on a hardware D3D9 device, reads back the render target,
checks its color, calls Present, and checks window visibility and foreground
ownership. AppContainer mode creates a temporary capability-free profile,
copies just the probe and graphics backend, and deletes the profile after
the child exits. No GTA or SA-MP process is started. The profile's token
must have zero capabilities for the test to pass.

Modes `private` and `hidden` test a private Windows desktop and a hidden
window in the active desktop respectively. Use hidden mode for comparisons. Record any backend-specific
failures independently of the gameplay timings.

### Packet diagnostics

With a private benchmark build, `[Benchmark] ProbePackets=1` and
`[World] PacketRenderer=1` exercise all eligible packet paths while
bypassing the timing selector. Resource, shader and device checks still
apply. Inspect the event counters and first occurrence markers in the
local boot log. Use ProbePackets=2 for regular replay only, suppressing
the three Early passes. ProbePackets=3 cycles through 40-frame blocks of
native callbacks, range preparation without recording, normal replay and
Early eligibility. It logs inclusive means in milliseconds and successful
play counts to the private boot log. All four blocks retain the installed
observers. Use a separate PacketRenderer=0 control to measure their cost.

The frame boundary and packet hooks emit diagnostic markers even before
measurement. Use the observation events for measured totals. Check
`asset_observers`, `early_changed_code`, `early_inputs_valid` and
`early_state_saved` before interpreting a zero Early count. A changed
callback must stay live. Leave ProbePackets at zero for representative
timings. Diagnostic results belong in a separate table.

## Frame diagnostics

Set these variables only in a dedicated development process environment before
launching an installation containing the private ASI. An existing public
installation is kept intact.

| Variable | Purpose |
|---|---|
| `SAP_BENCHMARK_MODE` | `observe` for focused gameplay diagnostics. `probe` and `probe-hidden` require a qualified private desktop or fully hidden game window. |
| `SAP_BENCHMARK_OUTPUT` | Absolute, previously unused destination path for binary frame observations. |
| `SAP_BENCHMARK_SECONDS` | Measured wall time, from 1 to 600 seconds. |
| `SAP_BENCHMARK_WARMUP` | Consecutive valid frame intervals excluded from measurement. Default 180. |
| `SAP_BENCHMARK_DETAILED` | Set to 1 for inclusive CPU hook times. Use a separate diagnostic run because instrumentation adds CPU work. Default 0. |

The collector stores raw ServiceFrame intervals and successful ShowRaster
calls, plus feature states, selector choices, and existing SAP counters.
The interval is an engine CPU frame boundary measurement. The raster call
count does not establish a hardware display or GPU completion rate.
After a measurement starts, losing focus, a failed raster call, and a mode or
resolution change interrupt the trace. Data is published at the destination
only after writing a complete file with an explicit completion reason.
The collector uses a bounded in-memory reservation to avoid mid-measurement
allocations and stops if the reservation is exhausted.

```powershell
python -B dev/benchmark/sapbench.py inspect observation.sapbench --output observation.json
python -B dev/benchmark/sapbench.py compare-observations --baseline a1.sapbench a2.sapbench --candidate b1.sapbench b2.sapbench --output diagnostics.json
```

## Experimental semantic input recorder

`SAP_BENCHMARK_SAMP_INPUTS` enables an independent, bounded input journal
when pointing at a new absolute destination. It currently recognizes the
exact supported SA-MP R3 create/delete and object sort contracts. The
recorder installs on the existing verified GTA frame boundary and checks
the method code, including relocation normalization, before installing
the R3 hooks.

The journal contains native object creation/deletion arguments before the
original client call, with the input game frame, timer step, and call order.
The client method's result and nested-call depth are included for future
validation. It stores neither process pointers nor network traffic. It
checks the first object pool for an empty initial state, and reports a
changed pool, unsupported client, thread change, or exhausted capacity.
Inspection reports the remaining missing event categories.

```powershell
python -B dev/benchmark/sapbench.py inspect-inputs experimental.sapinputs --output inputs.json
python -B dev/benchmark/sapbench.py compare-input-results --baseline a.sapinputs --candidate b.sapinputs --output object-validation.json
```

Do not use the experimental journal as a final session recording. Its current
coverage omits the initial world, local controls, remote players, vehicle
state, object changes, material definitions, attachments, text, weather,
audio, streaming inputs, and mod events. The original offline SA-MP
initialization and actual runtime capture need verification on the target
installation before recording the full session.

The object result comparison checks matched input arguments and native
return values. It cannot certify full functional equivalence of the GTA or
SA-MP state. A complete replay validator will need game-state checkpoints
and equivalent coverage of the remaining subsystems.

The R3 method signatures were checked against the MIT-licensed
[SAMP-API](https://github.com/BlastHackNet/SAMP-API/tree/6d4db99ab41f19d1a6a7c6cd48f5878bd1e14b62).
The GPU isolation experiment follows the Windows
[AppContainer launch API](https://learn.microsoft.com/windows/win32/secauthz/implementing-an-appcontainer).

## Image diagnostics

The private module can save a pre-Present backbuffer as a 32-bit BMP in a
separate diagnostic invocation. Set `SAP_BENCHMARK_SNAPSHOT_OUTPUT` to a new
absolute destination and `SAP_BENCHMARK_SNAPSHOT_FRAME` to the required native
game frame counter. Leave `SAP_BENCHMARK_MODE` unset to keep GPU readback out
of the timed observation collector. A failed readback produces an explicit
HRESULT in the adjacent JSON report.

```powershell
python -B dev/benchmark/sapbench.py compare-images --baseline a.bmp --candidate b.bmp --channel-tolerance 0 --max-changed-fraction 0 --output visual.json
```

The comparator checks resolution and RGB differences, ignores the unused
backbuffer alpha channel, and reports changed pixels and channel errors.
The tolerances must eventually be calibrated using repeatable A/A replay
runs. A matching image alone does not qualify a replay.

## Exclusive frame timing

For a private diagnostic run set `SAP_BENCH_DETAIL=1` during preparation.
The plan stores the setting. The boot log contains `cost` rows in microseconds
per measured frame. The interval starts at the SAP service boundary. Timings
run from one observed entry to the next, including other work in between.
Missing markers merge into the preceding interval. A zero row is not evidence
of zero work. Presentation includes the outer wrapper and any driver waits.
Between includes replay input delivery. Inclusive SAP timers overlap this
breakdown and must never be added to it. Only intervals whose sum exactly
matches the recorded frame ticks are counted. The CLI reports a completed
diagnostic separately and excludes it from performance comparisons.
Unset the variable before timing A/B variants.

## Whole-plugin comparison

Use one unchanged private ASI and two copies of the same INI. Put
`StartDisabled=1` under `[Benchmark]` in the OFF copy only. This asks for
the normal master-switch transition in replay before measurement. The
hidden runner does not poll physical keyboard shortcuts. The setting does
nothing outside private replay. Installed hooks and any persistent startup
changes remain present in both modes.

Leave `SAP_BENCH_DETAIL` unset. Alternate OFF/ON then ON/OFF. Require
`qualified` and check `measured.observation.sap_enabled` in every run report.
An OFF request in the boot log alone is insufficient. Reject a run whose
measured switch value differs from the intended variant. Keep the same
clip, warmup, backend and window mode. Compare p95 and p99 alongside FPS.
This measures the effect of the master switch with the ASI loaded.

## Entity and material diagnostics

For a separate private diagnostic set `SAP_BENCH_DETAIL=1` and add
`RenderCalls=1` under `[Benchmark]` in the input INI. The observer only
redirects known US direct call sites that still target the expected game
address. Nested timers split world and fading by entity route, building
material preparation and indexed submission. The last includes the native
RenderWare flush and the driver call. The calls field is a total over the
accepted frames for nested rows. Top-level markers have no call counter.

The world group consists of world, near, distant, building and building_draw.
The fading group consists of fading, alpha_opaque, alpha_atomic, alpha_clump,
alpha_building and alpha_draw. Alpha_opaque refers to the ordinary non-road
renderer reached from the fading callback. It does not assert pixel opacity.
The two parent rows are residual time. A skipped call site can move work
back to a parent. Markers in the native rendering code can invalidate
code checks for baked layers. Thousands of extra timers perturb timings.
Never use these runs for performance acceptance.

The draw_neighbors line counts consecutive observed building draws with
the same resource entry after a triangle list, then matches on texture
pointer and flags, then contiguous triangle-list indices with the same base
vertex. The tracker resets at observed entity boundaries. Unobserved calls,
state changes, shader changes and resource mutations can still prevent a
merge. These counters only screen for opportunities. They never authorize
reordering, skipping native callbacks or submitting cached geometry.

## Matched Native D3D9 and DXVK runs

Use one private build and one short clip for all four configurations. Older v1 and v2 traces remain readable for diagnosis. Use v3 traces for the matrix.

| Backend | A · instrumentation only | B · SAP enabled |
| --- | --- | --- |
| `--backend native` | Default INI plus `InstrumentationOnly=1` under `[Benchmark]` | Default INI |
| `--backend recorded` | Same A configuration with the recorded DXVK wrapper | Same B configuration with the recorded DXVK wrapper |

1. Reuse a verified fixture. Keep window mode, warmup, assets, camera route and graphics settings fixed. A retains offline input and measurement hooks. The menu switch and `StartDisabled` leave optimization hooks installed and cannot substitute for A.
2. Alternate A/B and B/A for at least three pairs per backend. Check the actual backbuffer, viewport and camera raster. Use A8R8G8B8 without MSAA, one windowed discard buffer and immediate presentation.
3. Pass all run directories to `compare-matrix`. Check the archived settings, workload, camera and dependency evidence. A consumed fixture cannot be requalified. If collecting images, include all four groups.
4. Report successful game submissions per second. For 1% low FPS, take the reciprocal of the mean duration in seconds of the slowest 1% of frames, rounding the sample count up. Keep rejected runs out of aggregates and record why they failed.

Publish only matched results in the [main README](../../README.md#performance). Leave missing comparisons pending. Keep raw reports and module inventories local.
