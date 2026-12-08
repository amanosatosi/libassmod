# Modern drawings

`\draw1` starts a Mangetsu drawing group. `\draw0` returns to text. Positive
`\p` values switch immediately to legacy ASS drawing mode. Entering modern
mode cancels legacy drawing mode and its scale level. `\p0` ends legacy mode
and leaves an active modern group alone. Repeating `\draw1` keeps the current
group. `\draw0` leaves an active legacy drawing alone. Drawing mode switches
take effect outside `\t`. A style reset can change the active paint while
the drawing mode stays active.

## Coordinates and paint

Coordinates are script-resolution units with 1/64-unit precision. They can
be negative. Space separates parameters. The usual `\fscx`, `\fscy`, `\fsc`,
`\scale`, rotation, position and movement tags apply. `\pbo` is a legacy
drawing control.

A group occupies one place in layout. Its components use the same coordinate
system. An override block separates paint components, so a color or alpha
change cannot move the origin. Each component finishes its shadow,
borders and fill before the next component is drawn. Put a fresh move after
each override block. The path, pen and spline do not cross that boundary.
In a mixed event the renderer paints text and legacy drawings in their
ordinary layer order, then paints modern drawing components.

`\an` anchors the union of the component geometry after geometry
subtraction. Negative coordinates and off-center components contribute to
the bounds. Shadows, outlines, blur and pixel knockouts do not move the
anchor. `\pos` and `\move` move the resulting group together.

~~~ass
{\an7\pos(160,80)\draw1\c&H0000FF&}m 0 0 l 200 0 200 100 0 100{\c&HFFFFFF&}m 50 25 l 150 25 150 75 50 75{\draw0}
~~~

## Path commands

| Add | Hole | Knockout | Parameters and behavior |
| --- | --- | --- | --- |
| `m` | `hm` | `km` | `x y` starts a contour after closing the previous one |
| `n` | `hn` | `kn` | `x y` sets the pen without forcing closure within the same operation, as in ASS |
| `l` | `hl` | `kl` | `x y` for each line endpoint |
| `b` | `hb` | `kb` | `cx1 cy1 cx2 cy2 x y` for each cubic Bézier |
| `q` | `hq` | `kq` | `cx cy x y` for each quadratic Bézier |
| `a` | `ha` | `ka` | `rx ry rotation large-arc sweep x y` for each elliptical arc |
| `s` | `hs` | `ks` | `x1 y1 x2 y2 x3 y3` starts a B-spline using the current pen and three controls. Additional pairs extend it |
| `p` | `hp` | `kp` | `x y` for each additional active B-spline control |
| `c` | `hc` | `kc` | Closes the active B-spline by reusing its first three controls |

Moves, lines and curves accept repeated parameter groups. A valid move with
a different prefix closes the previous contour and switches operations.
Segments with a different prefix require their own prefixed move. Isolated
segments, incomplete groups, out-of-range coordinates and unknown commands
are skipped. The end of a component closes the active contour automatically.
There is no `z` command.

Arc rotation is in degrees. Both flags take `0` or `1`. `large-arc=1`
selects the longer sweep and `sweep=1` selects the positive-angle direction
(clockwise with unrotated screen axes). Radii use their absolute values.
Zero radii make a straight line, coincident endpoints omit the segment,
and radii that cannot span the endpoints grow proportionally. These are
SVG endpoint-arc semantics. Mangetsu uses native quadratic segments and
represents elliptical arcs with cubic pieces of up to 45 degrees.
[SVG arc implementation notes](https://www.w3.org/TR/SVG11/implnote.html#ArcImplementationNotes)

## Subtraction

Subtraction is scoped to the paint component where it is declared. Each
`h` contour subtracts from that component's additive shape before stroking.
Their union is subtracted regardless of winding direction. Exterior pieces
of a hole contribute no geometry. The resulting inner edges participate in
numbered borders, contour gradients, shadow and blur.

~~~ass
{\draw1\bord3}m 0 0 l 200 0 200 100 0 100 hm 50 50 hq 100 0 150 50 100 100 50 50{\draw0}
~~~

`k` contours cut the rendered contribution of their component, including
its fill, borders, shadow and blur. The union of the knockout contours is
antialiased and applied once to the composited contribution. It produces
no inner outline and leaves other components, events and video pixels intact.
An axis-aligned cut on screen pixel boundaries can be applied directly
while emitting painted regions.
An earlier colored component can show through a later component's hole or
knockout. Repeat the contours in several components to subtract from each.

~~~ass
{\draw1\bord3\shad4\blur1}m 0 0 l 200 0 200 100 0 100 km 50 50 kq 100 0 150 50 100 100 50 50{\draw0}
~~~

## Compatibility and limits

Legacy `\p` drawings continue to use the legacy parser and layout.
Renderers without Mangetsu's `\draw` support can display modern path data
as literal subtitle text. Use legacy drawings or provide an alternate
subtitle track when targeting those renderers.

Vector `\clip` and `\iclip` recognize additive `q` and `a`, including in
scaled clips. Existing clip paths without either command use the legacy
parser. Small coordinates and oversampling can reveal the fixed 26.6 outline
precision. Only Boolean paths are flattened before rasterization or stroking,
with a half-subpixel control-flatness threshold in script units.

Boolean processing uses the vendored C libtess2 sweep and its boundary
output. This supplies intersection handling and normalizes each subtractive
contour before union, including self-intersections and opposite winding.
The fork uses double precision for intersections and a bounded allocator.
The sources require no additional installed library, C++ toolchain or GPU
and are distributed under SGI Free Software License B 2.0. See the
[vendored license](../libass/tess/LICENSE.txt) and
[pinned upstream source](https://github.com/memononen/libtess2/tree/8dbd6483e920311a58c9af10a10beb278efebc36).

The parser caps each component at 1 MiB and 65,536 generated points.
Boolean processing caps flattened input and transferred boundary contours at
8,192 points and uses up to 32 MiB of tessellator allocations. Components
exceeding these limits can be omitted. The RGBA API provides the existing
gradient and advanced paint support. Hosts that request only legacy masks
receive the renderer's normal flat-color fallback for RGBA-only paint.

SVG documents or attachments, named or nested objects, geometric primitives,
explicit contour closing, drawing backgrounds, adaptive resizing and
nine-slice layouts, ASA features, and editor UI integration are deferred.
