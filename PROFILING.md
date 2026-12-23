# SAP diagnostic build

Use the usual Win32 configuration with -DSAP_PROFILE=ON. The option defaults to OFF.
This build stays loaded until process exit so a background CSV writer cannot run in an unloaded ASI.
Install only one copy. Keep the existing INI and D3D9 backend.

The first focused frames start SAP-YYYYMMDD-HHMMSS-PID.csv next to the ASI, with
the Windows temporary directory as a fallback. No network upload, player names,
chat contents or server addresses are collected. Allow two seconds before exiting.
A partial final window can be lost. Ctrl+F12 opens the status menu and pauses capture until closed. Use the switch inside the menu to change mode. The world_install, contract_address and packet_install fields record world installation, the first failing compatibility check in hex, and packet bootstrap installation.

Each status_* field captures the component state when the row was queued. The 32 entries include the GTA mouse adapter and presentation support. Do not equate this count with FPS gain. The master on column is independent. A connected component can fall back to stock per object or frame.

- installed means installation succeeded. Some paths only report installation.
- used means the instrumented path ran at least once in the session. It does not imply use in every frame or a measured speedup.
- missing means installation has not succeeded. It can include unsupported clients or pending initialization.
- waiting means a prerequisite is installed but runtime confirmation is pending.
- blocked means an upstream component was unavailable.
- disabled, external and unavailable indicate a disabled setting, external implementation or runtime fallback.

Live FPS in the menu uses 125 ms windows and includes overlay cost. It is separate from the CSV. Public builds omit the recorder and CSV code entirely.

## Evaluating an optimization

Follow the [architecture rules](ARCHITECTURE.md). Compare the same build with the candidate disabled and enabled. Keep the backend, mods, resolution, effects, frame cap and camera route fixed. Warm up streaming and shader caches, alternate runs and repeat each condition at least three times. Keep the SAP menu closed during capture.

- Record the scene, hardware, backend, run lengths, median and p95 frame time in ms per run, variation across runs and the change in the targeted work. Compute percentiles from individual frames only. Mark unavailable measurements explicitly.
- Check feature counters for actual use and fallback. An installed hook alone proves neither use nor savings. If the gain falls within run-to-run variation, leave the change experimental.
- Test dense streets and a light scene. Separately exercise chat, inventory scrolling, cursor motion and a moving camera together. Compare input-to-visible response and UI update cadence using external capture when needed. Game FPS and Present duration alone cannot establish either.
- Compare matched images at day and night, after Alt+Tab and after a resolution change. Check shadows, fog, transparency, HUD, brightness and depth effects. Include single-player and multiplayer, native D3D9 and DXVK, plus available wrapper setups. Record untested combinations.
- Report real rendered FPS separately from generated frames. Reject reproducible visual or input regressions even when average FPS rises.

## Interpreting the CSV

- Each row covers roughly a second. Group by on, resolution and comparable scenes.
  Use sum(frames)/sum(seconds) across rows. Do not average percentiles.
- FPS is measured between existing ServiceFrame calls. It includes game work and waits.
  This is neither a GPU timer nor an independent count of displayed frames.
  Changes in focus, resolution or mode discard the transition interval. Gaps of
  five seconds or more are excluded. Menus and loading can still be counted.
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

Menu frames pause tuning and CSV capture. They display the last selected
renderer for the current density tier. The counters from trials through
early_total are totals across all recorded frames, independent of timer
sampling. Trials and skip_* through accepted_runs refer to visible and LOD
range preparation. begin_total and later stages also include alpha. A run
needs at least 16 entities and 32 draws. The minimum visible list length
is 16 even for multi-mesh objects. A short run may also mean the range
table is full.
Device diagnostics count missing recorders, failed or pending resets, busy callback registries and lost device routes. A successful D3D9 Reset keeps the observers, invalidates old packets and retains only unlocked managed source data.
