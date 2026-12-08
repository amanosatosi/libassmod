# Underline and strikethrough decorations

| Tag | Effect |
| --- | --- |
| `\ule1` | Extend an active `\u` underline to the common horizontal line bounds |
| `\ule0` | Use normal underline lengths |
| `\sle1` | Extend an active `\s` strikethrough to the common horizontal line bounds |
| `\sle0` | Use normal strikethrough lengths |

Both extensions start disabled. `\r` and `\rStyle` restore the style defaults
alongside the style's ordinary underline and strikeout settings.

~~~ass
{\an7\u1\ule1}Name: Alexander\NOccupation: Adventurer\NAge: 24\NSpecial ability: Magic resistance
~~~

Mangetsu measures the visible, laid-out horizontal lines after shaping,
wrapping, spacing and column positioning. Under standard left, center or
right alignment, the longest line sets the two common edges. If lines
are individually aligned or column placement moves their edges, the
common bounds are the outer envelope of the resulting lines.

The renderer extends a band on an edge only when its outermost glyph has that
decoration and extension enabled. It uses that glyph's selected font
metrics, scale, color, alpha and transforms. Internal runs retain their
own thickness and vertical position. An explicitly undecorated edge or
one with its extension disabled stays unchanged. Undecorated runs inside a
line keep their gaps. Layout spacing between adjacent enabled glyphs is
covered by the preceding glyph's band. Empty and trimmed whitespace-only lines receive no
decoration. The extension applies to horizontal layout.

The extension leaves glyph placement, text advance, line breaks and
`\box` sizing intact. For an example with columns and mixed states, see
[the rendering fixture](../samples/extended-decorations.ass).

## Geometry

`\u1` and `\s1` enable the respective decorations. Setting properties
leaves the enable flags as they are.

| Underline | Strikethrough | Arguments and default |
| --- | --- | --- |
| `\ut` | `\st` | Nonnegative script-unit thickness or a percentage of the selected font's thickness. Defaults to that font's thickness. |
| `\uy` | `\sy` | Signed offset from the original font-defined center. Positive values move down. Defaults to zero. |
| `\upad` | `\spad` | A signed scalar, `(value)`, or `(left,right)`. Positive padding extends an end and negative padding trims it. Defaults to zero. |
| `\urnd` | `\srnd` | Nonnegative script-unit corner radius. Defaults to zero, which gives a rectangle. |

For example `\ut4` uses a 4-unit thickness, `\ut200%` doubles the font
thickness, and `\upad(-5,10)` trims the left end and adds 10 units at the
right. A width trimmed to zero produces an empty band. A thicker band
grows around its original center. When horizontal and vertical scales
differ, they scale the corresponding axes of the geometry.

The renderer lays out the text and completes `\ule` and `\sle` first.
It applies padding to the ends of each continuous band, then clamps the
corner radius to half the width or height. A half-height radius makes a
capsule when the width permits it. Internal paint changes divide the
painted output along the transformed glyph boundaries while sharing the
band outline. Font, geometry, line and transform changes can begin a
new band. A shaping cluster is an indivisible unit. Undecorated text
breaks a band.

## Paint and separation

| Underline | Strikethrough | Arguments and default |
| --- | --- | --- |
| `\uc` | `\sc` | ASS fill color, for example `&H00FFFF&`. Inherits shared `\5c`, then text fill. |
| `\ua` | `\sa` | ASS fill alpha, from `&H00&` opaque to `&HFF&` transparent. Inherits shared `\5a`, then text fill alpha. |
| `\ugrd` | `\sgrd` | Attached fill gradient using `\grd(angle,color[,offset%,color…],color)` syntax. Inherits shared `\5grd`, then text fill when no independent fill source is set. |
| `\ubord` | `\sbord` | Nonnegative ASS border thickness. Inherits the text border stack. An explicit size replaces the stack with the first border; zero removes it. |
| `\ubc` | `\sbc` | ASS border color for the first border. Inherits the text border color. |
| `\uba` | `\sba` | ASS border alpha for the first border. Inherits the text border alpha. |
| `\ushad` | `\sshad` | Signed diagonal shadow distance. Inherits the text shadow's X and Y offsets. |
| `\ublur` | `\sblur` | Nonnegative Gaussian blur radius. Inherits the text blur's X and Y values. |
| `\usep` | `\ssep` | `1` separates the decoration outline and stroke from the glyphs. `0` clears explicit separation. Defaults to zero. |
| `\ulayer` | `\slayer` | `0` uses the default plane, `1` paints behind text, and `2` paints in front. The defaults are behind for underline and in front for strikeout. |

Independent color or gradient takes precedence over the shared fill color
source. Independent alpha takes precedence over the shared fill alpha
source, including `\5gra`. Color and alpha are resolved separately. A new
solid fill color replaces the preceding gradient for that decoration.
Separate outlines are also used when a customized geometry, independent
paint or explicit rendering plane requires one. Clearing `\usep` or
`\ssep` leaves those properties active.

Each independent plane paints the complete shadow, border and fill
stack. Within a plane the underline bands precede the strikethrough
bands, and bands of the same kind follow visual order. ASS event layers
and collision order remain in effect. With no advanced properties,
the existing glyph and decoration rendering paths are used.

~~~ass
{\u1\ut5\upad(4,9)\urnd2.5\uc&HFFFFFF&\ubord2\ubc&HFF0000&\s1\st3\sc&H0000FF&\sbord0}Independent borders
{\u1\ut5\ugrd(45,&HFF0000&,&H00FFFF&)\1grd(0,&H0000FF&,&HFF00FF&)}Independent gradients
~~~

## Style metadata and resets

Write canonical override tags in a `mangetsu-style` comment immediately
after the `[Events]` format line. The existing ASS Style field chooses the
style. Omit inherited properties. Write a zero explicitly when it must
override an inherited value. All tags in this reference, including
`\ule` and `\sle`, can be stored this way. Ordinary style Underline and
StrikeOut values still determine whether each decoration starts enabled.

~~~ass
Comment: 0,0:00:00.00,0:00:00.00,Form,,0,0,0,mangetsu-style,{\ule1\ut200%\uy2\upad(5,15)\urnd2\uc&HFFFFFF&\ubord0\ulayer1}
Dialogue: 0,0:00:01.00,0:00:05.00,Form,,0,0,0,,{\u1}Name: Ada\NDepartment: Analysis
~~~

A bare tag restores its active style setting. For example `\upad20`
overrides a style's padding, `\upad0` removes it, and `\upad` restores the
style value. If the style omits a property, its normal inheritance
applies. `\r` restores the event style, and `\rOtherStyle` loads that
style's values.

## Transformations and limits

Numeric geometry and effect values, colors, alpha and attached fill
gradients can animate through `\t`. The starting and target thickness
are evaluated from their absolute and font-relative components, so a
transform can interpolate between `\ut100%` and `\ut4`. Border, shadow
and blur can animate from inherited values. The new separation and
rendering-order flags are discrete and are ignored inside `\t`. The existing
`\ule` and `\sle` flags keep their discrete behavior in transforms.

Numeric operands accept expressions and explicit relative `~+` and
`~-` increments. In thickness, the final percent sign applies to font
metrics. For example `\ut((100+50)%)` uses 150% thickness. In metadata,
numeric expressions are stored and evaluated per event. Gradient stop
expressions follow the existing gradient parser and its metadata rules.

Bands follow glyph scaling, rotation, shear, projection and event
clipping. Independent bands currently apply to horizontal base text.
Native vertical text and furigana readings keep their existing
decoration behavior. Independent bands do not currently follow the
special word-level corner pin. Standard ASS mask hosts receive flat fallback colors for
RGBA-only gradients. Extremely large or invalid geometry is bounded.
The advanced fixture is rendered through the RGBA API at the start and
midpoint of its transform in GitHub Actions. See
[the ASS fixture](../samples/advanced-decorations.ass).
