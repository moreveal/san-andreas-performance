# Project instructions

**Success means players feel smoother gameplay with the FPS counter hidden.** Read the [design principles](README.md#design-principles) and [rendering rules](dev/PROFILING.md#rendering-rules) before changing SAP.

## Priorities in order

1. **Stable frame times, especially on low-end PCs.** Prioritize crowded SA-MP markets with moving players, accessories, vehicles, name tags and 3D text. Include camera turns and streaming. Compare p95/p99 frame times, 1% lows and stalls over 16.7 and 33.3 ms before average FPS. Reject gains that consistently worsen stutter or responsiveness. Identify missing crowd or low-end coverage explicitly.
2. **Compatibility and minimal intervention.** Preserve graphics quality, draw distance, simulation timing, physics, input and the existing D3D9 chain. DXVK stays optional. Preserve other mods' callbacks and limit fallback to affected work. No graphics bridges, renderer replacements or per-client workarounds.
3. **Perceived smoothness.** If exploring frame generation, start with a small, opt-in prototype that updates the camera perspective between game frames. Leave simulation and input handling alone. Keep CEF, HUD and cursor updates live. Measure latency and native frame times separately from generated output. Disable generation if UI separation is uncertain or responsiveness suffers.
4. **Simple controls.** Ship one ASI with automatic selection and a compact menu showing performance, measured gain and a master switch. Keep individual tuning controls and diagnostics out of the public UI. Adapt workload-dependent paths and avoid paying for inactive capture or validation.
5. **Maintainability.** Prefer the smallest change with a repeatable end-to-end benefit. Give each DEV experiment a specific question and next test. Remove failed paths and their settings, counters and hooks. Keep technical reports local.

## Verification and reporting

For performance changes follow the [profiling protocol](dev/PROFILING.md). Document actual activation, fallback scope, before/after evidence and untested configurations. Keep profiling out of public builds.

The user tests performance in game with the DEV build. Keep diagnostics and
per-feature overrides out of the public ASI. Compare matched scenes using
DEV logs and record only verified aggregate results and limitations in the
README. Never commit game paths, logs, recordings or player identifiers.
