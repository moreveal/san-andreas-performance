# Architecture and acceptance rules

These are constraints for future changes and review criteria for existing paths. They do not certify compatibility with any particular mod.

## Choose work by measured impact

Start with a representative gameplay trace. Rank candidates by recoverable milliseconds per frame, frequency in real scenes and confidence in the measurement. Prefer removing redundant CPU work, repeated traversal, resource preparation and draw submission. Include validation, invalidation and fallback costs in the result. For comparable gains choose fewer hooks and a smaller maintenance burden.

Before enabling a change by default, record the bottleneck, the smallest intervention, the evidence for correctness and repeatable end-to-end savings using the [profiling protocol](PROFILING.md#evaluating-an-optimization). Investigate tail latency regressions. Drop speculative hooks and micro-optimizations whose benefits disappear in measurement noise. Never trade image quality, draw distance, simulation correctness or UI responsiveness for a higher counter.

Keep a DEV experiment only while it has a specific unresolved question
and a next test. Promote repeatable wins after compatibility checks.
For scene-dependent wins, measure the inactive cost and stop unnecessary
tracking when disabled. Remove losing paths, settings and counters once
the comparison is complete. Keep the results and revision for reference.

## Keep the existing renderer

- Ship an ASI. No replacement d3d9.dll, custom API translation bridge, second renderer, shader translator or private swap chain. Leave device creation and backend selection to the existing game and user setup. DXVK stays optional.
- Preserve the outer device and the order of wrappers, callbacks and presentation. Never force-load system D3D9 to bypass a proxy, submit behind an observer that needs those calls, or discard an existing handler. Do not assume that reaching a recognized backend proves the whole route safe.
- Gate shared optimizations on observed capabilities and resource lifetimes. No new server, launcher, DLL-name or client-version exceptions to make a rendering path work. Module names are useful diagnostic evidence only. Keep the menu and input independent of multiplayer clients.

## Limit replay to proven equivalent work

- Reuse only validated world draws. Preserve callback side effects, order, texture updates, shaders, transforms, blend, fog, lighting, depth, render targets and sRGB sampling and writes. Leave gamma, timecycle, vertex colours and post-processing under their existing owners.
- Early replay may skip work only when all required mutations are observable and skipped callbacks have no required side effects. Keep custom callbacks live. Ordinary packet replay still requires equivalent commands, resources and externally observable effects.
- Validate before submission. On uncertainty use the original path for the smallest safe object, range or pass. If tracking is incomplete across the device, disable only paths depending on that tracking. Never redraw a partially submitted range. Invalidate stale data on resource changes, device loss, Reset and route changes.
- Keep depth and colour available to downstream effects. A cached world layer is unsafe if it changes what a later consumer sees. Preserve device state across SAP draws and manage overlay resources across device loss and Reset.

### Packet cache and presentation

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

## Keep UI and presentation responsive

Never cache or interpolate HUD, chat, name tags, browser surfaces, cursor or other live overlays. Preserve their current updates and draw order. Do not add queueing or asynchronous Present when ownership, threading or frame pacing is uncertain. Check UI latency independently of world FPS.

Any future frame generation must be optional, off by default and isolated from simulation, input and native UI. Skip it when world and UI cannot be separated reliably within the existing chain. Report generated frames separately. These constraints also apply to experiments.

## Review checklist

Record the changed paths, observed activation, reason for each fallback, measured gain, visual and latency checks, untested setups and remaining risks. Keep detailed profiling in private SAP_PROFILE builds. Public status should distinguish installation, actual use and fallback without requiring a profiler.


## Chaining resource observers

Only the geometry lock observer accepts a prior five-byte relative jump. The remaining native body must match. The target must belong to a separate loaded executable image. Reject private relays, direct loops and unrecognized patches. The existing x86 kthook relocator preserves the jump destination. SAP keeps a module reference for the lifetime of the installed continuation, which can postpone unloading. If a chain becomes unobservable, stop using dependent caches. Never assume that the ability to relocate a jump proves equivalent rendering.

Mesh reuse keys include the owning mirror's unique buffer lifetimes and revisions, effective stream offsets, strides, vertex declaration, draw ranges, index format and topology. Hashes only choose a slot. The worker must compare full keys. A recent entity sequence can request capture but cannot authorize replay.
