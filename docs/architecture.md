# Architecture

How the program is put together, and why a document of a million boxes and a million arrows stays interactive.
File and function names refer to `src/`.

## Modules

| File | What it holds | Depends on |
|---|---|---|
| `doc.h/.cpp` | the document: boxes, arrows, groups, selection, undo, spatial chunks, picking, the file format, the rich text model, the clipboard format | nothing (no GUI, no OpenGL) |
| `render.h/.cpp` | the GPU renderer: uploads, culling, level of detail, text, shaders, the offscreen image path | `doc.h`, OpenGL |
| `settings.h/.cpp` | the settings registry, efficiency profiles, the quality controller | `render.h` |
| `theme.h/.cpp` | themes from `themes/*.theme`, reloaded when a file changes (inotify) | Dear ImGui |
| `platform.h/.cpp` | GPU selection, X error handling, touchpad pinch (XInput 2.4), DPI, paths, memory readout, the window icon | SDL2, X11, Xi |
| `backup.h/.cpp` | rotating backups, emergency save on a fatal signal | `app.h` |
| `canvas.cpp` | panes and coordinates, mouse and keyboard on the canvas, snapping, guides, rulers | `app.h` |
| `ui.cpp` | toolbar, the in-place text editor, status bar, the Stats / Effi / Settings / Find / Help windows | `app.h` |
| `main.cpp` | command line, window, frame loop, files, the script driver, the benchmark, the windowless modes | `app.h` |
| `export.h/.cpp`, `svg.cpp` | image layout and writers (PNG, JPG, BMP, TGA), the SVG writer | `render.h` |

`doc.cpp` compiles and is tested on its own (`make test`), which keeps the model usable from a command line tool
without a window.

## The document is the GPU buffer

```cpp
struct Box {                       // 32 bytes
    float x, y, w, h;
    uint32_t fill, textColor;      // RGBA8
    float fontSize;
    uint32_t flags;                // alive, bold, locked, selected, moving, alignment, style index
};

struct Arrow {                     // 64 bytes
    float p0x, p0y, c0x, c0y, c1x, c1y, p1x, p1y;   // cubic Bezier
    uint32_t color;
    float width;
    uint32_t flags;                // alive, locked, selected, moving ends, heads, dash pattern
    uint32_t trim;                 // where the line stops inside each arrowhead
    int32_t from, to;              // attached boxes, -1 = free end
    uint32_t fromAnchor, toAnchor; // attach point inside the box
};
static_assert(sizeof(Box) == 32 && sizeof(Arrow) == 64, "GPU layout");
```

These two arrays are copied byte for byte into two shader storage buffers, and the GLSL declares the same structs.
There is no second representation to build or keep in sync: one million boxes and one million arrows are 96 MB,
sent once when a file is loaded. After that a moved or selected box costs 32 bytes.

Everything that does not fit a fixed-size record lives beside it. Text is a separate array of strings. Corner
radius, border, padding, line height, wrapping and images are a `BoxStyle` in a deduplicated table, and 19 bits of
`Box::flags` index it. Index 0 is the plain look, so a document without style keys never reads the table.

Objects are append-only. Deleting clears the alive bit and nothing moves, so an index is stable for the life of
the document. Undo records, arrow attachments, chunk membership, the text layout cache and the GPU buffers all use
that index, and it is also the drawing order. The price is that a deleted object keeps its slot until the document
is saved and opened again: only live objects are written to a file.

### One funnel for changes

Every modification ends in `touchBox(i, what)` or `touchArrow(i, what)`. It draws nothing. It queues:

- `T_GPU`: the index goes to a dirty list, drained by the next upload;
- `T_BOUNDS`: the object's chunk is flagged for a lazy refit and the document's `listVersion` is bumped, which
  tells every view that its draw lists may be stale;
- `T_LAYOUT`: the box's cached text layout is dropped.

When a dirty list passes a quarter of the array it is abandoned and the whole array is sent instead.

### Chunks

Every 256 consecutive objects form a chunk with a bounding rectangle, the largest box side and the largest font
size in it. Bounds are recomputed only for flagged chunks, and only when someone needs them (a rebuild, picking, the
start of a drag). One million boxes and one million arrows are 7,814 rectangles. Culling and picking test those
first: one failed test skips 256 objects.

### Undo

`beginUndo`, then `saveBox` / `saveArrow` before each object is modified, then `endUndo`. An entry stores the old
bytes of each object once, however often it is touched, and the index from which objects were created. Applying an
entry writes the stored bytes back and collects the current ones into the inverse entry, which becomes the redo
step. The history is limited by memory (512 MB), not by a step count.

## A frame

The main loop blocks in `SDL_WaitEvent`. It wakes for input and for a few timers (a status message expiring, a
backup that is due, the full-quality redraw after auto quality lowered it). An idle window draws nothing.

When a frame does run:

1. Input handlers run and call `touchBox` / `touchArrow`.
2. The quality controller picks a level from the cost of the last frame.
3. `renderUpload` drains the dirty lists: it sorts the indices, merges those within 64 of each other into runs, and
   issues one `glBufferSubData` per run.
4. `renderView` runs for each pane. It rebuilds its draw lists only if something forces that (below), otherwise it
   draws the last lists again. If nothing at all changed in the canvas, it copies the pane's cached framebuffer.
5. Dear ImGui draws the interface over it.

A change is on screen in the frame in which it was made.

### When draw lists are rebuilt

A view keeps its lists until one of these happens: the document's `listVersion` changed; the view left its cull
rectangle (the visible area plus half a view on every side); the zoom changed by more than 25%; a drag drifted past
a quarter of the view; a quality knob that affects culling changed. So a pan of up to half a view, a small zoom
step or a short drag do no per-object work on the CPU.

### Culling and level of detail

For each chunk inside the cull rectangle:

- If every box in it is at most 64 px on screen and its text is too small to read, the whole chunk becomes one
  index range of point sprites. Neighbouring ranges merge and `glMultiDrawArrays` draws them. Arrows under 2 px get
  the same treatment as points.
- Otherwise each object picks its form by on-screen size: a box is a quad or a sprite; an arrow is a point, or a
  triangle strip of 2^k segments where k comes from the curve's on-screen bend (1 to 64 segments, to within 0.2 px),
  sorted into buckets so each bucket is one instanced draw; arrowheads appear at 1.5 px; text at 3 px.

With more than 256 chunks in reach the scan runs on up to 8 threads over contiguous chunk ranges, and the results
are appended in order, so drawing order stays index order. The threads are started per rebuild, not kept in a
pool: rebuilds are rare (see above) and a rebuild that needs threads takes milliseconds.

Draw lists hold 4-byte indices into the document buffers. For quads, lines and glyphs the vertex shader fetches the
object from the storage buffer by that index: `BOX_VS` reads `boxes[i]`, and the line shader evaluates the Bezier
itself and widens it into a strip. Sprites and arrow points, the case of the million-object view, bind the same
buffer as a vertex attribute array instead, because a storage buffer read per vertex measured four times slower on
Intel graphics. The number of draw calls depends on which kinds of primitive are in view (one instanced draw per
kind and per strip bucket), not on the object count: a view without styled boxes is at most 22.

The thresholds are the "Everyday" profile; the Effi window exposes them.

### Dragging

Starting a drag sets a "moving" bit on the selected boxes and on the attached ends of their arrows. From then on
each mouse move changes one uniform: every shader adds the drag offset to objects that carry the bit. The data
moves once, on release, as one undo step. Dragging 100,000 boxes costs the same per frame as dragging one.

Arrows made with the keyboard are the exception: they re-route around obstacles on every mouse move.

## Text

A box's text is laid out once per text change, in world units relative to the box's corner, into a pool shared by
all views. Panning, zooming, moving and dragging never lay text out again; a keystroke lays out one box. The layout
function is the single source for drawing, for the editor's caret positions, for `-measure` and for SVG export.

Glyphs are rasterized on first use as signed distance fields (40 px em) into one atlas with mipmaps. A glyph on
screen is a 16-byte instance, and the fragment shader turns distance into coverage, so text is sharp at any zoom
from one texture. Options: 2 x 2 supersampling, and RGB or BGR subpixel coverage through dual-source blending. The
atlas is 2048 px wide and doubles in height up to 16384; glyphs first met after that draw blank. A document can use
4095 distinct combinations of rich text color, size and slant.

A codepoint is taken from the document's font, then DejaVu Sans, then Material Icons; monospace runs use DejaVu
Sans Mono. All faces share the atlas. Named fonts get pair kerning read from the font's GPOS table. Italic is a
shear of the glyph quad in the vertex shader.

## Styled boxes and images

Rounded corners and borders are a rounded-box distance evaluated in the fragment shader, with half a pixel of
coverage on each side of the edge at any zoom. The border is the same distance moved inward, so it follows the
radius.

When a chunk in reach holds a styled box, the view draws all boxes as quads in index order, without sprites: the
sprite shader knows no styles, and translucent fills need painter's order. Opaque boxes still hide earlier text
through the depth buffer. A translucent box cannot, so the draw is cut into segments (boxes, glyphs, boxes, glyphs)
where text of earlier boxes is waiting under it. Documents without styles never take this path, which is why the
stress benchmark measures the sprite path only.

Images are decoded when a box showing one first comes into view, premultiplied, mipmapped and drawn one per draw
call, between the box and its text.

## Arrows

An arrow is one cubic Bezier. `Arrow::trim` stores, as two 16-bit fractions, where the visible line starts and
stops so that it ends inside the arrowhead and not at its tip.

Dashes and dots are a variant of the line shader. It integrates the curve length from the trimmed start to each
vertex with 8-point Gauss-Legendre quadrature, so the pattern does not shift when the level of detail changes the
segment count. Pattern lengths derive from the arrow's own width and therefore zoom with the drawing.

A connection with right-angle bends is written as a chain: straight pieces and quarter arcs in one group. Strips
end in a hard cut across the tangent at the exact end point, so two pieces that share a point and a tangent tile
without a gap or a double-covered pixel, also when translucent. The dash phase is carried through the chain.
`tests/chain_seam.py` renders a translucent chain and checks that the joints are invisible.

Keyboard-made arrows route themselves (`Doc::routeAround`): the org-chart sides if that curve is clear, otherwise
the best of 4 x 4 side pairs and two bend directions, scored by length and by how much of the curve lies inside
other boxes.

## Auto quality

Each frame's cost is the larger of CPU frame time and GPU time (a timer query). While the user pans, zooms or drags
and the cost is over budget, the controller moves the quality knobs toward their fast values: smaller text and
arrowheads are dropped earlier, curves get fewer segments, the canvas renders at a lower resolution. A quarter of a
second after input stops the frame is redrawn at full quality.

## Export

`renderImage` has its own view and never touches the window. It renders tiles of at most 2048 samples per side into
a private framebuffer and box-averages `n x n` samples per output pixel on premultiplied values. The windowless
modes (`-export`, `-export-list`) create a hidden context, read no settings and always produce the same pixels for
the same file and flags.

SVG export writes boxes, arrows and heads as shapes in the renderer's colors, a chain as one path, images as
embedded data URIs, and text as text positioned line by line from the renderer's own layout.

## Backups and crashes

A backup calls `fork()`. The child owns a copy-on-write snapshot of the whole process, serializes the document to a
file and exits; the parent keeps running, so backing up a 158 MB document does not pause editing. Rotation keeps
the newest ten, plus one per hour for the ten hours before those.

Fatal signals and a lost X connection write an emergency copy before the process ends. The handler forks, and the
child saves the document. That is not async-signal-safe, and after a crash the document may be damaged, so the
child is treated as disposable: it has a 120 s alarm and the parent kills it after the same time. X protocol errors
are logged and ignored.

## The benchmark

`-bench` runs five phases on the current document: the whole document in view while panning inside the cull margin,
the same with a full rebuild forced every frame, then panning at zoom 5%, 40% and 200%. Each phase prints the mean
and the worst of 300 frames, the GPU time from timer queries, the time of the last list build, and what was drawn.
Vertical sync, the frame cap and auto quality are off during the run.

## Settings

A setting is one field in `Settings` and one line in the registry. That line makes it a command line flag, a key in
`settings.conf`, a line in `-help`, and gives the Settings window its "(default: ...)" note. Quality knobs work the
same way: one row in `QKNOBS` puts a knob into the Effi window, the profiles file and the auto quality controller.

## Tests

| Command | What runs |
|---|---|
| `make test` | `tests/doc_test.cpp`: the document model alone under AddressSanitizer and UBSan: byte-exact save and load round trips, parsing of hand-written input, undo and redo, locking, copy and paste, rich text, drawing order, self-routing arrows, style keys, images, fonts, dash patterns, chains |
| `make uitest` | `tests/ui_test.txt` drives the real window with synthetic mouse and keyboard events through the same input paths as a user; the document is dumped after each step and compared with `tests/ui_test.expected` |
| | `tests/backup_test.sh`: backup rotation and pruning |
| | `tests/headless_test.sh`: every windowless mode, exit codes, SVG content, fonts, and that no file appears in the user's config or data folders |
| `tests/chain_seam.py` | by hand (needs Pillow): pixel check of chain joints |

Tests run with their own `XDG_CONFIG_HOME` and `XDG_DATA_HOME`, so they neither read nor change the settings of the
person running them.
