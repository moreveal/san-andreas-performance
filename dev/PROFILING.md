# SAP diagnostic build

Use the usual Win32 configuration with -DSAP_PROFILE=ON. The option defaults to OFF.
This build stays loaded until process exit so a background CSV writer cannot run in an unloaded ASI.
Install only one copy. Keep the existing INI and D3D9 backend.

## Recording in game

Open **Ctrl+F12**, click **Start recording**, close the menu and play. Click a row with a switch to change just that optimization for the current process. The master switch remains independent. Menu intervals are recorded separately. Exclude rows with menu=1 from gameplay statistics. Unfocused intervals are excluded. Resume play after each change. Click **Stop recording** and allow two seconds for the background writer before quitting.

For startup stalls, expand **Diagnostics** and enable **Record next launch** before exiting. DEV clears the one-shot INI setting before starting capture at the next service boundary. A read-only configuration prevents arming. Menu comparisons are labelled as in manual capture. The summary records SAP installation duration, the gap to the first service boundary and the time from that boundary to recorder initialization. It cannot observe work before the ASI loads.

The DEV build saves two CSV files per process under **Documents / GTA San Andreas User Files / SAP**. If the directory is unavailable it uses the Windows temporary directory. Capture starts off. There is no network upload, video, audio, screen capture, chat, player name or server address in these files.

- `SAP-YYYYMMDD-HHMMSS-PID.csv` contains window summaries, disabled feature names, hook status and timing samples. A blank 1% low means fewer than 100 intervals in that window.
- `SAP-YYYYMMDD-HHMMSS-PID-frames.csv` preserves frame order, game frame number, resolution, camera position and heading, near and LOD list sizes, observed SA-MP object sort items, attachment queries, font calls and cache hits. These are counts at instrumented sites. They cannot establish how many players were visible. Service, stencil, text, show, drain, shadow processing and worker wait timers cover every recorded interval. Worker wait is included in shadow processing. Zero can mean the hook did not run. Visible, LOD, alpha and grass timings remain blank outside the roughly one in eight sampled frames.
- Compare `resource_refs` and `unique_resources` to see how much duplicate geometry and material tracking was removed during successful layer selections. Compare `texture_refs` and `texture_queries` for repeated texture descriptors. These counts apply to eligible world layers only. They can stay at zero with a moving camera or an incompatible pipeline.
- Match rows by segment and disabled mask. Each resumed interval starts a new segment. For a route, compute percentiles from frame_ms and divide 1000 by the mean of the slowest 1% of intervals, rounding the count up. Check dropped frames and compare segments with similar camera paths and scene counts.

The world_install, contract_address and packet_install fields record world installation, the first failing compatibility check in hex, and packet bootstrap installation.

Each status_* field captures the component state when the row was queued. The 32 entries include the GTA mouse adapter and presentation support. Do not equate this count with FPS gain. The master on column is independent. A connected component can fall back to stock per object or frame.

- installed means installation succeeded. Some paths only report installation.
- used means the instrumented path ran at least once in the session. It does not imply use in every frame or a measured speedup.
- missing means installation has not succeeded. It can include unsupported clients or pending initialization.
- waiting means a prerequisite is installed but runtime confirmation is pending.
- blocked means an upstream component was unavailable.
- disabled, external and unavailable indicate a disabled setting, external implementation or runtime fallback.

Live FPS in the menu uses a rolling 100 ms window and includes overlay cost. It is separate from the CSV. Public builds omit the recorder and CSV code entirely.

## Evaluating an optimization

Follow the [rendering rules](#rendering-rules) and [design principles](../README.md#design-principles). Compare the same build with the candidate disabled and enabled. Keep the backend, mods, resolution, effects, frame cap and camera route fixed. Warm up streaming and shader caches, alternate runs and repeat each condition at least three times. Keep the SAP menu closed during capture.

- Record the scene, hardware, backend, run lengths, median and p95 frame time in ms per run, variation across runs and the change in the targeted work. Compute percentiles from individual frames only. Mark unavailable measurements explicitly.
- Check feature counters for actual use and fallback. An installed hook alone proves neither use nor savings. If the gain falls within run-to-run variation, leave the change experimental.
- Test dense streets and a light scene. Separately exercise chat, inventory scrolling, cursor motion and a moving camera together. Compare input-to-visible response and UI update cadence using external capture when needed. Game FPS and Present duration alone cannot establish either.
- Compare matched images at day and night, after Alt+Tab and after a resolution change. Check shadows, fog, transparency, HUD, brightness and depth effects. Include single-player and multiplayer, native D3D9 and DXVK, plus available wrapper setups. Record untested combinations.
- Report real rendered FPS separately from generated frames. Reject reproducible visual or input regressions even when average FPS rises.

## Interpreting the CSV

In the frame CSV, process_at_us, stencil_at_us and show_at_us mark the first entry into each hook relative to the interval start. after_show_us measures the time from the last ShowRaster return to the next service boundary. Missing marks are blank. native_text_us and native_show_us include downstream callbacks inside the text and show timers. Do not sum nested timings. thread_cpu_ms measures owner-thread kernel plus user time. Windows accounting is coarse, so interpret it only over long stalls or groups of frames. A gap between elapsed and CPU time alone cannot identify a driver, mod or blocking call.

- Each row covers roughly a second. Group by on, resolution and comparable scenes.
  Use sum(frames)/sum(seconds) across rows. Do not average percentiles.
- FPS is measured between existing ServiceFrame calls. It includes game work and waits.
  This is neither a GPU timer nor an independent count of displayed frames.
  Changes in focus, resolution or mode discard the transition interval. Foreground
  gaps of five seconds or more are retained, including possible loading pauses.
- process_read_ops and process_read_bytes are process-wide I/O deltas across all
  threads. They include cached and non-disk reads. A blank indicates unavailable
  counters. A burst alone cannot identify a file or prove a storage stall.
- Percentiles and over8/over33 use all valid frame intervals. nearby/lods are
  mean visible-list counts at the frame boundary. dropped counts lost frames
  when the writer was busy or unavailable at a window boundary.
- samples counts randomly instrumented frames (approximately one in eight).
  Fields from service_us through drain_calls are means per sampled frame.
  Empty fields mean no samples. Hook times are inclusive, can overlap and cover
  only the existing SAP paths. Zero may mean that a hook was unavailable.
  show_us includes the ShowRaster wrapper. drain_us measures queue synchronization.
- ranges counts recorder attempts. Compare (early_started + normal_started) / ranges
  when ranges is positive. Started means submission began, including partial failures.
  replay_candidates counts cache selections before dependency checks.
  state_us, select_us, prepare_us and validate_us cover state reads, cache selection,
  packet range preparation and early replay input validation respectively.
- text_calls includes text measurement and fallback calls. text_hits counts key matches.
  The final percentages indicate frames where the selector returned true at least once
  for an enabled path. Actual submission can still fall back to the stock renderer.

For a paired run, warm up, then repeat the same route with SAP on, off and on.
Keep resolution, FPS cap, camera path and other mods stable. Record scene times separately.

## RenderWare compatibility

Packet recording is off unless the ASI configuration explicitly sets
`[World]` / `PacketRenderer=1`. Restart between variants. Record the resolved
setting alongside the backend. A disabled recorder also disables packet-only
alpha grouping and both replay modes. Visible and LOD layer trials remain independent.

When world_install is verified_commands, SAP leaves conflicting RenderWare
entry points untouched. Normal packets still require the verified D3D9
device route, matching render commands and current source-buffer revisions.
Early replay and baked world layers require all asset observers. Grass can
rebuild its data per pass. Check status_packets, ranges, normal_started and
status_replay to see whether the fallback actually ran in this session.

- asset_reason separates code_changed, page_incompatible, raster_entry and
  observer_install_failed. chained_geometry_lock indicates a previous handler was retained. contract_address is the first failed site.
- asset_destination is the basename of a directly identifiable handler,
  unknown or unattributed_relay. It cannot prove who installed the change.
- asset_mask is a hexadecimal bit mask in world_assets.cpp hooks array order.
  Bit 10 is the raster entry check. asset_page is the original page protection
  at the first failing resource hook, in hex.

Expand Diagnostics to switch individual features. Menu frames pause tuning. With recording enabled, menu=1 marks a separate segment. The master on column stays unchanged during the automatic comparison. ab_step counts from zero through 20, with ab_native=1 for steps 7 through 13. Step 21 holds the result. ab_percent describes the latest accepted menu comparison. attachment_us includes native fallback calls. used_mask identifies fast paths that called UsedOnce on the game thread during that frame, with bit order matching disabled_mask. A zero does not rule out uninstrumented work or work on another thread.
 The counters from trials through
early_total are totals across all recorded frames, independent of timer
sampling. Trials and skip_* through accepted_runs refer to visible and LOD
range preparation. begin_total and later stages also include alpha. A run
needs at least 16 entities and 32 draws. The minimum visible list length
is 16 even for multi-mesh objects. A short run may also mean the range
table is full.
Device diagnostics count missing recorders, failed or pending resets, busy callback registries and lost device routes. A successful D3D9 Reset keeps the observers, invalidates old packets and retains only unlocked managed source data.

## Rendering rules

### Choose work by measured impact

Start with a representative gameplay trace. Rank candidates by recoverable milliseconds per frame, frequency in real scenes and confidence in the measurement. Prefer removing redundant CPU work, repeated traversal, resource preparation and draw submission. Include validation, invalidation and fallback costs in the result. For comparable gains choose fewer hooks and a smaller maintenance burden.

Before enabling a change by default, record the bottleneck, the smallest intervention, the evidence for correctness and repeatable end-to-end savings using the [profiling protocol](#evaluating-an-optimization). Investigate tail latency regressions. Drop speculative hooks and micro-optimizations whose benefits disappear in measurement noise. Never trade image quality, draw distance, simulation correctness or UI responsiveness for a higher counter.

Keep a DEV experiment only while it has a specific unresolved question
and a next test. Promote repeatable wins after compatibility checks.
For scene-dependent wins, measure the inactive cost and stop unnecessary
tracking when disabled. Remove losing paths, settings and counters once
the comparison is complete. Keep the results and revision for reference.

### Keep the existing renderer

- Ship an ASI. No replacement d3d9.dll, custom API translation bridge, second renderer, shader translator or private swap chain. Leave device creation and backend selection to the existing game and user setup. DXVK stays optional.
- Preserve the outer device and the order of wrappers, callbacks and presentation. Never force-load system D3D9 to bypass a proxy, submit behind an observer that needs those calls, or discard an existing handler. Do not assume that reaching a recognized backend proves the whole route safe.
- Gate shared optimizations on observed capabilities and resource lifetimes. No new server, launcher, DLL-name or client-version exceptions to make a rendering path work. Module names are useful diagnostic evidence only. Keep the menu and input independent of multiplayer clients.

### Limit replay to proven equivalent work

- Reuse only validated world draws. Preserve callback side effects, order, texture updates, shaders, transforms, blend, fog, lighting, depth, render targets and sRGB sampling and writes. Leave gamma, timecycle, vertex colours and post-processing under their existing owners.
- Early replay may skip work only when all required mutations are observable and skipped callbacks have no required side effects. Keep custom callbacks live. Ordinary packet replay still requires equivalent commands, resources and externally observable effects.
- Validate before submission. On uncertainty use the original path for the smallest safe object, range or pass. If tracking is incomplete across the device, disable only paths depending on that tracking. Never redraw a partially submitted range. Invalidate stale data on resource changes, device loss, Reset and route changes.
- Keep depth and colour available to downstream effects. A cached world layer is unsafe if it changes what a later consumer sees. Preserve device state across SAP draws and manage overlay resources across device loss and Reset.

#### Packet cache and presentation

Normal replay captures the native calls and preserves draw order. Only
adjacent draws with the same material can share a group. Projection and fog
stay live on the device. Any explicit changes are part of the compared
command stream. Early replay keeps the stricter initial state key and
requires the original callbacks. A patched shader setter may have side
effects even when the final shader binding is unchanged.

Never read back mapped uploads inside ShowRaster. Invalidate their prior
coverage even when skipping the copy. A second DISCARD on a dynamic buffer
or a DISCARD larger than 64 KiB retires its mirror until recreation.
A new lifetime at the same address starts clean. Recheck revisions at
submission. Keep the shared resource lock out of native callback traversal
and fallback draws.

### Keep UI and presentation responsive

Never cache or interpolate HUD, chat, name tags, browser surfaces, cursor or other live overlays. Preserve their current updates and draw order. Do not add queueing or asynchronous Present when ownership, threading or frame pacing is uncertain. Check UI latency independently of world FPS.

Any future frame generation must be optional, off by default and isolated from simulation, input and native UI. Skip it when world and UI cannot be separated reliably within the existing chain. Report generated frames separately. These constraints also apply to experiments.

### Review checklist

Record the changed paths, observed activation, reason for each fallback, measured gain, visual and latency checks, untested setups and remaining risks. Keep detailed profiling in private SAP_PROFILE builds. Public status should distinguish installation, actual use and fallback without requiring a profiler.

### Chaining resource observers

Only the geometry lock observer accepts a prior five-byte relative jump. The remaining native body must match. The target must belong to a separate loaded executable image. Reject private relays, direct loops and unrecognized patches. The existing x86 kthook relocator preserves the jump destination. SAP keeps a module reference for the lifetime of the installed continuation, which can postpone unloading. If a chain becomes unobservable, stop using dependent caches. Never assume that the ability to relocate a jump proves equivalent rendering.

Mesh reuse keys include the owning mirror's unique buffer lifetimes and revisions, effective stream offsets, strides, vertex declaration, draw ranges, index format and topology. Hashes only choose a slot. The worker must compare full keys. A recent entity sequence can request capture but cannot authorize replay.
