# Experimental Furigana Extension

This fork supports an experimental native furigana syntax in normal event text:

```ass
<base|furi>
<base|furi|gyaku-furi>
<base||gyaku-furi>
```

Furigana parsing is enabled by default. A text sequence is treated as furigana
only if it is an angle-bracket group containing exactly **one or two valid,
unescaped field separators** (`|`) outside ASS override blocks. Angle brackets
alone do not activate furigana. `<test>` and `<{\c&H3535C5&}test>` remain ordinary
ASS text: the angle brackets are visible, and the color override executes
normally. Pipes inside `{...}` are not field separators.

The base must contain text. Field 2 is ordinary furigana; optional field 3 is
gyaku-furi, using the same font, shaping, size/scales, colors/alpha,
outline/shadow, transforms and inherited Mangetsu properties, on the **opposite
side** of the base. Field 2 may be empty when field 3 contains text. An empty
third field is allowed (`<base|furi|>` is equivalent to `<base|furi>`). At least
one annotation must contain text.

Inside an angle-bracket candidate, `\|\` produces a literal pipe **before field
splitting**. `<ABC\|\DEF|reading>` has base `ABC|DEF`, and `<ABC\|\DEF>` has no
field separators and renders as ordinary `<ABC|DEF>`. This three-character
escape is scoped to angle-bracket candidates; the existing Mangetsu escapes
`\<`, `\>`, `\|` and `\\` remain supported.

Malformed groups, including three or more real separators, remain ordinary ASS
text, with normal override parsing. Balanced override blocks are accepted
inside valid ruby for karaoke timing, but only karaoke tags in the reading are
interpreted. Place other overrides around the whole group to inherit them on
the base and both annotations. A group cannot contain a hard line break; place
line breaks between groups.

## Karaoke timing

Karaoke timing may be placed in the reading side:

```ass
<病|{\k30}や{\k26}ま{\k10}い>
```

Each visible timed reading segment maps to a corresponding region of the
complete shaped base. The regions follow the relative visible widths of the
shaped reading segments, so they are not forced into equal divisions. Region
ownership follows the shaped visual order after bidi reordering, rather than
karaoke tag source order. `\kf`
and its `\K` alias use the same interval for the progressive reading fill and
the matching base region. Their sweep follows the reading segment's bidi
direction, including on the corresponding base region. Lowercase `\ko`
retains its existing meaning. Uppercase `\kO` is Mangetsu reveal karaoke:
each reading segment and matching base region are hidden before their shared
start and appear fully at that start. It has no progressive sweep.

An empty timing is a wait. It advances the shared event karaoke clock but does
not create a base region:

```ass
<同|{\k30}お{\k20}{\k50}な>
```

Karaoke tags in the base side are invalid and ignored for karaoke purposes;
they neither create a segment nor alter timing after the group:

```ass
<{\k50}病|やまい>
```

When the reading has no internal karaoke timing, ordinary outer karaoke is the
fallback and activates the base and reading together:

```ass
{\k50}<love|ai>
```

All timing belongs to one event-level timeline. A segment started in a reading
therefore remains active after the closing `>` until another karaoke tag starts
a segment:

```ass
<掴|{\k40}つ{\k60}か>ん{\k70}だ
```

Here the 60-centisecond segment owns `か`, the matching second base region, and
`ん`. Normal text without furigana continues to use the existing libass/VSFilter
karaoke path unchanged.

Both annotations use that same timeline. When both fields contain readings,
field 2 owns the internal-karaoke mapping onto the base; field 3 renders its
own timed segments without overwriting that mapping. For `<base||gyaku-furi>`,
field 3 owns the mapping instead. Outer karaoke remains inherited by both.

## Tags

```ass
\furi0
\furi1
\furis<N>
\furisx<N>
\furisy<N>
\furifsp<N>
\furim(x,y)
\furipos(x,y)
\furiap1
\furiap0
\furiplaceauto0
\furiplaceauto1
\furichangepos0
\furichangepos1
\furichangepos2
\furistyle<N>
```

`\furi0` disables parsing of `<base|furi>` groups from that point in the event.
`\furi1` re-enables it.

Sizing values are percentages of the base text size. `\furis<N>` sets both
furigana axes. `\furisx<N>` and `\furisy<N>` set the horizontal and vertical
axes independently. The defaults are `\furis50`, `\furisx50`, and `\furisy50`.

`\furifsp<N>` mirrors ASS `\fsp`, but applies only to furigana text. The default
is 0.

The existing `\furiap1` / `\furiap0` controls remain backward compatible. They
control the additional automatic vertical gap, enabled by default (4% of the
base font size). `\furiap0` removes that additional gap. Both settings retain a
minimum visual clearance, based on the actual shaped base/annotation bounds
and their sizes, even when a font's ascender or descender metrics are too tight.
This older shorthand controls the gap; it is **not an alias** for the new
two-line outward-placement tag.

Use `\furim(x,y)` to adjust the reading after automatic layout resolves its
attachment. X moves along the reading axis. Y adds distance from the base.
Negative Y can overlap the base. Each side of a paired reading interprets Y
independently.

| Resolved attachment | Positive X | Positive Y |
| --- | --- | --- |
| Horizontal above (usual normal) | Right | Up |
| Horizontal below (usual reverse) | Right | Down |
| Vertical right (normal) | Down | Right |
| Vertical left (reverse) | Down | Left |

The implicit margin is zero. An explicit `\furim(0,0)` selects automatic
placement even when `\furipos` is present. `\furim()` restores the current
style's margins and whether the style declares them. Signed and fractional
values, numeric expressions, relative operands such as `~-2`, and animated
`\t` values work. Each group captures the applicable overrides when it is parsed.

Neighboring readings on the same attachment side retain clearance along the
reading axis even when their perpendicular margins put them at different
heights or distances. Horizontal layout can increase the spacing between the
base characters to preserve reading order and readability.

Both margin components use PlayRes coordinate units and the base text's scale
on the corresponding physical axis, including `\fscx`, `\fscy` and `\scale`.
For example, in native vertical mode `\fscy` scales X (along the text)
and `\fscx` scales Y (across it). Font size affects the automatic attachment
geometry while the specified displacement remains in script units.

`\furipos(x,y)` is an inline physical-axis override. Positive X moves right
and positive Y moves up. It applies after attachment with the additional
`\furiap` gap suppressed, and supports overlap. Its axes scale with the base
text's `\fscx`, `\fscy` and `\scale`. A paired horizontal reading follows the
opposite side when a manual displacement takes the normal reading across the
base. An explicit `\furim`, including an inherited style margin, takes
precedence over `\furipos` in either order. The implicit zero margin permits
manual positioning. `\furim()` can reveal a manual offset when the style
leaves margins implicit. `\furipos()` restores the position fallback and
`\r` restores the target style's defaults.

`\furiplaceauto0` is the default. `\furiplaceauto1` selects outward ordinary
furigana **only when the event has exactly two laid-out text lines**, including
lines produced by wrapping: field 2 goes above the visual top line and below
the visual bottom line. Field 3 always goes on the opposite side. One line and
three or more lines retain the usual attachment sides. The margin uses the
side selected for the visual line. Physical inline offsets apply from that
attachment and can cross it.

`\furichangepos` has three vertical layout modes. The default remains 0:

| Mode | Interline spacing | Vertical positioning |
| --- | --- | --- |
| `\furichangepos0` | Compact: add clearance for actual X-overlapping annotation collisions. Different lines' readings may share a vertical band when horizontally separated. | Preserve the original ASS base-text anchor. |
| `\furichangepos1` | Existing furigana-aware line/block reservation. | Include ruby in vertical block positioning, preserving the older behavior. |
| `\furichangepos2` | Strict interline ruby reservation: separate complete occupied bands of consecutive lines, regardless of X overlap. | Preserve the original ASS base-text anchor, like mode 0. |

Mode 0 preserves the outer base line or base-block center while adding internal
spacing only where actual annotation collisions require it. Ruby at the outer
edges does not expand the vertical placement bounds, and can extend outside
the video just like other positioned content. For example, these keep the same
single-line base baseline Y:

```ass
{\pos(640,500)}漢字
{\pos(640,500)\furichangepos0}<漢字|かんじ>
{\pos(640,500)\furichangepos0}<漢字|かんじ|KANJI>
```

`\furichangepos1` enables the older vertical reserve-space behavior: upper and
lower annotation overhang may enlarge vertical line/block bounds and move base
lines. Mode 2 does not change this behavior or replace the compact mode 0.

Mode 2 measures the actual shaped occupied bounds of each line's main text,
normal furigana and gyaku-furi, including outlines, shadows and the existing
antialias footprint. It adds only the missing space between consecutive bands,
with a consistent one-pixel safety clearance. Existing sufficient spacing adds
nothing; multiple annotations contribute their union, rather than summing the
same extent repeatedly. Complete lines move with their attached readings.
The shared typographic reading baselines remain in use, including for combining
marks. A single-line subtitle has exactly the same base placement as mode 0.

For top alignment (`\an7`–`\an9`), the first base line stays fixed and later
lines move down. For bottom alignment (`\an1`–`\an3`), the last base line stays
fixed and preceding lines move up. For center alignment (`\an4`–`\an6`), extra
spacing is distributed around the original **base-text block center**, without
recentering on the expanded ruby bounds. These rules apply to both `\pos` and
ordinary margin positioning, and to explicit line breaks and automatic wrapping.

This is useful when gyaku-furi below one line and normal ruby above the next
would share vertical space in compact mode, even though their X ranges differ:

```ass
{\an8\furichangepos2\furis70}<satou|ဆာတို့|佐藤>-<san|စံ> ...\Nဆိုတော့က <suzuki|စူဇူကီ|鈴木>-<kun|ကွန်း> ...
```

With mode 2, the first line's lower gyaku-furi band ends before the second
line's upper normal-ruby band begins; the first base line retains its ASS Y
position. Select mode 0 when compact sharing is desired.

The mode is inherited and captured per group, and `\r` or parameterless
`\furichangepos` resets it to 0. A mode-2 group enables strict clearance on
either adjacent boundary of its final visual line; each affected boundary
uses the complete contents of both lines, including groups using other modes.
Other boundaries retain compact behavior unless legacy mode-1 reservation is
active. If an event also contains mode-1
groups, their legacy vertical reservation and event positioning still apply;
strict boundaries credit that existing space before adding any missing gap.
A mode-2 group alone never switches the event to mode-1 block positioning.
For compatibility, numeric values other than 0 and 2 retain the older nonzero
mode-1 interpretation.

All three modes use the **same horizontal accommodation**: wide readings may
expand base-run advances, move following text in X, increase line width and
affect horizontal alignment/centering. Switching the mode does not change base
or ruby X coordinates, horizontal spacing or final line width. It does not
change annotation shaping, opposite-side placement, minimum clearance or the
two-line rule.

`\furistyle<N>` controls horizontal group layout. The default is
`\furistyle0`. `\furistyle0` and `\furistyle1` start from the base text's normal
shaped advance. Furigana is centered over the base by rendered glyph bounds
and may freely overhang it horizontally; being wider than the base does not by
itself add main-line spacing. Ordinary non-furigana text does not participate
in ruby collision avoidance. If separately annotated furigana groups visually
approach too closely, Mangetsu measures their occupied bounds, including
overhang, strokes and shadows, separately on each side of each visual line.
The occupied bounds include the rasterizer's antialias fringe so mathematically
separate outlines also retain visible separation. The existing base-spacing
path inserts horizontal room between affected base regions to maintain a small
size-scaled gap, preserving visual base-group order and keeping readings
centered over their bases. It runs with all three `\furichangepos` modes;
this tag controls only vertical reservation.
`\furistyle2` retains its explicitly requested manga-style X-fit: furigana
wider than its base is horizontally shrunk to the base width, while shorter
furigana keeps its normal width. The base advance is kept unchanged.

## Examples

```ass
{\furi1}<明日|あした>また会う
{\furi1\furis45\furifsp1\furim(0,3)}<明日|あした>また会う
{\furi0}<A|B>
{\furi1\furistyle0}<水鏡|みずかがみ><心誘う|こころいざなう>
{\furi1\furistyle1}<水鏡|みずかがみ><心誘う|こころいざなう>
{\furi1\furistyle2}<水鏡|みずかがみ><心誘う|こころいざなう>
<漢字|かんじ|KANJI>
<漢字||KANJI>
<ABC\|\DEF|reading>
{\furiplaceauto1}<上段|じょうだん>\N<下段|げだん>
{\furichangepos1}<漢字|かんじ>
{\an8\furichangepos2}<上段||UPPER>\N<下段|lower>
```

Furigana is shaped and rendered as sidecar glyphs tied to the base glyph range.
The base text remains the primary text for horizontal line layout and wrapping.
The existing typographic attachment height keeps short, descender-only and
tall base glyphs aligned where possible. Shaped outline/stroke/shadow bounds
extend that attachment when nominal metrics would violate visual clearance.
Base and annotation geometry remain separate. Annotation bounds participate in
rendering, effects and horizontal alignment in all three modes; only groups
with `\furichangepos1` contribute their vertical overhang to outer block
positioning. Mode 2 reserves complete bands only between affected lines.
Multiple groups on a line reserve the maximum upper and lower overhang, rather
than summing it.

Regression coverage is in `test/furi_selftest.c` (`furi-extension` in Meson),
with additional `furi-tight-ascent` and `furi-tight-descent` geometry runs using
original fixture fonts whose ink exceeds their nominal metrics. GitHub Actions
also runs these under AddressSanitizer/UndefinedBehaviorSanitizer in the
Mangetsu furigana regression workflow. Builds are performed in CI.

## Native vertical layout

With `\vert1`, the same syntax creates native vertical readings: normal ruby
is physically right, gyaku is physically left, and both flow top to bottom.
Column direction never exchanges the sides. Reading spacing/fitting and karaoke
use Y; column reservation uses measured X extents. See
[native vertical furigana](native-vertical.md#native-vertical-furigana) for
placement modes, screen-coordinate offsets and examples. The descriptions of
above/below placement and X fitting in this document apply to horizontal text.
