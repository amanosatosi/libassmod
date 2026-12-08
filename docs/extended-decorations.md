# Extended underlines and strikethroughs

| Tag | Effect |
| --- | --- |
| `\ule1` | Extend an active `\u` underline to the common horizontal line bounds |
| `\ule0` | Use normal underline lengths |
| `\sle1` | Extend an active `\s` strikethrough to the common horizontal line bounds |
| `\sle0` | Use normal strikethrough lengths |

Both extensions start disabled. `\r` and `\rStyle` restore these defaults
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
