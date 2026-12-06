# Automatic UV unwrap: baseline (2026-11-21)

The first part of [step 3 of the voxel-first workflow](VOXEL_FIRST_WORKFLOW.md):
measure the automatic unwraps on sculpts before changing charting or
packing. Numbers from `tests/bench_uv_unwrap.cpp` on the native Windows
Release build; raw results in
[benchmarks/2026-11-21-uv-unwrap.csv](benchmarks/2026-11-21-uv-unwrap.csv).

## What was measured

Six meshes: four voxel sculpts the bench builds (a creature with limbs and a
tail, a thick ring, a hard-surface kitbash with a carved hole, a lumpy rock)
and two of the user's own sculpts (a dense 3DCoat sculpt, 329k faces, and a
limb exported from Substance Painter with hand-made UVs, 640k faces). Each is
voxelized and re-extracted at 48 and 64 voxels across -- 7k to 37k
triangles, standing in for the decimated mesh an export would unwrap (there
is no decimator yet) -- and unwrapped by Smart UV Project (`Alt+U`) and xatlas
(`Shift+U`). The limb's own UVs are measured too, at full resolution.

- **islands**: charts in the atlas.
- **fill**: share of a 1024² atlas some triangle covers.
- **stretch**: area-weighted mean and 95th percentile of each triangle's
  stretch, 1 being none.
- **spread**: area-weighted standard deviation of log2 texel density, in
  octaves; 0 is one texel size everywhere.
- **seams**: total cut length over the square root of the surface area.

## Results (64 voxels across)

| mesh | method | tris | islands | fill | stretch | p95 | spread | seams | ms |
|---|---|---|---|---|---|---|---|---|---|
| creature | Smart | 13k | 40 | 37% | 1.18 | 1.44 | 0.09 | 14 | 15 |
| creature | xatlas | 13k | 31 | 51% | 1.01 | 1.04 | 0.10 | 14 | 1664 |
| ring | Smart | 24k | 10 | 27% | 1.19 | 1.47 | 0.09 | 9 | 25 |
| ring | xatlas | 24k | 12 | 45% | 1.01 | 1.01 | 0.06 | 11 | 6525 |
| kitbash | Smart | 28k | 21 | 35% | 1.02 | 1.18 | 0.04 | 10 | 24 |
| kitbash | xatlas | 28k | 19 | 68% | 1.00 | 1.01 | 0.02 | 9 | 1054 |
| rock | Smart | 37k | 317 | 32% | 1.21 | 1.49 | 0.09 | 27 | 114 |
| rock | xatlas | 37k | 270 | 63% | 1.02 | 1.04 | 0.13 | 26 | 7045 |
| user sculpt | Smart | 22k | 416 | 24% | 1.23 | 1.53 | 0.10 | 43 | 93 |
| user sculpt | xatlas | 22k | 268 | 55% | 1.03 | 1.07 | 0.10 | 35 | 2270 |
| user limb | Smart | 14k | 130 | 19% | 1.22 | 1.52 | 0.10 | 26 | 34 |
| user limb | xatlas | 14k | 84 | 53% | 1.02 | 1.05 | 0.11 | 22 | 1238 |
| user limb | hand-made | 640k | 3 | 25% | 1.25 | 1.67 | 0.23 | 5 | -- |

48 voxels across reads the same way (see the CSV).

## What it says

- **Smart UV Project is the wrong default for sculpts.** It fills a quarter
  to a third of the atlas, stretches about 20% on average and 50% at the
  95th percentile, and on organic forms makes hundreds of islands (316 on the
  rock, 416 on the user's sculpt). That is the "mountain of small islands"
  reported. It is fast (under 0.1 s) and fine on boxy kitbash parts.
- **xatlas is far better on every measure but speed.** About twice the fill
  (45-68%), almost no stretch (p95 at most 1.07), and fewer islands. It took
  0.5-7 s at 7-37k triangles, and time grows faster than the triangle count,
  so it needs the decimated mesh, not the voxel surface.
- **xatlas still cuts organic sculpts into too many pieces**: 84-270 islands
  on the rock and the user's meshes, with seam length close to Smart's. Its
  charts stop growing at very low stretch; a little more stretch would buy
  far fewer, larger islands.
- **About half of every atlas is still empty**, even with xatlas.
- **The hand-made layout is not the bar for fill.** The user's limb has three
  tidy islands and short seams but fills only 25% of its square, with more
  stretch and a wider density spread than either automatic unwrap. Hand UVs
  win on legibility and seam length, which is what the per-part islands of
  the animation tier are for, not on use of the texture.

## Targets for the improvements

Measured with the same bench, at 64 voxels across:

- islands on organic sculpts cut by at least half against xatlas today,
  for mean stretch no worse than 1.05 and p95 no worse than 1.15;
- fill at least 70% (xatlas today: 45-68%);
- under 3 s for a 20k-triangle mesh;
- no overlaps, and no island smaller than a few texels at 2048².

The levers, in order: xatlas chart options (let charts grow further at a
small stretch cost, merge tiny charts), packing (rotation, tighter padding,
brute-force placement), and only then a charting pass of our own.

## xatlas option sweep (2026-11-22)

`dcc_uv_unwrap_bench --sweep`, the six meshes at 48 voxels across; raw
results in
[benchmarks/2026-11-22-uv-xatlas-sweep.csv](benchmarks/2026-11-22-uv-xatlas-sweep.csv).
The sweep also measures **overlap**: covered texels two charts share.

- **Chart cost does not control island count.** `max_cost` 4, 8, 16 and 32
  give identical charts on every mesh, and halving the normal-deviation
  weight adds islands as often as it removes them (the ring went from 12
  to 16, and its fill from 49% to 28%). The reason is in xatlas's
  `computeCost`: a face whose normal is more than about 73 degrees from the
  chart's fitted plane is refused outright, whatever the weights. xatlas
  was built for lightmaps, where near-flat charts matter; a lumpy organic
  surface is cut into hundreds of near-flat pieces by that limit alone.
- **Brute-force packing** adds 3-9 points of fill (rock 64% to 69%,
  kitbash 77% to 85%) but takes 20-90 times as long: 22-86 s.
- **Quarter-turn rotation** changes fill by -2 to +8 points with random
  placement. The vendored xatlas is patched so a turn is a rotation (it
  mirrored the chart before); every run shows 0% overlap, and
  `material.uv_unwrap` checks that turned charts wind like their faces.
  Off by default for now.

None of the targets above is reachable by xatlas options. The lever left is
the one the plan named last: a charting pass of our own that allows curved
charts -- merging xatlas's near-flat charts into larger patches that stay
disks and flatten with low stretch -- after which brute-force packing is
also affordable, its cost growing with the number of charts.

## Merged unwrap, first version (2026-11-22)

`dcc::unwrap_merged` (`src/uv_merge.cpp`): xatlas's near-flat charts merged
with their neighbours, longest shared border first, wherever the union is
still a disk (checked cheaply first) that flattens conformally without
folds within the stretch limits and the density-spread limit -- the second
limit matters: a conformal map keeps shapes, not sizes, so without it a
limb flattened with its body comes out smaller (0.71 octaves of spread on
the creature before it, 0.15 after). Trial merges start from the two
charts' flattenings aligned on their shared border, run in batches of
disjoint pairs in parallel, and are applied in order, so the result is what
one-at-a-time merging gives. Then xatlas's packer places the charts; its
quarter turns are rotations now. Not yet used by the viewport.

At 64 voxels across
([benchmarks/2026-11-22-uv-merged.csv](benchmarks/2026-11-22-uv-merged.csv)):

| mesh | islands, xatlas → merged | fill | stretch mean / p95 | time |
|---|---|---|---|---|
| creature | 31 → 14 | 51% → 56% | 1.015 / 1.04 | 1.8 → 3.9 s |
| ring | 12 → 6 | 45% → 33% | 1.006 / 1.02 | 7.1 → 7.8 s |
| kitbash | 19 → 11 | 68% → 74% | 1.002 / 1.01 | 1.1 → 2.3 s |
| rock | 270 → 179 | 63% → 62% | 1.021 / 1.05 | 7.6 → 29.6 s |
| user sculpt | 268 → 123 | 55% → 53% | 1.37 / 1.08 | 2.7 → 9.6 s |
| user limb | 84 → 32 | 53% → 45% | 1.025 / 1.07 | 1.4 → 3.0 s |

Islands are halved or better on five of six meshes, seams shorter, p95
stretch and density spread at xatlas's level. Open:

1. ~~**Degenerate triangles.**~~ Fixed 2026-11-22. xatlas leaves the
   corners of tiny or degenerate triangles it never parameterises -- and
   its packer those of zero-area triangles -- at the atlas origin, so each
   drew a sliver across the atlas (stretch in the millions, slight
   overlap). Plain xatlas (`Shift+U`) had it too. Such a corner now takes a
   placed corner of its own triangle; a merged chart's worst triangle is
   capped (`max_triangle_stretch`). The user's sculpt: mean stretch 1.37 to
   1.031, overlap 0.03% to 0.
2. ~~**Speed.**~~ Much improved 2026-11-22. Profiling showed the
   conformal solve was 95% of the time (not the setup): every trial
   re-solved the whole merged patch. A trial now places b onto a by the
   similarity over their shared vertices and relaxes only the vertices
   within four edges of the seam, the rest held (`relax_merge`); each
   merged chart is solved whole once at the end and keeps that solve where
   it still meets every limit. Merge work on the rock went from ~23 s to
   ~1.8 s, with more islands merged (168 against 179). What is left is
   xatlas's own charting: 1.9-8.7 s of the 1.9-12 s totals
   ([benchmarks/2026-11-22-uv-merged-relax.csv](benchmarks/2026-11-22-uv-merged-relax.csv)).
   Axis seeds are fast but still leave many islands on organic meshes.
   The 0.01% overlap that remained on the user's sculpt came from packing
   with quarter turns: one long, thin chart (512 faces across 86% of the
   atlas) overlapped three neighbours with rotation on and none with it
   off. The patched rotation is therefore off in the merged unwrap too
   (it gained no fill there); the bug in it is not yet found, and the
   option sweep and unit test, with xatlas's compact charts, did not show
   it. A packer of our own (item 3) replaces it.
3. **Fill** is unchanged (33-74%): random placement packs large irregular
   charts poorly, and brute force costs minutes. A packer of our own is
   the lever once charting is fast.
4. Seeding from Smart UV Project's axis charts instead of xatlas's
   (`MergedUnwrapOptions::Seeds::axis`) saves xatlas's time but merges
   worse: more islands on organic meshes, and more stretch.

### Merged unwrap after seam relaxation, rotation off (2026-11-22)

At 64 voxels across
([benchmarks/2026-11-22-uv-merged-relax.csv](benchmarks/2026-11-22-uv-merged-relax.csv)):

| mesh | islands, xatlas → merged | fill, xatlas → merged | stretch mean / p95 | overlap | time, xatlas → merged |
|---|---|---|---|---|---|
| creature | 31 → 12 | 51% → 52% | 1.025 / 1.09 | 0 | 1.9 → 2.6 s |
| ring | 12 → 6 | 45% → 36% | 1.006 / 1.02 | 0 | 7.4 → 8.0 s |
| kitbash | 19 → 11 | 68% → 71% | 1.002 / 1.01 | 0 | 1.2 → 1.7 s |
| rock | 270 → 168 | 63% → 55% | 1.025 / 1.07 | 0 | 7.9 → 10.8 s |
| user sculpt | 268 → 114 | 55% → 51% | 1.035 / 1.10 | 0 | 2.5 → 3.9 s |
| user limb | 84 → 30 | 53% → 45% | 1.028 / 1.08 | 0 | 1.3 → 2.2 s |

Islands are cut by 38-64%, seams shortened, stretch within the targets, no
overlap, and the merge itself costs about a second over xatlas. Fill is now
the gap -- below xatlas on four meshes -- and is item 3, a packer of our own.

### Packing the merged charts (2026-11-22)

Fill at 64 voxels across, the merged charts packed three ways:

| mesh | xatlas random | skyline (ours) | xatlas brute force at 512 | plain xatlas unwrap |
|---|---|---|---|---|
| creature | 51.5% | 56.3% | 51.3% | 51.1% |
| ring | 35.5% | 35.0% | 35.5% | 45.1% |
| kitbash | 71.1% | 64.8% | 70.2% | 67.7% |
| rock | 54.6% | 50.8% | 60.5% | 63.2% |
| user sculpt | 50.5% | 46.7% | 51.8% (0.01% overlap) | 54.7% |
| user limb | 44.7% | 44.1% | 43.4% | 52.6% |

- `pack_charts_skyline` (`src/uv_pack.cpp`): charts turned to their
  smallest bounding rectangle, four true quarter turns, dropped largest
  first onto a skyline by their column profiles, at the largest scale that
  fits. It wins only on the creature: merged charts are irregular, and the
  room under an overhang it cannot reuse is what is lost. Off by default
  (`MergedUnwrapOptions::skyline`).
- xatlas's brute force on a 512 grid helps the rock (+6 points) and little
  else, and its thinner gutter left a 0.01% overlap at full resolution.
- **The packer is not what limits fill; the charts' shapes are.** Merging
  makes fewer, longer, less regular charts, and those pack worse whatever
  places them. The merged unwrap trades 0-10 points of fill (against plain
  xatlas) for 38-64% fewer islands and shorter seams.

The 70% fill target is not met. The ways forward, none started:
a hole-filling bitmap packer (the skyline packer is its base), or a
compactness term in merging that refuses merges making charts long and
irregular, trading some of the island reduction for fill.


## On decimated meshes (2026-11-22)

`dcc_uv_unwrap_bench --decimate 10000 --decimate 20000`: each sculpt
re-voxelized at 256 across (211-603k triangles) and brought down by
[`decimate_mesh`](MESH_DECIMATE_BASELINE.md), as the export will, rather than
the evenly tessellated stand-ins above. Raw results in
[benchmarks/2026-11-22-uv-unwrap-decimated.csv](benchmarks/2026-11-22-uv-unwrap-decimated.csv).

Islands, fill and time at 20k triangles (10k reads the same way except
where noted):

| mesh | Smart | xatlas | merged (xatlas seeds) | merged (axis seeds) |
|---|---|---|---|---|
| creature | 50, 33%, 0.03 s | 121, 56%, 3.0 s | 76, 48%, 4.4 s | **13**, 58%, 1.7 s |
| ring | 10, 27%, 0.02 s | 14, 51%, 4.6 s | 7, 40%, 5.2 s | **6**, 36%, 4.2 s |
| kitbash | 21, 36%, 0.03 s | 20, 71%, 2.1 s | **10**, 68%, 2.5 s | 12, 70%, 1.5 s |
| rock | 740, 33%, 0.1 s | 450, 62%, 2.9 s | **283**, 58%, 3.6 s | 355, 59%, 4.3 s |

Stretch stays within the targets everywhere but Smart (merged p95 at most
1.11), and nothing overlaps.

- **The merged unwrap used to fail on the decimated rock**, returning
  nothing. Merging there leaves a few dozen one-triangle sliver charts, each
  under a texel, and a floating crumb of the rock decimated to a
  tetrahedron; xatlas's packer drops such charts as degenerate, and the
  pack rejected the whole result. `pack_chart_unwrap` now shrinks each
  dropped chart to a point on the chart it touches (a crumb touching
  nothing goes to a point on the first chart) and keeps the unwrap; the
  skyline packer never dropped them.
- **Decimated triangles fragment xatlas's own charting.** Uneven sizes and
  long thin triangles in flat areas push xatlas from 48 to 121 islands on
  the creature between 10k and 20k, and the xatlas-seeded merge inherits it
  (18 to 76). Smart UV Project is worse still on the rock (740 islands,
  against 317 on the stand-in).
- **Axis seeds now win on smooth forms**: 12-13 islands on the creature at
  either budget and 6 on the ring, in about half the time of xatlas seeds.
  On the rock, whose bumps want many charts anyway, xatlas seeds stay
  better (238-283 against 289-355 islands). On the kitbash the two are
  level.
- **Time misses the 3 s target at 20k** on the ring and rock with either
  seed (3.6-5.2 s); at 10k every merged unwrap with axis seeds is under
  2.3 s. The export's budget choice matters here as much as the unwrapper.
- Fill is where it was: 36-73%, the trade-off accepted for fewer seams.

Open question for the export: which seeds by default. Axis seeds are faster
and better on 3 of 4 meshes here; running both and keeping the one with
fewer islands doubles the time.
