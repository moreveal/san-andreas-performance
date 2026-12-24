# Project instructions

Read the [design principles](README.md#design-principles) and [rendering rules](dev/PROFILING.md#rendering-rules) before changing SAP. Preserve the existing D3D9 chain. Do not add graphics bridges, renderer replacements or per-client compatibility workarounds. Prioritize the largest measured frame-time savings with the smallest safe intervention.

For performance changes follow the [profiling protocol](dev/PROFILING.md). Document actual activation, fallback scope, before/after evidence and untested configurations. Keep profiling out of public builds.

Use only short replay clips (up to 6,000 frames) for iterations. Follow
[the benchmark guide](dev/benchmark/README.md) with local environment
variables. Never commit game paths, clips, raw reports, module inventories,
server or player identifiers. Keep the public ASI free of profiling and
benchmark code. Update the [performance section](README.md#performance)
with aggregate timings and limitations. Keep run reports local.

Do not clone a game installation or duplicate its asset trees per benchmark
run. Reuse an existing fixture or share explicitly vetted read-only assets.
Keep writable files private to each run. See the benchmark guide for staging
and cleanup.
