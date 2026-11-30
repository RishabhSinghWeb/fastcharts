# Using fastcharts

- [Command line](#command-line)
- [Mouse and keyboard](#mouse-and-keyboard)
- [Export and measure without a window](#export-and-measure-without-a-window)
- [Backups and crash safety](#backups-and-crash-safety)
- [Speed and quality](#speed-and-quality)
- [Themes, fonts and displays](#themes-fonts-and-displays)
- [Limits](#limits)

## Command line

```bash
./fastchart [file.fchart] [options]
./fastchart -help                # every option
```

Every setting is also a command line flag: one dash or two, the value after a space or `=`. A flag overrides the
saved setting for that run only. Settings > Startup shows the flags that reproduce your current settings, ready to
paste into a launcher script:

```bash
#!/bin/sh
cd /path/to/fastcharts && exec ./fastchart -theme dark -fps 120 "$@"
```

```bash
./fastchart -gpu list            # 1 intel, 2 nvidia ...; -gpu 2 or -gpu nvidia (default: auto = NVIDIA if loaded)
./fastchart -theme list          # 1 light, 2 dark, 3 midnight, 4 tv; -theme 2 or -theme dark
./fastchart -effi list           # efficiency profiles
./fastchart plan.fchart -theme dark -fps 120 -effi Efficiency -rulers 0 -arrow-width 1.5
```

| Option | Meaning |
|---|---|
| `-stress N` | start with a generated grid of N boxes and N arrows (up to 20 million) |
| `-bench` | run the scripted render benchmark and exit; combine with `-stress` |
| `-view x,y,zoom` | camera center in world units and zoom |
| `-size w,h` | window size (otherwise maximized) |
| `-shot out.png` | render one frame of the window to a PNG and exit |
| `-script file` | drive the UI with synthetic input; see [`tests/ui_test.txt`](../tests/ui_test.txt) |
| `-export`, `-export-list`, `-measure` | work without a window, [below](#export-and-measure-without-a-window) |

Environment: `FASTCHART_FONT`, `FASTCHART_FONT_BOLD` (files for the default canvas font), `FASTCHART_FONT_MONO`,
`FASTCHART_NOCACHE`.

With `-gpu auto` on a hybrid-graphics laptop the NVIDIA GPU is used when its driver is loaded. If that GPU gives
no OpenGL context, the program starts again on the default GPU by itself.

## Mouse and keyboard

The toolbar is icons (Material Icons, compiled into the binary). Hover one for its name and shortcut. Icon colors
follow how often a tool is used: select, box, arrow, undo, redo, delete, save and fit each have their own color,
rarely used ones are muted (theme keys `icon.*`).

| Action | How |
|---|---|
| New box | `R` then drag (a click gives the default size), or double-click empty canvas. The tool returns to Select |
| Arrow | `A` then drag from box to box. Each end attaches to the side middle nearest to where you pressed or released (in the middle of a box: picked automatically) while Magnet is on. Returns to Select |
| Edit text | double-click a box, or `Enter` / `F2`: you type in the box itself and see the final look. Enter = done, Shift+Enter or Ctrl+Enter = new line, Esc = cancel. Click, drag and double-click in the box place the caret, select, select a word; arrows, Home/End, Ctrl+arrows, Ctrl+A/C/X/V and Ctrl+Z/Y work inside the text |
| Part of the text | select it, then B (Ctrl+B), Color or Size in the bar above the box; Left / Center / Right for the lines the selection touches. With nothing selected they apply to what you type next |
| Text alignment | toolbar L C R and Top Mid Bot (whole box) |
| Text size | toolbar Size: type, mouse wheel over it (Shift = x10), or the list |
| Select | click; Ctrl/Shift+click adds or removes; drag on empty canvas selects objects fully inside (Ctrl+drag adds); Ctrl+A all (with exactly one box selected, Ctrl+A / Ctrl+Shift+A make arrows instead) |
| Move | drag a selection; arrow keys nudge (Shift = 10x). Alt while dragging = no snapping |
| Snapping | Snap (grid, `G`), Align (edges and centers snap to boxes in view, with guides), Magnet (arrow ends attach; Shift = any point of the edge) |
| Resize | drag a handle of a single selected box |
| Curve | select one arrow: drag its end squares (filled = attached) or its handle circles |
| Arrowheads | right-click near an end of a selected arrow, or the start / end head buttons in the toolbar |
| Box colors | Settings > View: Box background (every box that still has the default background, and new ones; undoable), Box border (all boxes; automatic = a darker fill). Grey "(default: ...)" notes show every setting's default |
| Arrow width | toolbar width field: the selection, or new arrows when nothing is selected. Settings > View > Arrow width (`-line-width`): every arrow and new ones (undoable). Arrow thickness on screen (`-arrow-width`): display only |
| Arrange | toolbar Arrange: align edges and centers, distribute, same size (2 or more boxes) |
| Stacking | PageUp / PageDown: the selected boxes go above / below the nearest box they overlap |
| Group / ungroup | Ctrl+G / Ctrl+Shift+G. Clicking a member selects the group |
| Lock | Ctrl+Shift+L toggles. Locked objects cannot be moved, resized, edited or deleted |
| Colors | the swatches open a picker: Up/Down change R, G or B (Shift = 10), Left/Right go to the next field, Enter closes |
| View | wheel scrolls, Shift+wheel sideways, Ctrl+wheel or touchpad pinch zooms; middle or right drag, Shift+drag or Space+drag pans |
| Zoom | slider at the bottom right of each view (left = all out, middle = 100%, right = all in); Ctrl+0, Ctrl+=, Ctrl+-; `F` fits. The scale bar at the bottom left shows a length in world units (1 unit = 1 screen px at 100%) |
| Split view | Split button or Ctrl+\\: one view, side by side, or stacked. Same document, separate cameras |
| Find | Ctrl+F; Enter / F3 next, Shift+F3 previous |
| Edit | Ctrl+Z / Ctrl+Y, Ctrl+A, Ctrl+C/X/V, Ctrl+D duplicate, Delete |
| Files | New (toolbar), Ctrl+O (the arrow next to it lists recent files), Ctrl+S, Ctrl+Shift+S, drop a file on the window |
| Export | the Export button opens the Export image window: format PNG / JPG / BMP / TGA / SVG (a typed extension wins), area (whole diagram plus a 5% margin, or the visible view), scale 1x / 2x / 4x, antialiasing Off / 2x2 / 4x4 samples per px, JPG quality, PNG compression, background (canvas color, white, custom, transparent for PNG and TGA), grid on or off. The window shows the size in px before you save. Images over 1000 Mpx are refused |
| Window | no title bar: minimize, maximize and close sit at the end of the first toolbar line; drag the file name to move the window; F11 = full screen |
| Windows | Stats (fps, work per second, frame cap), Effi (quality against speed), Settings, Help (F1) |
| Info | button at the bottom left: frames, document, each view's renderer internals, quality, memory, backups, messages |

### Building a diagram with the keyboard only

While typing in a box, or with one box selected:

- Ctrl+N = a new box to the right; typing continues there.
- Ctrl+L = a child below, with an arrow from this box.
- Ctrl+E = a sibling beside it, with an arrow from its parent (or from this box).

The arrow keys then move the new arrow's tail to another box; Enter or typing makes it, Esc cancels.

- Ctrl+arrows: focus the nearest box in that direction (two arrow keys together for diagonals); Enter edits it.
- Ctrl+A on one box: an arrow from it; the arrow keys pick its head, Enter makes it. Ctrl+Shift+A (also while
  typing): the same with the arrow pointing into this box.

Arrows made this way keep routing themselves as their boxes move: side by side they go from the right side to the
left side, one above the other from bottom to top, and they bend around boxes in the way. This happens live while
dragging and also after saving and loading, until you drag one of the arrow's handles. The preview while picking
shows that route.

### Copy and paste

Pasting text in the [file format](file-format.md) adds those objects at the mouse. Any other text becomes a new
box. Copies of more than 20000 objects stay inside the program; the system clipboard gets a one-line note instead of
the text.

## Export and measure without a window

```bash
./fastchart in.fchart -export out.png             # PNG, JPG or SVG by extension (also .bmp .tga; none = .png)
./fastchart in.fchart -export out.png -export-scale 2 -export-region 0,0,1200,800 -export-bg transparent
./fastchart in.fchart -export-list tiles.txt      # many files from one process: each line `out.png scale [x y w h]`
./fastchart in.fchart -measure                    # text sizes, no OpenGL
```

| Flag | Default | Meaning |
|---|---|---|
| `-export PATH` | | one image. Prints `wrote PATH WxH` |
| `-export-scale S` | 1 | output px per world unit, any number 0.02 .. 8 |
| `-export-region x,y,w,h` | whole diagram | world rectangle; the image is `w*S` x `h*S` px |
| `-export-margin N` | 5% of each side | world units around the whole diagram (no effect with a region) |
| `-export-bg C` | `#ffffff` | `#rrggbb` or `transparent` (PNG, TGA, SVG; JPG and BMP get white) |
| `-export-list FILE` | | one export per line: `out.png scale [x y w h]`, `#` comments; the path may contain spaces; without a region the whole diagram plus the margin. Paths are relative to the current folder. `-export-bg` and `-export-margin` apply to every line |
| `-measure` | | one line per box that has text, tab separated: `id x y w h textW textH lines` |

- Exit code 0 = everything written, 1 = any error (message on stderr; the other files are still written). Standard
  output holds only the `wrote` lines or the table, so the modes can run in scripts and loops.
- Nothing of the user's is read or written: no settings, profiles, themes, backups or recent list. The look is the
  built-in light one (borders = a darker fill) at the High quality knobs, 4 x 4 samples per px, never the grid.
  Other flags of the same command line still apply for that run (`-gpu intel`, `-arrow-width 1.5`,
  `-box-border '#888888'`).
- No window appears. It needs OpenGL 4.3 but no display: without X or Wayland it falls back to SDL's offscreen
  driver.
- Small text: a box's text is drawn while its largest font size x scale is at least 2 px; below that the box draws
  without text. Arrowheads under 1 px are dropped and arrows under 1 px become dots.
- The same file and flags always give the same pixels.
- SVG keeps boxes, arrows and heads as vector shapes and the text as text, in the document's font; it is sharp at any
  zoom and much smaller than a PNG of the same diagram.
- `-measure`: `id` is the box's id in the file (a box without one: minus its position among the boxes, from 1).
  `textW` / `textH` are the widest line and all lines, each plus twice the box's `pad`, laid out with the box's
  current `w`, `pad`, `lh`, `wrap` and font: the text fits when `textW <= w` and `textH <= h`. `lines` counts lines
  after wrapping. It loads only the font (about 15 ms), so a layout tool can call it in a loop.

## Backups and crash safety

- Backups: every 5 minutes while the document changes, into `~/.local/share/fastchart/backups/` as
  `<name>_<YYYY-MM-DD_HH-MM-SS>.fchart`. Kept per name: the newest 10, plus the newest of each of the 10 hours before
  them (Settings > Files). One is also written when the program is told to quit (session end, Ctrl+C in the
  terminal).
- A crash or a lost X connection writes `<name>_<start time>_crash.fchart` there; these are never pruned.
- X protocol errors are logged instead of ending the process. Closing the terminal it was started from keeps it
  open.
- A paste that would exhaust memory is refused with a message. Running out of GPU memory stops drawing, not the
  program.

## Speed and quality

Frames are drawn only when something changes. The frame rate is capped at 60 by default (`-fps`, Stats window).

The Effi window holds the knobs that trade quality for speed: text and arrowhead size limits, curve smoothness,
render resolution, supersampling, borders, culling margin, threads. Built-in profiles: High quality, Everyday
(default), Efficiency, Max performance. "Save as new" makes custom ones (`~/.config/fastchart/profiles.conf`).

Auto quality lowers the knobs toward their fast values while frames are slower than the target and you are panning
or dragging, then redraws at full quality a quarter of a second after you stop.

## Themes, fonts and displays

- Themes: `themes/common.theme` has every key; `light`, `dark`, `midnight` and `tv` override some. The folder is
  looked for next to the binary, then in the current directory, then in `~/.config/fastchart/themes`. Theme files
  reload as soon as they are saved.
- Dark themes draw diagram colors with inverted lightness (files keep the real colors); Settings > View turns that
  off.
- UI size: automatic from the desktop's `Xft.dpi`, or set in Settings > Display and remembered per display. 100% zoom
  follows the UI size, so a diagram has the same physical size on a laptop panel and on a 4K screen.
- UI font, size, oversampling and brightness; canvas text sharpness, weight, gamma and RGB/BGR subpixel rendering
  are settings.
- `-video wayland` runs natively on Wayland (sharp with fractional scaling). Touchpad pinch needs the default
  `x11` driver for now.

## Limits

Linux only (tested on Debian 13). The text editor does not place an input-method candidate window (composed input still arrives). Glyphs
missing from the document font, DejaVu Sans and Material Icons draw as boxes. Backups of two documents with the same
file name share one rotation. Pinch zoom is not available with `-video wayland`.
