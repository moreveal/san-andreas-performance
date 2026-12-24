# World rendering and the master switch

## Scope

All runs used the same short offline multiplayer recording, hidden DXVK
at 2560x1440, Core i7-14700KF and RTX 5070. The first 180 of 1,200 frames
warmed up the replay. The remaining 1,020 successful game submissions
formed each sample. No generated frames. Repeated fixtures used verified
private assets. The game configuration and raw traces remain local.

## Master switch

One private ASI, game entry and set of dependency hashes were verified
across six individually qualified runs. Only the OFF INI requested the
disabled mode. All traces confirmed the intended mode and 1,020 shows.
Detailed timers and packet recording were disabled. This compares the
master switch with SAP installed. It does not isolate a new code change
or measure the game without an ASI.

| Order | FPS | Median ms | p95 ms | p99 ms | Mean nearby | Mean LOD |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| OFF 1 | 175.25 | 5.508 | 7.039 | 8.310 | 788.9 | 127.0 |
| ON 1 | 230.32 | 4.197 | 5.703 | 7.027 | 870.8 | 136.4 |
| ON 2 | 201.92 | 4.711 | 6.422 | 8.748 | 851.4 | 134.2 |
| OFF 2 | 171.19 | 5.738 | 6.696 | 7.520 | 786.1 | 126.7 |
| OFF 3 | 190.50 | 5.090 | 6.121 | 6.980 | 822.5 | 130.8 |
| ON 3 | 276.38 | 3.443 | 4.378 | 5.897 | 925.3 | 142.1 |

Median run FPS increased from 175.25 to 230.32 (+31.42%). The median
of per-run p99 values fell from 7.520 to 7.027 ms, although pair 2
regressed. All ON runs selected single-pass shadows on every measured
frame. The feature log also recorded collision, text and alpha-order
activity. Individual contributions cannot be inferred from this series.

As a sensitivity check, pair frames by ordinal and require the difference
in both nearby and LOD counts to be at most 5% of the larger of each pair
of counts. Dividing the retained frame count by total retained time gives
+38.27%, +14.59% and +56.05% on 458, 573 and 313 frames respectively.
This discards much of the clip. Object counts cannot establish scene identity.

None of the six functional checkpoint sequences matched the recording
exactly. Runtime module inventory or observed renderer ownership differed
from capture. The fixtures were recycled between runs. This is a local
screening estimate with substantial variation. No claim of live server
FPS, equivalent images, input latency or native D3D9 gains. No interface
stress, single-player, day/night, focus change or wrapper matrix in this test.

## Where the world time goes

The [earlier stage breakdown](frame-cost.md) put world and fading at
1.47 ms combined. The fading interval includes calls to the regular non-road
renderer. Labeling all of it translucent pixel work would be misleading.

A separate nested diagnostic counted calls at known US sites. Times below
are exclusive within this instrumented run. The indexed timer covers the
RenderWare state flush and driver submission. Intervals include timer and
wrapper costs. The diagnostic took 5.26 ms per frame and its timings cannot
be subtracted from the original 3.89 ms frame or used to predict gains.

| Site | Calls per frame | Instrumented us per frame |
| --- | ---: | ---: |
| Near entities outside building materials | 820.5 | 394.6 |
| Distant entities outside building materials | 132.7 | 75.1 |
| World building material setup | 2271.8 | 336.3 |
| World building indexed submission | 2271.8 | 457.7 |
| World remainder | | 49.5 |
| Fading list via regular non-road renderer | 1028.6 | 392.3 |
| Fading atomic route | 22.5 | 15.1 |
| Fading clump route | 0 | 0 |
| Fading building material setup | 1759.0 | 188.3 |
| Fading building indexed submission | 1759.0 | 499.9 |
| Fading remainder | | 71.1 |

The two indexed rows sum to 4,031 calls per frame. This counts observed
building sites, not every draw in the game. Material and indexed rows
describe different parts of the same submissions.

## What transfers from ModernCore

At revision 647bd006, ModernCore checks geometry revisions and lighting
before [reusing meshes](https://github.com/xKumorio/ModernCore/blob/647bd006f9220eb6d2f9aa3e632097eb386dc46c/src/retained/geometry_cache.cpp#L29-L36).
Its [capture path](https://github.com/xKumorio/ModernCore/blob/647bd006f9220eb6d2f9aa3e632097eb386dc46c/src/retained/leaf_capture.cpp#L400-L419)
filters render states. Its [GPU submission path](https://github.com/xKumorio/ModernCore/blob/647bd006f9220eb6d2f9aa3e632097eb386dc46c/src/gfx/retained_mega_draw.cpp#L309-L325)
uses shared buffers and retains ordering information for alpha cutouts.
SAP can check existing state and measure compatible neighbors. Reusing an
object across draws with different transforms or lighting would require
further work to represent those differences and respect external observers.
A pointer match alone cannot establish that a cached draw is valid.

## Can adjacent meshes be combined in place?

A second diagnostic tracked the arguments already supplied to the
building material callback and indexed draw. It observed 4,110,244
indexed calls over 1,020 frames. Within the observed entity boundaries,
1,074,387 neighbors used the same entry following a triangle list.
Only 6,311 also matched texture pointer and flags, about 6.2 per frame.
Zero also had contiguous triangle-list indices with the same base vertex.

This rules out a useful shortcut under those specific conditions on this
clip. It does not rule out repacking or broader batching in a different
renderer. Even a matching pair would still require checking all other
state and the expectations of observers. Keep original calls and order.

## Rejected texture-stage shortcut

In a temporary diagnostic the textured building path checked the six
pending stage-zero values immediately after native texture binding.
A match skipped six unchanged RenderWare setter calls. Each setter already
compares its cached value. No texture, shader, draw or ordering changes
were attempted. The experiment interleaved 20-frame A/B/B/A blocks in
one replay, switching between normal setters and the shortcut at the same
site. Only 12 complete groups (960 frames) entered the comparison.

* The shortcut matched 4,022 times per candidate frame on average.
* Mean world plus fading fell from 1.453 to 1.431 ms. Seven of twelve
  groups favored the shortcut on this metric.
* Mean full-frame time moved from 3.965 to 3.953 ms. Only six of twelve
  groups improved. Both paths paid for the experimental branch.

The saving was too small to justify an additional patch to a shared
material routine. Removed the experiment. No new public render hooks.

## Retained D3D9 checkpoint

Diagnostic builds only. Set `Retained=1` under `[World]` to select the
rigid renderer instead of the legacy packet experiment. The public ASI
does not include it. Visible and LOD ranges retain native callbacks.
Transparency and early replay are excluded. The existing verified DXVK
route is required. Compatible consecutive meshes share one vertex and
index range. Stream 1 supplies fixed-function matrix indices. Unsupported
instance setup falls back to individual transforms. Buffer identity,
revision and command checks still apply. The master switch remains live.

Screening used a 1,200-frame hidden DXVK clip at 2560x1440 with 180 warmup
frames. SAP was enabled throughout. The experimental runs forced the
visible and LOD trials with `ProbePackets=2` under `[Benchmark]`.

| Order | FPS | p95 ms | p99 ms | Hardware groups |
| --- | ---: | ---: | ---: | ---: |
| Standard 1 | 236.92 | 5.28 | 6.41 | 0 |
| Retained 1 | 215.83 | 5.88 | 7.37 | 14,084 |
| Retained 2 | 197.25 | 6.58 | 10.29 | 11,900 |
| Standard 2 | 232.26 | 5.23 | 6.10 | 0 |

Mean run FPS fell from 234.59 to 206.54 (about 12%). Narrow indices were
used in all 3,446 and 2,293 measured plays respectively. The total cost
of this route exceeded the benefit on this clip. The comparison includes
recording, validation and upload costs. It cannot isolate instancing alone.
A third pair was excluded because the benchmark binary changed and the
experimental route was unavailable. No default change.

The DXVK device test compared two native draws, palette rendering and
hardware instancing with lighting and fog off and on. Both images matched
exactly. Stream frequencies, layout, stream 1 and two resets were checked.
This synthetic test does not establish full gameplay visual equivalence,
live mod compatibility or native Windows D3D9 support.
