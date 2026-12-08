# libassmod

⚠️ **Important notice**

This project is partially **vibecoded** and experimental.
Behavior may be incomplete, incorrect, or change without notice.

If you require exact VSFilterMod rendering accuracy, do **not** rely on
libassmod.

---

libassmod is a modified fork of **libass** that adds support for a selected
subset of VSFilterMod-style ASS extensions commonly used in advanced subtitle
typesetting.

It is intended as an **optional renderer**, not a replacement for libass.

---

## Why libassmod?

libass intentionally avoids supporting many non-standard ASS tags introduced by
VSFilterMod. While this keeps libass portable and maintainable, it also prevents
previewing or rendering modern anime typesetting that relies on those extensions.

libassmod exists to partially bridge that gap.

The goal is **practical usability**, not perfect compatibility.

---

## Scope and philosophy

- Renderer-side extensions only
- Support commonly used VSFilterMod-style tags
- Compatibility with standard ASS scripts is prioritized
- Graceful degradation for unsupported behavior
- **No attempt to fully replicate VSFilterMod**
- Accuracy may differ intentionally

This project favors **working previews** over exact matching.

---

## Supported VSFilterMod-style tags

Mangetsu also supports [numeric expressions and event-relative transform timing](docs/expression-variables.md).

### Typography & text attributes

- `\fsc<scale>`  
  Unified font scaling (equivalent to `\fscx` + `\fscy`)

- `\fsvp<spacing>`  
  Vertical spacing (leading)

- `\frs<angle>`  
  Baseline skew (shear)

  **Note:**  
  libassmod applies `\frs` behavior assuming **`\an5` anchoring**.
  This intentionally differs from VSFilterMod due to known inconsistencies and
  visual issues observed in VSFilterMod implementations.

- `\z<depth>`  
  Z-axis coordinate / pseudo depth

All of the above are animatable via `\t`.

Mangetsu native vertical layout uses `\vert1`, with `\vtype`, `\vdir`, `\vsp`,
and `\vcolsp` controlling per-unit layout, columns, and spacing. These layout controls
are not animated. See [native vertical text](docs/native-vertical.md).

Mangetsu style defaults can be set once with initial `Comment` events whose
Effect is `mangetsu-style`. For example, put `{\furis70}` in a comment targeting
your furigana style to inherit it on every dialogue using that style. This
coexists with Actor Colorcoding; see [style extensions](docs/style-extensions.md)
for supported tags, precedence and reset behavior.

---

### Projection & blur

- `\ortho0`  
  Perspective projection (default)

- `\ortho1`  
  Orthogonal projection (no perspective divide)

- `\xblur<radius>`  
  Directional gaussian blur on the X axis only

- `\yblur<radius>`  
  Directional gaussian blur on the Y axis only

For `\ortho` semantics and examples, see:

`docs/ortho-tag.md`

---

### Transform & movement

- `\scroll(direction,time,signed_lines,...)`, `\scrollt<N>`, `\scrollsl<N>`, `\scroll0`
  Native animated scrolling through measured wrapped rows: `ue` moves upward,
  `shita`/`sita` downward, and signed cues allow reversals. Supports arbitrary
  cue lists, per-cue durations, logical viewports, and fixed content in one event.
  See [native multiline scrolling](docs/native-scroll.md).

- `\pos(x,y)` inside `\t(...)`
  Deterministic animated positioning. Overlapping transformed positions are
  simultaneous competing motion intents rather than last-transform-wins.

- `\scale<percent>`
  Uniform top-level object scale above `\fsc`/`\fscx`/`\fscy`; it also scales
  borders, shadows, local spacing, multi-borders, and box geometry.

  See `docs/motion-scale.md` for overlap, easing, coordinate, and compatibility
  semantics.

- Unicode decimal digits
  Unicode `Nd` digits are accepted consistently in decimal override arguments,
  event fields and timestamps, styles, and numeric Script Info properties.
  See [Unicode decimal digits in ASS numbers](docs/unicode-decimal-digits.md)
  for scope and examples.

- Relative numeric values
  Eligible amounts accept `+N` / `-N`; signed coordinates and angles require
  `~+N` / `~-N`. Explicit `~` works for both classes, in ordinary overrides and
  existing transforms. Percentages use additive percentage points, and `\fsc`
  is an independent soft glyph multiplier. See [syntax, supported parameters,
  and compatibility](docs/relative-numbers.md).

- `\distort(u1,v1,u2,v2,u3,v3)` or `\distort(u1,v1,u2,v2,u3,v3,u0,v0)`
  Bilinear distortion; optional P0 (top-left) comes last for compatibility.
  Six values retain legacy line-local behavior; eight values allow a shared multiline domain.
  See [syntax and animation](docs/distort-tag.md).

- `\ta1`–`\ta9`, `\ct(path)`, `\ctan1`–`\ctan9`, `\ctx`, `\cty`
  Text-on-path layout applied to complete HarfBuzz shaping clusters, with
  independent visual-line and nine-way curve anchoring, arc-length spacing,
  and animated along-path/normal offsets. See
  [curved text and complex-script shaping](docs/curved-text.md).

- `\rnd<value>`  
- `\rndx<value>`  
- `\rndy<value>`  
- `\rndz<value>`  
- `\rnds<hex-seed>`

  VSFilterMod-compatible random path deformation. `\rnd` sets X/Y/Z together;
  `\rndx`, `\rndy`, and `\rndz` set individual axes. Amplitudes are signed,
  quantized integer path units; nonpositive axes do not deform the path.
  Randomization precedes scaling, shear, rotation and projection. `\rndz`
  perturbs actual depth, including with zero X/Y rotation. Borders and shadows
  derive from the same randomized boundary without changing text layout.

  `\rnds` sets a hexadecimal seed (default `0`), for example `\rnds1`,
  `\rndsABC`, or `\rnds0x12345678`. All five tags support `\t` animation.
  An empty tag resets its component; `\r` resets amplitudes and seed to zero.
  Large amplitudes intentionally reproduce VSFilterMod's historical
  Microsoft-CRT 15-bit RNG skew above roughly 20.5, including the asymmetric
  deformation of `\rnd30` and `\rnd100`. See [rnd compatibility](docs/rnd-tags.md).

- `\jitter(left,right,up,down,period[,seed])`  
  Position jitter / shaking effect

- `\mover(x1,y1,x2,y2,angle1,angle2,radius1,radius2[,t1,t2])`  
  Polar / arc-based movement

- `\moves3(...)`  
- `\moves4(...)`  
  Spline-based movement

---

### Vector & clip control

Mangetsu supports independent [modern drawing groups](docs/modern-drawing.md)
and [extended underlines and strikethroughs](docs/extended-decorations.md).

- `\movevc(x1,y1[,x2,y2[,t1,t2]])`  
  Movable vector clip independent of main motion

- `\clippos(x,y)` / `\clips<percent>`  
  Translate and uniformly resize the active `\clip` / `\iclip` without rewriting
  its coordinates. Works with rectangular, vector, inverse, and scaled-vector
  clips; both properties animate through `\t`, and scaling is centered on the
  clip geometry. See [clip position and size transforms](docs/clip-transforms.md).

---
### Color & transparency

- `\$vc(c1,c2,c3,c4)`  
  Per-vertex color gradients

- `\$va(a1,a2,a3,a4)`  
  Per-vertex alpha gradients

Both are animatable via `\t`.

Gradient rendering is implemented via a custom RGBA pipeline.
For implementation details and API notes, see:

https://github.com/amanosatosi/libassmod/blob/master/docs/rgba-rendering.md

Mangetsu also supports attached true gradients (`\1grd`..`\5grd`) and the
fixed-frame color gradients (`\pgrd` / `\1pgrd`..`\5pgrd`, and
`\1bpgrd`..`\10bpgrd` for native borders). Each target samples its independent
script-coordinate rectangle and uses its ordinary color outside it.
`\3pgrd` and `\1bpgrd` share first-border paint, like their attached aliases. See `docs/position-gradient.md`.

---

### Image fill (RGBA pipeline)

- `\img(path[,xoffset,yoffset])` (alias of `\1img`)
- `\1img(path[,xoffset,yoffset])`
- `\2img(path[,xoffset,yoffset])`
- `\3img(path[,xoffset,yoffset])`
- `\4img(path[,xoffset,yoffset])`

Image fill is host-supplied: libassmod does not decode files by itself.
Applications register decoded RGBA images by path through the API, then `\img`
tags sample those images during rendering.

See integration details:

`docs/img-tags-host-api.md`

---

## Unsupported / not yet implemented

The following VSFilterMod-related features are **not supported**:

- Lua extensions  
  - `\lua(...)`
  - Inline Lua calls

- Blend modes  
  - `\blend` and related variants

---

## Usage

libassmod is designed as a **drop-in alternative to libass**.

It can be built as a **separate shared library** (DLL / SO), allowing applications
to switch renderers without rebuilding.

---

## Aegisub integration

libassmod is bundled and tested with:

**Aegisub Toshi-ban v1.1**  
https://github.com/amanosatosi/Aegisub_Toshi-ban

This fork allows switching between upstream libass and libassmod for previewing
VSFilterMod-style effects.

---

## Compatibility notes

- Standard ASS scripts supported by libass should continue to work
- VSFilterMod-only scripts may render differently
- Visual output is **not guaranteed** to match VSFilterMod

---

## Status

⚠️ **Work in progress**

- APIs may change
- Features may be incomplete or incorrect
- Not recommended for production pipelines
