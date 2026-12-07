# Direct RGBA contour rendering

## From glyph to pixel

The outline cache retains glyph paths and cumulative strokes. The bitmap
cache rasterizes transformed paths with the existing subpixel phase. The
composite cache combines glyph coverage at relative positions and stores
filtered masks plus unblurred depth maps. Paint changes normally hit this
cache. An unused numbered bitmap has no meaningful position, so contour
composites zero its offset before lookup. This keeps integer translations
from creating a different key for each screen position.

For numbered rings, the covered mask starts at the fill. Each ring removes
the previous coverage and updates the cumulative maximum before blur.
Adjacent rings can share the outer distance of one ring as the inner
distance of the next if their grouped domains agree. BS4 computes independent
inner and outer box silhouettes and borrows the same boundary machinery.
Distortion still bypasses the composite cache.

The distance transform reads a packed copy of the requested rectangle and
a one-pixel halo. Horizontal and vertical scans interpolate the 50% coverage
crossings. Identical adjacent rows share the horizontal calculation. A
perpendicular lower envelope of parabolas completes each squared Euclidean
transform. Equal-height consecutive sites intersect at half-integers.
Once the first site wins before that midpoint, the algorithm appends the
run together and retains the ability to pop its tail one site at a time.
It uses individual sites beyond the range of exact float midpoints.
The strict tie comparison and the original local coordinates are preserved.

The minimum of the two transforms is square-rooted once per boundary pixel.
Its sign encodes coverage. The original depth ratio and quarter-pixel
thickness conversion still run for each ring, including the outside and
degenerate cases. No additional raster scaling or time quantization occurs.

## Reuse and limits

A renderer-local LRU retains at most 32 signed distance fields. It uses up
to one eighth of the composite budget (8 MiB by default), charged against
that budget at the normal cache cut. A 128-entry history admits a mask
on its second recent occurrence so continuously changing masks generally
avoid a cache allocation. A hash match always requires equal dimensions
and a byte comparison of the local mask and halo before use. Cached entries
own their data. Reconfiguration, changed cache limits and renderer teardown
clear them. Allocation failure leaves the computed distance usable.

This permits reuse through blur changes, BS4 redraws, and changes to other
rings when the relevant mask and domain remain identical. A larger outer
ring can change the common domain even for unchanged inner shapes. Moving
the origin of a fractional crossing can change its float rounding. Reusing
a cropped or shifted field in that case risks changing bytes. Subpixel motion,
scaling, rotation, perspective and distortion can change coverage itself.

Attached contour RGB and alpha use a 1,024-slot tile-local table keyed by
the exact 16-bit depth. A contour wipe adds all 16 thickness bits.
Positioned RGB without a wipe adds rectangle membership. A collision
resamples the original paint. The table holds straight color and opacity
after fades. Mask coverage and premultiplication still apply per pixel.
Screen-dependent slides, mixed angle/contour channels, image paint,
polka dots and blend sidecars keep the general sampler.

## Reproducing the comparison

Run [Contour RGBA comparison](../.github/workflows/contour.yml) on
`mangetsu`. The job compares the selected checkout with
`d1116c44d897d85ee40842b1f8b9289a29d97d87` on one Ubuntu 24.04 runner.
It builds both static libraries with Meson release settings and native
assembly available, and links the same C driver against each. There is no
application-level threading or GPU path. The bundled Pixel Operator Mono
font and the Noto Sans Myanmar fixture use the attachment provider only.

The `contour-results` artifact contains `report.md`, raw per-frame
`measure.jsonl`, `profile.jsonl`, environment and font hashes, and
`checks.txt`. Percentiles use inclusive interpolation over pooled samples.
Three fresh-process pairs run baseline then candidate. Each trial times
64 frames after two warmups, or 24 after two warmups for stress. Cold runs
time all 66 first renders with a new renderer each time. The clock includes
setting frame and storage sizes, direct RGBA output and image release.
Font loading, renderer initialization, script generation and track parsing
are excluded. Editing replaces the track on the existing renderer before
timing. Resize alternates the two resolutions. Playback samples 50 ms up
to but excluding 950 ms. Repeat uses 471 ms and seek cycles through eight
nonmonotonic times. See [workload definitions](../.github/scripts/contour-bench.py).

Peak memory uses Linux VmHWM for the whole benchmark process. It includes
initialization and warmup. The independent instrumented copies use scope
timers and GNU linker allocation wrappers. Timings include probe overhead.
The two pixel samplers count all calls but time only one in 256. The
remaining sampling cost stays in the RGBA stage. The cache peak is the
largest individual general cache observed. Boundary frees include clearing
on shutdown. Allocation bytes measure requests, not outstanding memory.

Correctness runs separately. Four SHA-256 digests cover the ordered tile
geometry, type and every visible RGBA byte over eight timestamps per case,
using warm and fresh instances of each revision. Stride padding is excluded.
A second test compares the binary depth and thickness arrays for 512
deterministic mask pairs, each drawn four times including a mutation.
The [gradient audit](../.github/workflows/gradient-audit.yml) additionally
runs the Meson suite with pinned ART samples, sanitizers and leak checks.

## Experiment notes

A [second experiment](https://github.com/amanosatosi/libassmod/actions/runs/47920958825)
sampled each line to select a scalar fallback and tried to skip entire
dominated runs. It passed the field and RGBA comparisons. On that runner,
12 instrumented 4K stress frames spent 585 ms in the distance-line routine
versus 554 ms in the pinned baseline. The Myanmar case went from 55 to
66 ms. The extra decisions were removed. Compare revisions within one
run because hosted runner CPU models and load vary.
