# Gradient targets and rendering limits

All gradients render through premultiplied RGBA. Use automatic rendering or
`ass_render_frame_rgba`; legacy `ASS_Image` output preserves masks and a solid
fallback, and cannot carry varying RGB. Alpha is ASS inverse alpha (`00`
opaque, `FF` transparent). Color and alpha sources remain independent.

| Target | Vector color / alpha | Attached Mangetsu color / alpha | Positioned field |
| --- | --- | --- | --- |
| Primary fill | `\vc`, `\1vc` / `\va`, `\1va` | `\grd`, `\1grd` / `\1gra` | `\pgrd`, `\1pgrd` color only |
| Secondary karaoke fill | `\2vc` / `\2va` | `\2grd` / `\2gra` | `\2pgrd` color |
| First ordinary outline | `\3vc`, `\1bvc` / `\3va`, `\1bva` | `\3grd`, `\1bgrd` / `\3gra`, `\1bga` | `\3pgrd`, `\1bpgrd` color |
| Native glyph-outline layers 1–10 | `\Nbvc` / `\Nbva` | `\Nbgrd` / `\Nbga` | `\Nbpgrd` color, N=1..10 |
| Ordinary shadow or BS4 fill | `\4vc` / `\4va` | `\4grd` / `\4gra` | `\4pgrd` color |
| BS4 outward rings 1–10 | `\Nbbvc` / `\Nbbva` | `\Nbbgrd` / `\Nbbga` | None |
| Underline and strikeout | No dedicated fifth vector family | `\5grd` / `\5gra` | `\5pgrd` color |
| Global positioned alpha | None | None | `\pgrdalpha` (whole-event mask) |
| Waiting first karaoke outline | `\3svc` (color) | `\3sgrd` (color); first-outline alpha | None |

Box layer-1 aliases are `\bbvc`, `\bbva`, `\bbgrd`, `\bbga`. Box fill
and ring paint are captured with the first visible content's geometry. A ring
without explicit gradient paint falls back to solid box RGB/alpha, not to the
fill's gradient. See [box tags](box-tags.md).

Vector corner order is top left, top right, bottom left, bottom right. Attached
Mangetsu syntax is `(direction,first_color[,position%,color...],last_color)`;
alpha uses the same stop grammar with inverse-alpha values. Named colors are
the shared `$white`/`$shiro`/`$siro`, `$black`/`$kuro` shortcuts. Stops may
repeat positions. Colors interpolate component-wise without gamma correction.
Angles and stop sets interpolate inside `\t` using the existing stop-union
rules. A solid color tag replaces only color; a solid alpha tag replaces only
alpha. Empty gradient parentheses and inline `0` reset that source. `\r` and
`\rStyleName` restore style paint. Invalid arguments preserve valid state.

Four-corner coordinates retain the existing logical-bitmap convention.
Attached gradients follow their target's final rendered bounds; their angles
use screen axes, not a locally warped texture. Native border rings use their
own occupied mask bounds, including blur. Shadows use their shadow bounds.
Primary and decoration paint use their corresponding rendered masks. Clip and
karaoke slices preserve the original field. All `\Npgrd` / `\Nbpgrd` fields
stay stationary in video/script-frame coordinates, including during native
scrolling; outside each rectangle that target's ordinary color remains active.
See [positioned gradient syntax, resets and examples](position-gradient.md).

Paint follows the existing shaping/layout pipeline: fallback fonts, Japanese,
Myanmar marks, normal and gyaku-furigana, wrapping, native vertical text,
columns, and supported curved-text layout retain their masks and attached
paint. Furigana uses inherited per-glyph paint; horizontal alignment and
`\furichangepos0/1/2` clearance do not add another paint pipeline. Karaoke
splits coverage rather than gradient state; `\kO` hides every paint layer
until activation. Waiting-outline paint applies only to the first outline.
Reversed progressive wipes select logical primary/secondary paint sources
together with their fallback alpha; explicit fifth-channel decoration paint
continues through both waiting and active phases. Box-ring solid overrides
inside `\t` interpolate the existing gradient stops toward the solid value.

Existing layout restrictions still apply: curved events with furigana, semantic columns, or scrolling
fall back to normal layout; semantic columns ignore karaoke timing. Gradients
do not enable unsupported layout combinations. Native vertical furigana keeps
its existing native layout and region ownership. Global positioned alpha is a
separate whole-event field; there are no numbered positioned-alpha tags. Image fills and pattern paint keep their
existing precedence; no image, cycle, or polka tags are added for box rings.

`test/gradient_surface_selftest.c` compares actual target pixels and masks for
BS4 transforms/clips, independent box rings, all ten native borders, BS5 blur,
decorations, inherited furigana paint, karaoke visibility, animation/reverse
seek, and stationary scrolling fields. Existing colorcoding, image-fill,
pattern, karaoke, layout, ownership, and decoration regression suites provide
additional coverage. `.github/workflows/gradient-audit.yml` builds and runs
the entire Meson regression suite with ASan/UBSan and a shared-library build.
Positioned-target regressions also assert visible RGB on supported targets,
independent simultaneous channels and borders, paint replacement/reset, animated
coordinates/angles/stops, malformed input, drawing masks, clipping, fades and
outside fallback. CI results establish validation.

## Border directions

The direction of a border stop gradient can be a numeric angle, `iso`, or
`osi`. `iso` starts at the inner boundary and finishes at the outer
boundary. `osi` starts at the outer boundary and finishes at the inner
boundary. Each numbered ring uses its own inner and outer contours, including
the edges of holes. Stop percentages span that ring's local thickness. Color
and inverse-alpha stops can use different directions on the same ring.

| Border paint | Tags that accept `iso` and `osi` |
| --- | --- |
| First outline | `\3grd`, `\3gra`, `\1bgrd`, `\1bga` |
| All native outline rings | `\Nbgrd`, `\Nbga` for N = 1–10 |
| Positioned outline color | `\3pgrd`, `\Nbpgrd` for N = 1–10 |
| Waiting karaoke outline | `\3sgrd` |
| BS4 outward rings | `\Nbbgrd`, `\Nbbga` for N = 1–10, with `\bbgrd` and `\bbga` for ring 1 |

Positioned outline color applies contour paint inside its existing script
rectangle and retains the solid fallback outside. Four-corner gradient tags
still take corner values. The contour keywords apply to border paint only.

```ass
{\bord18\3grd(iso,&H0000FF&,50%,&H00FF00&,&HFF0000&)\3gra(osi,&H00&,&H80&)}Color and alpha
{\1bs12\2bs12\3bs10\1bgrd(iso,&H0000FF&,&HFF0000&)\2bgrd(osi,&H00FF00&,&HFFFF00&)\3bgrd(90,&H0080FF&,&HFF00FF&)}Three independent rings
{\bord18\3pgrd(0,0,640,360,iso,&H0000FF&,&HFF0000&)}Inside the script rectangle
{\bs4\boxp20\bbs14\bbgrd(osi,&H0000FF&,&HFF0000&)}BS4 outward ring
```

The renderer derives depth from the transformed, unblurred outline masks.
It keeps the ring's existing antialiasing and compositing. Blur samples beyond
the geometric edge retain that edge's endpoint paint. Thin or heavily
foreshortened rings may show only part of the ramp at pixel resolution.
Zero-width rings contribute no gradient surface. BS3 opaque boxes use their
existing background paint. If a contour field cannot be allocated or exceeds
the 16-megapixel raster limit, the affected paint falls back to its solid value. Ordinary transforms blend the sampled paints
when switching between an angle and a contour direction, or between
`iso` and `osi`. Same-direction transforms retain stop interpolation.

See [contour rendering and benchmarks](contour-performance.md) for the
boundary cache, exact distance transform, RGBA fast path and comparison workflow.

## Sliding gradient transitions

Slide widths can use [numeric expressions](expression-variables.md), such as
`\grds($height/2)`. Transform times can use percentages of event duration.

Ordinary `\t` transforms interpolate gradient angles, positions, and stops
across the whole painted area at once. Set `\grds20` before a transform to
reveal the destination paint progressively across the surface. Each endpoint
keeps its own angle, stops, and coordinate system while the wipe blends their
samples. Sliding is off by default.

The width is a nonnegative number in script-resolution pixels. `\grds0`
creates a sharp edge. The band moves from just ahead of the first projected
edge to just beyond the last edge, so even a very wide band starts with the
exact source and ends with the exact destination. The transform's start, end,
and acceleration control progress. The destination angle controls direction.
A solid destination uses the source angle. Corner gradients have no angle of
their own and use 0° unless the other endpoint supplies an angle. The same
screen-axis convention applies throughout: 0° travels right, 90° travels down,
and negative angles can travel up. Attached paint uses its rendered bounds,
while positioned fields use their script rectangles. Transitions between
positioned fields span both rectangles.

| Slide setting | Paint target |
| --- | --- |
| `\grds` | Default for every gradient channel |
| `\Ngrds`, `\Ngras`, N=1..5 | Numbered color and alpha |
| `\Nbgrds`, `\Nbgas`, N=1..10 | Native border color and alpha |
| `\Nbbgrds`, `\Nbbgas`, N=1..10 | Box-ring color and alpha, with `\bbgrds` and `\bbgas` for ring 1 |
| `\Npgrds`, N=1..5, and `\Nbpgrds`, N=1..10 | Same color channels as attached paint, with `\pgrds` for primary fill |
| `\pgrdalphas` | Whole-event positioned alpha |
| `\3sgrds`, `\3svcs` | Waiting first outline color |
| `\Nvcs`, `\Nvas`, N=1..4 | Same numbered channels as `\Ngrds` and `\Ngras`, with `\vcs` and `\vas` for primary fill |
| `\Nbvcs`, `\Nbvas`, `\Nbbvcs`, `\Nbbvas`, N=1..10 | Same native and box-ring channels as their stop-gradient equivalents, with `\bbvcs` and `\bbvas` for ring 1 |

Settings address the underlying paint channel. For example, `\3grds`,
`\1bgrds`, and `\1bpgrds` all control first-outline color. A specific
setting always takes precedence over the global one. The last valid setting
at the same specificity wins. Use `\1grds()` or bare `\1grds` to inherit
again, and `\1grdsoff` to disable just primary color sliding. `\grds()`
or `\grdsoff` clears the global default. Invalid widths leave settings intact.
`\r` restores the active style and Actor Colorcoding defaults. Settings
inside a `\t` apply to subsequent paint tags in that transform scope. If
transforms overlap on one channel, each slide starts from the paint resolved
by the preceding tags, in override order. The renderer accepts up to 32
overlapping in-progress slides on one channel.

```ass
{\grds20\1c&H0000FF&\t(0,1000,\1grd(45,&HFF0000&,60%,&H00FF00&,&HFFFFFF&))}Solid to gradient
{\grds20\1grds0\3grasoff\1grd(0,&H0000FF&,&H00FF00&)\t(0,1000,2,\1grd(-45,&H00FFFF&,&HFF0000&))}Sharp accelerated fill wipe
{\1grds12\1grd(0,&H0000FF&,&HFF0000&)\t(0,1000,\1c&HFFFFFF&)}Gradient to solid
{\pgrdalphas15\t(0,1000,\pgrdalpha(80,80,560,280,0,&H00&,&HC0&))}Fixed-frame opacity wipe
```


The global `\grdsd` sets the wipe direction independently of its width and
the orientation of either gradient. It accepts finite signed decimal degrees
and the border-only directions `iso` and `osi`.
`0` moves right, `90` down, `180` left, and `270` up. Equivalent angles wrap
around, so `-90` moves up. A bare `\grdsd` restores the active style or actor
default and otherwise uses the automatic gradient-derived direction.
The tag takes its direction directly. Parenthesized arguments are ignored.

Border slides use the same width tags listed above. With automatic direction,
a contour-oriented destination reveals paint through the thickness of its ring.
A solid or corner-gradient destination uses the preceding gradient's direction.
`\grdsdiso` and `\grdsdosi` can wipe across the thickness even when both
paints use numeric orientations. A numeric override can wipe across the screen
with contour-oriented paint. The band width is measured in script pixels and
scaled by the frame's vertical script scale for contour wipes. A sharp wipe
reveals the same normalized fraction of each selected ring at once.
Non-border wipes keep their numeric override or automatic direction.

Each wipe keeps the direction selected at its construction. Inside `\t`
the setting applies to subsequent tags in that transform, and the direction
itself stays fixed. Set a width with `\grds` or a compatible channel-specific
setting to enable a wipe. `\grds0` still gives a sharp edge.

```ass
{\grds20\grdsd180\1grd(45,&H0000FF&,&H00FF00&)\t(0,1000,\1grd(45,&HFF0000&,&HFFFFFF&))}Right-to-left wipe
{\grds20\grdsd180\grdsd\1grd(45,&H0000FF&,&H00FF00&)\t(0,1000,\1grd(45,&HFF0000&,&HFFFFFF&))}Inherited or automatic direction
{\bord20\3grds0\3grd(0,&H0000FF&,&H00FFFF&)\t(0,1000,\3grd(iso,&HFF0000&,&HFFFFFF&))}Sharp inside-out wipe
{\bord20\3gras12\grdsdosi\3gra(90,&H00&,&H80&)\t(0,1000,\3gra(90,&H80&,&H00&))}Outside-in alpha wipe with numeric stop direction
```

Sliding applies to gradient paint and transitions with a gradient endpoint.
Two solid ASS colors continue to interpolate normally. Image and procedural
pattern paint keep their existing precedence. The legacy `ASS_Image` API
continues to provide the solid fallback.

## Audit findings

The BS4 temporary bitmap path previously carried only a solid color and blend
mode, dropping fourth-channel gradient metadata. Box-border paint also lacked
an independent gradient namespace and was omitted when RGBA requirements were
recomputed from text alone. Captured box paint now accompanies geometry into
the existing sampler, including its fade and blend state.

Attached outline and shadow gradients previously used base-text bounds, while
different native rings could share padded composite allocations. Target bounds
now come from the shadow bitmap or the occupied ring mask. This changes
Mangetsu attached domains; four-corner VSFilterMod coordinates remain unchanged.
The positioned-gradient rectangle previously subtracted scrolling displacement,
moving a documented fixed-frame field. Its script-frame mapping now stays fixed.

Malformed vector arguments previously passed through permissive color parsing
and could replace valid paint. Validation now happens before state changes.
Reversed progressive fills previously swapped only legacy colors, leaving RGBA
gradient sources and fallback alpha in the wrong phase. Decoration fifth-layer
gradients were transferred only to the active primary phase. Both now retain
their intended logical paint source through the common karaoke paths.

Regression fixtures preserve existing restrictions: inline reading overrides
select karaoke rather than arbitrary visual style; ASS suppresses fill-only
shadows behind fully invisible fill; eight-value distortion places P0 last;
and ordinary single outlines have different mask-subtraction semantics from
native composite rings. Tests isolate reading bands and compare like geometry
rather than changing those established behaviors.

The inner-ring allocation-independence fixture permits one alpha unit of blur
rounding and two RGB units after unpremultiplication at opacity at least 128.
CoreText/macOS produces those quantization differences when a larger outer
ring changes the composite allocation. The fixture checks every mask pixel,
the sampled colors in the common covered region, and both gradient endpoints;
it does not require byte-identical blurred allocations. Other mask/color
comparisons retain exact equality where the geometry and allocation are equal.

Global positioned opacity is available through [`\pgrdalpha`](positioned-alpha.md).
It combines with existing alpha on non-box surfaces, preserves paint outside
its fixed rectangle, and excludes all box backgrounds and borders.

## Reusable style paint

All families in the table can be declared in `mangetsu-style` comments, including
`\pgrdalpha`, with the same inline argument grammar and limits. **Metadata uses
first-valid-source-wins per target and color/alpha channel**, across comments.
Aliases share a source slot; malformed declarations and empty/zero resets do
not reserve one. Solid fallback colors do not compete with gradients. Inline
dialogue keeps last-valid-source-wins and can replace inherited paint with
another gradient, a solid, or an image. Images remain excluded from metadata.

Bare/named `\r` restore style paint before the actor appearance patch. Empty
gradient tags restore inherited paint for their own channel when configured;
positioned-color resets still require a current positioned source. Other
channels and unextended files retain existing behavior. See [style extensions](style-extensions.md)
for the complete family list, effective actor precedence, load-time ownership
and embedded-host metadata ingestion. RGBA remains necessary for varying RGB.
