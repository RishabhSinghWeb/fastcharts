# The `.fchart` file format

A document is plain text: one object per line, `key=value` pairs. A line that starts with `#` is a comment. Omitted
keys take the defaults below, so a generator writes only what matters. y grows downward. Saving writes the complete
geometry, so a saved file loads back to exactly the same document.

```
fastchart 1
box id=1 x=0 y=0 w=200 h=70 fill=#1f4e79 color=#ffffff size=16 bold=1 text="Jane Doe\nCEO"
box id=2 x=0 y=160 align=left valign=top text="[b]Engineering[/b]\n[color=#c00000]hiring[/color]"
# attached at both ends: it picks its sides and curve handles itself
arrow from=1 to=2
# the same connection with everything spelled out
arrow from=1 fa=0.5,1 to=2 ta=0.5,0 c0=100,110 c1=100,120 color=#c00000 width=3 heads=both
# a free arrow, no boxes
arrow p0=300,0 c0=380,0 c1=380,140 p1=250,190
```

[`examples/orgchart.fchart`](../examples/orgchart.fchart) is a small hand-written file.
[`examples/primitives.fchart`](../examples/primitives.fchart) uses every style key on this page; its export is below.

![Every style key in one document](../examples/primitives.png)

A line whose first word is not `fastchart`, `doc`, `box` or `arrow`, or whose `key=value` syntax is broken, is
skipped. A box or arrow line with an unknown key or a bad value is loaded without that key. Both kinds are counted,
and the status bar reports the count with the first line number.

Pasting text in this format into the window adds those objects at the mouse, so the output of a script can be
pasted straight in. Any other pasted text becomes a new box.

## Keys

| Key | Object | Default | Meaning |
|---|---|---|---|
| `font` | `doc` line | DejaVu Sans | `doc font=NAME` anywhere after the header: the font of every box in this document (see [Fonts](#fonts)) |
| `id` | box | none | an integer from 0 up, local to the file; arrows refer to boxes by it |
| `x y w h` | box | 0 0 160 60 | position and size in world units |
| `text` | box | empty | quoted; escapes `\n \t \" \\`; markup in [Rich text](#rich-text) |
| `fill` / `color` | box | `#dce9f9` / `#1a1a1a` | fill and text color: `#rgb`, `#rrggbb` or `#rrggbbaa`. Fill alpha: see [Styled boxes](#styled-boxes) |
| `size`, `bold` | box | 14, 0 | text size in world units, bold 0/1 |
| `align`, `valign` | box | center, middle | `left` `center` `right`; `top` `middle` `bottom` |
| `radius` | box | 0 | corner radius in world units, clamped to half the shorter side (`radius=999`: a pill, or a circle on a square box) |
| `border` | box | automatic | border color `#rrggbb[aa]`; alone it is 1 unit wide |
| `bw` | box | automatic | border width in world units (scales with zoom), drawn inside the edge along the radius; `bw=0` = no border; alone it keeps the automatic color |
| `pad` | box | 6 | text inset from the box edges, world units (wrapping width = `w` - 2 x `pad`) |
| `lh` | box | natural | line height factor: a line advances `lh` x its largest font size and the glyphs sit centered in it (half-leading, like CSS `line-height`). Absent = the font's own line height |
| `wrap` | box | 1 | `wrap=0`: no automatic wrapping, lines break only at `\n` (text wider than the box runs over its edge) |
| `img` | box | none | image file, PNG or JPG, quoted, relative to the folder of the `.fchart` (or absolute): `img="pics/a b.png"`. Drawn over the fill, inside the border and the radius, under the box's own text |
| `fit` | box | contain | `contain` (whole image, centered, the fill shows around it), `cover` (fills the box, cropped at the center), `stretch` |
| `from` / `to` | arrow | none | box ids the ends attach to |
| `fa` / `ta` | arrow | auto | attach point inside the box as `u,v` in 0..1 (`0.5,1` = bottom middle) |
| `p0` / `p1` | arrow | none | end points; required for an end that is not attached |
| `c0` / `c1` | arrow | auto | Bezier handles of the start and the end |
| `color`, `width` | arrow | `#404040`, 2 | line color and width |
| `heads` | arrow | end | arrowheads: `end`, `start`, `both`, `none` |
| `auto` | arrow | 0 | 1 = the arrow picks its sides and bend again whenever its boxes move (arrows made with the keyboard have it; reshaping one by hand clears it) |
| `dash` | arrow | 0 | 1 = dashed (dash 3 widths, gap 2), 2 = dotted (round dots one width across, 2 widths apart). The pattern is in world units from the arrow's `width`, so it zooms with the drawing; it is stretched a little so the line starts and ends on a dash or dot. Heads stay solid. In a chain the pattern runs through all pieces (below) |
| `lock`, `group` | both | 0, none | locked 0/1; objects with the same group number form a group |

## Chains

One connection can be several arrow records: straight pieces and small arcs at the bends, all with the same
`group=N` and `heads=none` on all but the last. Pieces of a group whose ends meet (the end of one within 0.02 units
of the start of the next, no head between, same `width`, `color` and `dash`) are a chain:

- they join without a gap, notch or darker spot when the tangents agree at the joint (ends are cut square across
  the curve; give a bend an arc, not a corner), also with a translucent color;
- a dashed or dotted chain has one pattern: each piece continues where the last stopped, with the nominal lengths
  (no stretching), shifted so the last piece ends on a dash or dot, where the head is;
- SVG export writes a chain as one `<path>`;
- zoomed far out, a tiny grouped arrow is drawn as a short line, not as a dot, so the bend stays closed.

Limits: where the bend radius is under about 1.5 px on screen the pieces overlap, and a translucent or dashed chain
shows that pixel a little darker. Reshaping one piece by hand breaks the chain where the ends no longer meet. The
pattern phase is worked out when the file is read or an arrow changes; files do not store it.

## Styled boxes

A box with none of `radius` `border` `bw` `pad` `lh` `wrap` `img` is a plain box: opaque fill (the alpha of `fill`
is ignored) and the automatic border (1 screen px in a darker shade of the fill, or the color from Settings > View >
Box border; the Effi "borders" knob turns it off). Plain boxes are the ones the renderer draws as point sprites at
small sizes; a million of them is the benchmark case.

Any of those keys with a non-default value makes it a styled box: the alpha of `fill` is blended (`fill=#00000000
bw=0` = text only), an automatic border takes the fill's alpha, and an explicit `bw` always draws. Translucent boxes
blend in drawing order with the boxes and text under them. Selection shows on every style (2 px in the selection
color along the radius). The window has no controls for these keys: they come from files and pasted text, and copy,
paste, duplicate and undo keep them.

## Images

Images load when a box showing them first comes into view (and for every export), are mipmapped, and blend with
their own alpha: a transparent PNG shows the fill, and anything drawn earlier, through. Sides over 4096 px are
halved. A file that cannot be read draws a light hatched placeholder with the path as written. Boxes later in the
file draw over the image, so a caption is a later box. SVG export embeds the file itself (`<image>` with a data
URI). After "Save as" into another folder, relative paths start there. A file changed on disk is read again when the
document is opened again.

## Fonts

`doc font=NAME` makes the canvas use `assets/fonts/NAME-Regular.ttf` and `NAME-Bold.ttf` (next to the binary) for
that document; quote a name with spaces. Inter is bundled (`doc font=Inter`); any other family works by dropping its
two static TTFs there. Without the line, or when the files are missing (a warning on stderr), the font is DejaVu
Sans, so files without the line never reflow.

Line metrics come from the document font (Inter: 1.21 em natural line height, DejaVu Sans: 1.164). A codepoint the
document font lacks is taken from DejaVu Sans, then from Material Icons. Private-use codepoints U+E000..F8FF go to
Material Icons first. `assets/MaterialIcons-codepoints.txt` lists `name codepoint` for its 2193 icons: put the
character itself in the text (U+E88A is "home"). Icons take `[color]` and `[size]` and sit centered on the capitals.
What no font has draws as the first font's missing-glyph box.

Named fonts get pair kerning from GPOS (the `kern` feature). There are no ligatures or contextual alternates.
Pasted text never changes a document's font. SVG export writes `font-family="'NAME', DejaVu Sans, ..."`.

## Rich text

Inside `text`:

| Markup | Effect |
|---|---|
| `[b]..[/b]` | bold |
| `[i]..[/i]` | italic (the regular glyphs slanted) |
| `[m]..[/m]` | monospace (DejaVu Sans Mono; its bold with `[b]`) |
| `[color=#rgb]..[/color]`, `[c=..]..[/c]` | text color |
| `[size=N]..[/size]`, `[s=N]..[/s]` | text size in world units |
| `[left]` `[center]` `[right]` | anywhere in a line: aligns that line |
| `[[` | a literal `[` |

Tags nest in any order. Anything else in brackets is plain text. The in-place editor writes markup with each line
self-contained: its alignment tag first and every tag closed before the newline.

## Limits

Coordinates are 32-bit floats, exact to a sub-pixel within about one million units of the origin. Values are
clamped on load: `w` and `h` to 1 .. 1e7, `size` to 1 .. 2000, arrow `width` to 0.1 .. 200, `lh` to 0.1 .. 100. A
document can hold 524,287 distinct box styles (19 bits of the box's flags index the style table); a box that would need one more
keeps the plain look.
