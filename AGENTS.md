# Project instructions

Read [ARCHITECTURE.md](ARCHITECTURE.md) before changing SAP. Preserve the existing D3D9 chain. Do not add graphics bridges, renderer replacements or per-client compatibility workarounds. Prioritize the largest measured frame-time savings with the smallest safe intervention.

For performance changes follow [PROFILING.md](PROFILING.md). Document actual activation, fallback scope, before/after evidence and untested configurations. Keep profiling out of public builds.

Use only short replay clips (up to 6,000 frames) for iterations. Follow
[the benchmark guide](dev/benchmark/README.md) with local environment
variables. Never commit game paths, clips, raw reports, module inventories,
server or player identifiers. Keep the public ASI free of profiling and
benchmark code. Publish aggregate timings with activation and limitations.

Do not clone a game installation or duplicate its asset trees per benchmark
run. Reuse an existing fixture or share explicitly vetted read-only assets.
Keep writable files private to each run. See the benchmark guide for staging
and cleanup.
