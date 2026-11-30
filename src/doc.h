// doc.h - diagram document: boxes, curved arrows, groups, selection, undo, text format I/O.
// No GUI or GL dependencies: it compiles and is tested alone, and the windowless modes drive it directly.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

enum : uint32_t {
    F_ALIVE = 1u << 0,
    F_BOLD = 1u << 1,     // box text
    F_LOCKED = 1u << 2,
    F_SELECTED = 1u << 3,
    F_MOVING = 1u << 4,   // box: drawn at pos + live drag offset until the drop applies it
    F_MOVE_P0 = 1u << 4,  // arrow: start point and its handle drawn with the drag offset
    F_MOVE_P1 = 1u << 5,  // arrow: end point and its handle drawn with the drag offset
    F_HEAD0 = 1u << 6,    // arrow: arrowhead at the start
    F_HEAD1 = 1u << 7,    // arrow: arrowhead at the end (the default)
    F_AUTO = 1u << 12,    // arrow: made with the keyboard, never edited by hand: picks its sides again when its boxes move
    F_DASH_PHASE = 1u << 15,  // arrow: a piece of a dashed or dotted chain; bits 16-31 = where in the pattern it starts,
                              // as a fraction of the period. Derived (Doc::fitDashChains), never in files
    F_TRANSIENT = F_SELECTED | F_MOVE_P0 | F_MOVE_P1,
};

// Box text alignment: 2-bit fields in Box::flags, 0 = centered (the default).
constexpr uint32_t ALIGN_SHIFT = 8, VALIGN_SHIFT = 10;
enum : uint32_t { AL_CENTER = 0, AL_LEFT = 1, AL_RIGHT = 2 };  // horizontal
enum : uint32_t { VA_MIDDLE = 0, VA_TOP = 1, VA_BOTTOM = 2 };  // vertical
inline uint32_t boxAlign(uint32_t flags) { return (flags >> ALIGN_SHIFT) & 3; }
inline uint32_t boxVAlign(uint32_t flags) { return (flags >> VALIGN_SHIFT) & 3; }

// Arrow line pattern: a 2-bit field in Arrow::flags (shader literal `>> 13`), 0 = solid.
constexpr uint32_t DASH_SHIFT = 13;
enum : uint32_t { DASH_SOLID = 0, DASH_DASHED = 1, DASH_DOTTED = 2 };
inline uint32_t arrowDash(uint32_t flags) { return (flags >> DASH_SHIFT) & 3; }
// Pattern lengths in line widths, the arrow's own `width` whatever the on-screen thickness setting (render.cpp
// LINE_VS and svg.cpp use the same): a dash and its gap; dots are one width across, this far apart center to center.
// A single arrow stretches the pattern a little so it starts and ends on a dash / a dot. A chain keeps these lengths
// and shifts the pattern so its last piece ends on one.
constexpr float DASH_ON = 3.f, DASH_GAP = 2.f, DOT_STEP = 2.f;

// Box style: the looks that do not fit in the 32-byte Box. Box::flags bits 13..31 index Doc::styles (deduplicated,
// append-only); index 0 is the legacy look, so files without style keys draw exactly as they always did.
constexpr uint32_t STYLE_SHIFT = 13, STYLE_MAX = (1u << (32 - STYLE_SHIFT)) - 1, STYLE_MASK = STYLE_MAX << STYLE_SHIFT;
inline uint32_t boxStyle(uint32_t flags) { return flags >> STYLE_SHIFT; }
enum : uint8_t { FIT_CONTAIN = 0, FIT_COVER = 1, FIT_STRETCH = 2 };  // whole image inside / box filled, cropped / distorted
struct BoxStyle {
    float radius = 0;     // corner radius, world units; drawn clamped to half the shorter side (pill, circle)
    float bw = -1;        // border width, world units, inside the edge; < 0 = automatic (1 screen px, Effi borders knob)
    uint32_t border = 0;  // border color when hasBorder; otherwise the automatic one (darker fill / Settings color)
    float pad = 6;        // text inset from the box edges, world units
    float lh = 0;         // line advance = lh x the largest font size on the line, glyphs centered in it (CSS
                          // line-height); 0 = the font's natural line height
    uint8_t hasBorder = 0;
    uint8_t noWrap = 0;   // 1: lines break only at '\n'
    uint8_t fit = 0;      // image placement: FIT_*
    std::string img;      // image file (PNG, JPG) drawn inside the border under the text; relative to Doc::baseDir
    bool operator==(const BoxStyle&) const = default;
};

// Box and Arrow are copied to GPU storage buffers byte for byte: keep the GLSL structs in render.cpp in sync.
struct Box {
    float x, y, w, h;
    uint32_t fill, textColor;  // RGBA8, red in the low byte
    float fontSize;
    uint32_t flags;
};

struct Arrow {
    float p0x, p0y, c0x, c0y, c1x, c1y, p1x, p1y;  // cubic bezier: start, start handle, end handle, end
    uint32_t color;
    float width;
    uint32_t flags;
    uint32_t trim;                  // line drawn for t in [start, end] so it does not poke through the arrowhead
                                    // tips: unorm16 pair, start in the low bits (GLSL unpackUnorm2x16)
    int32_t from, to;               // attached box index, -1 = free end
    uint32_t fromAnchor, toAnchor;  // attach point inside the box: u in low 16 bits, v in high, 0..65532 = 0..1
};
static_assert(sizeof(Box) == 32 && sizeof(Arrow) == 64, "GPU layout");

struct Rect { float x0, y0, x1, y1; };

constexpr uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255) { return r | g << 8 | b << 16 | a << 24; }
inline float headLength(float width) { return 6.f + 3.f * width; }  // same formula in the head shader
uint32_t packAnchor(float u, float v);
void unpackAnchor(uint32_t a, float& u, float& v);
Rect arrowRect(const Arrow& a);  // conservative: control polygon hull + head margin
inline float trimStart(const Arrow& a) { return float(a.trim & 0xffffu) / 65535.f; }
inline float trimEnd(const Arrow& a) { return float(a.trim >> 16) / 65535.f; }
float arrowLength(const Arrow& a, float t0, float t1);  // curve length between two parameters, world units

// Rich text markup inside box text: [b]..[/b], [i]..[/i] (italic), [m]..[/m] (monospace), [color=#rrggbb]..[/color],
// [size=N]..[/size], and [left] [center] [right] at the start of a line. "[[" is a literal "[". Anything else in
// brackets is plain text.
struct TextTag {
    enum Kind { None, Bold, BoldEnd, Color, ColorEnd, Size, SizeEnd, Left, Center, Right, Literal, Italic, ItalicEnd, Mono, MonoEnd } kind = None;
    uint32_t color = 0;
    float size = 0;
    size_t len = 0;  // bytes the tag occupies
};
TextTag parseTag(const char* p, const char* end);       // p points at '['
float textMaxSize(const std::string& text, float base);  // largest font size the text uses
bool parseHexColor(std::string_view s, uint32_t& c);    // #rgb, #rrggbb, #rrggbbaa (the file format's colors)
std::string hexOf(uint32_t c);                          // #rrggbb, or #rrggbbaa when not opaque

// Box text as the in-place editor sees it: plain text, a style per byte and an alignment per line. parse() reads
// markup the way the renderer does; markup() writes it back with every line self-contained (tags closed before
// each newline, the line's alignment tag first).
struct RichStyle {
    uint32_t color = 0;  // 0 = the box's text color
    float size = 0;      // 0 = the box's font size
    bool bold = false;
    bool italic = false;
    bool mono = false;
    bool operator==(const RichStyle&) const = default;
};
struct RichText {
    std::string text;              // plain text, '\n' between lines
    std::vector<RichStyle> style;  // one per byte of text
    std::vector<uint8_t> align;    // one per line: 0 = the box's alignment, else AL_* + 1
    static RichText parse(const std::string& markup);
    std::string markup() const;
    size_t lineOf(size_t pos) const;  // line index of byte pos
    void insert(size_t pos, const std::string& s, RichStyle st);  // new lines take the alignment of pos's line
    void erase(size_t a, size_t b);
};

// Built-in defaults. The file format assumes these for omitted fields.
constexpr uint32_t DEF_FILL = rgba(0xdc, 0xe9, 0xf9), DEF_TEXT = rgba(0x1a, 0x1a, 0x1a), DEF_LINE = rgba(0x40, 0x40, 0x40);
constexpr float DEF_FONT = 14.f, DEF_WIDTH = 2.f, DEF_W = 160.f, DEF_H = 60.f;

enum : int { T_GPU = 1, T_BOUNDS = 2, T_LAYOUT = 4, T_ALL = 7 };  // what a change affects

struct Style {  // applied to newly created objects
    uint32_t fill = DEF_FILL, textColor = DEF_TEXT, lineColor = DEF_LINE;
    float fontSize = DEF_FONT, lineWidth = DEF_WIDTH;
    bool bold = false;
    uint32_t align = 0;       // box flags: ALIGN/VALIGN fields
    uint32_t heads = F_HEAD1;  // arrow flags: which ends get arrowheads
    uint32_t boxFlags() const { return (bold ? F_BOLD : 0u) | align; }
};

struct ParseStats {
    size_t boxes = 0, arrows = 0, bad = 0, firstBad = 0;
    bool hasFont = false;  // a `doc font=NAME` line was read (load applies it; pasted text does not change the document)
    std::string font;
};
struct MoveSet { std::vector<uint32_t> boxes, arrows; };

// Copied objects (internal clipboard, backups). Arrows refer to boxes by their index in the clip.
struct Clip {
    std::vector<Box> boxes;  // flags hold indices into styles below, not into a document's table
    std::vector<BoxStyle> styles = std::vector<BoxStyle>(1);
    std::vector<std::string> texts;
    std::vector<uint32_t> boxGroup;
    std::vector<Arrow> arrows;
    std::vector<uint32_t> arrowGroup;
    size_t size() const { return boxes.size() + arrows.size(); }
    std::string serialize() const;
};

struct Doc {
    // Objects live in append-only arrays; deleting clears F_ALIVE, so indices stay valid for undo and arrows.
    std::vector<Box> boxes;
    std::vector<std::string> texts;
    std::vector<uint32_t> boxGroup;  // 0 = none
    std::vector<BoxStyle> styles = std::vector<BoxStyle>(1);  // [0] = legacy look; boxes refer to it by flags >> STYLE_SHIFT
    uint64_t styleVersion = 1;                                // bumped when the table changes (the renderer uploads it)
    uint32_t styleId(const BoxStyle& s);                      // index of s, added if new; 0 when the table is full
    std::string font;                                         // canvas font family for this document (`doc font=NAME`:
                                                              // assets/fonts/NAME-Regular.ttf, -Bold.ttf); empty = default
    std::string baseDir;                                      // folder of the file (load, save): image paths start here
    std::string imagePath(const BoxStyle& s) const;           // absolute path of the style's image, empty = none
    const BoxStyle& styleOf(const Box& b) const { uint32_t i = boxStyle(b.flags); return styles[i < styles.size() ? i : 0]; }
    std::vector<Arrow> arrows;
    std::vector<uint32_t> arrowGroup;
    uint32_t nextGroup = 1;
    size_t nBoxes = 0, nArrows = 0;  // alive counts
    Style def;
    bool modified = false;
    uint64_t editVersion = 0;  // bumped by every recorded change, undo and redo (autosave watches it)

    // Change tracking, drained by the renderer.
    std::vector<uint32_t> dirtyBoxes, dirtyArrows, layoutDirty;
    bool allBoxesDirty = true, allArrowsDirty = true, allLayoutDirty = true;
    uint64_t listVersion = 1;  // bumped when anything that affects culling or text layout changes

    // Spatial chunks: bounds of 2^CHUNK_SHIFT consecutive objects, refit lazily. Cheap culling and picking.
    static constexpr uint32_t CHUNK_SHIFT = 8;
    std::vector<Rect> boxChunks, arrowChunks;
    std::vector<float> boxChunkExt, boxChunkFont, arrowChunkExt;  // largest side / font size / curve extent
    std::vector<uint8_t> boxChunkStyled;                          // 1: the chunk holds a box with a style (index != 0)
    void refitChunks();

    // Selection
    size_t nSelBoxes = 0, nSelArrows = 0;
    uint64_t selVersion = 1;
    const std::vector<uint32_t>& selBoxes();
    const std::vector<uint32_t>& selArrows();
    void setSelBox(uint32_t i, bool on);
    void setSelArrow(uint32_t i, bool on);
    void selectWithGroup(bool isArrow, uint32_t i, bool on);
    void expandGroups();  // adds every member of any group touched by the selection
    void clearSelection();
    void selectAll();

    // Mutation. Wrap user actions in beginUndo/endUndo; call saveBox/saveArrow before modifying an object.
    void clear();
    uint32_t addBox(const Box& b, std::string text, uint32_t group = 0);
    uint32_t addArrow(const Arrow& a, uint32_t group = 0);
    void touchBox(uint32_t i, int what);
    void touchArrow(uint32_t i, int what);
    Arrow makeArrow(int fromBox, float fx, float fy, int toBox, float tx, float ty) const;
    void routeArrow(Arrow& a, bool autoA0, bool autoA1, bool autoC0, bool autoC1) const;
    void reattach(Arrow& a);          // attached ends follow their boxes, carrying their handles along (F_AUTO: autoRoute)
    // F_AUTO routing, both ends attached: routeAround the two boxes; F_MOVING boxes count at +(mdx, mdy) (live drag).
    void autoRoute(Arrow& a, float mdx = 0, float mdy = 0);
    // Anchors, points and handles from rect ra to rb: the org-chart sides unless that curve crosses other boxes, then
    // the side pair and bend crossing fewest while short. a.from / a.to (-1 ok: a box not in the doc) are no obstacles.
    void routeAround(Arrow& a, const Rect& ra, const Rect& rb, float mdx = 0, float mdy = 0);
    static void finishArrow(Arrow& a);  // recompute derived fields (trim)
    void setBoxRect(uint32_t i, float x, float y, float w, float h, const std::vector<uint32_t>& attached);
    void arrowsAttachedTo(uint32_t box, std::vector<uint32_t>& out);
    // Chains: arrows of one group that continue each other (the end of one on the start of the next within 0.02
    // units, no arrowhead between them, same width, color and dash) are one line: a connection drawn as straight
    // pieces and arcs. next[i] = the piece after arrow i or -1; first[i] = 0 when another piece leads into i.
    void arrowChains(std::vector<int32_t>& next, std::vector<uint8_t>& first);
    // Nearest alive box above (dir > 0) or below (dir < 0) box i in drawing order that overlaps it; -1 = none.
    int overlapNeighbor(uint32_t i, int dir, bool skipSelected);
    bool anyBoxIn(const Rect& r);  // an alive box overlaps r
    // Box nearest to box `from` in direction (dx, dy), each -1, 0 or 1 (diagonals too); -1 = none in that cone.
    int nearestBoxToward(uint32_t from, int dx, int dy, int exclude = -1);
    // Boxes i and j trade places in the drawing order (contents, texts, groups, arrow attachments). Undo must be open.
    void swapBoxes(uint32_t i, uint32_t j);
    void beginMove(MoveSet& ms, const char* tag, bool coalesce);  // flags selection for shader-side dragging
    void endMove(MoveSet& ms, float dx, float dy);
    void translate(const std::vector<uint32_t>& bs, const std::vector<uint32_t>& as, float dx, float dy);
    void deleteSelected();
    void groupSelected();
    void ungroupSelected();
    void lockSelected(bool lock);
    void placeBoxes(const std::vector<uint32_t>& bs, const std::vector<Rect>& rs);  // in an open undo entry
    void copySelected(Clip& c);
    // Adds the clip's objects moved by dx, dy, inside the caller's undo entry; new indices go to nb, na.
    void paste(const Clip& c, float dx, float dy, std::vector<uint32_t>& nb, std::vector<uint32_t>& na);

    // Picking (world coords)
    int pickBox(float x, float y);
    int pickArrow(float x, float y, float tol);
    void collectInRect(const Rect& r, std::vector<uint32_t>& bs, std::vector<uint32_t>& as);
    template <class F> void forArrowsIn(const Rect& r, F&& f);
    Rect bounds();
    static uint32_t nearestAnchor(const Box& b, float x, float y);
    static void anchorPoint(const Box& b, uint32_t anchor, float& x, float& y);

    // Undo
    void beginUndo(const char* tag, bool coalesce = false);
    void saveBox(uint32_t i);
    void saveArrow(uint32_t i);
    bool endUndo();      // false if nothing changed (no step recorded)
    void discardUndo();  // drop the open entry; only valid when nothing changed since beginUndo
    bool undo();
    bool redo();
    bool canUndo() const { return !undoStack.empty(); }
    bool canRedo() const { return !redoStack.empty(); }
    size_t undoMemory() const { return undoBytes; }
    size_t undoSteps() const { return undoStack.size(); }

    // Text format I/O (see docs/file-format.md): one object per line, key=value pairs.
    std::string serialize(bool selectedOnly);
    // boxIds, when given, gets the file's id of each box in newBoxes order (-1 = none): tools that report by id.
    ParseStats parse(const char* s, size_t n, std::vector<uint32_t>* newBoxes, std::vector<uint32_t>* newArrows,
                     std::vector<int64_t>* boxIds = nullptr);
    bool save(const std::string& path, std::string& err);
    // boxes / boxIds as in parse: the loaded boxes in file order and their file ids
    bool load(const std::string& path, std::string& err, ParseStats* st, std::vector<uint32_t>* boxes = nullptr,
              std::vector<int64_t>* boxIds = nullptr);
    void generate(size_t n);  // stress test grid: n boxes, n arrows

private:
    struct BoxRec { uint32_t i; Box b; uint32_t group; std::string text; };
    struct ArrowRec { uint32_t i; Arrow a; uint32_t group; };
    struct UndoEntry {
        std::vector<BoxRec> boxes;
        std::vector<ArrowRec> arrows;
        uint32_t boxBase = 0, arrowBase = 0;  // objects at or past these indices were created by this entry
        uint32_t boxRec = 0, arrowRec = 0;    // created objects recorded so far
        std::string tag;
        double time = 0;
        size_t bytes = 0;
        uint32_t stamp = 0;
    };
    std::vector<UndoEntry> undoStack, redoStack;
    std::vector<uint32_t> boxStamp, arrowStamp;  // entry stamp that already saved this object
    uint32_t stampCounter = 0;
    bool undoOpen = false, undoReopened = false;
    size_t undoBytes = 0;
    void applyEntry(UndoEntry& e, UndoEntry& inverse);
    void trimUndo();

    std::vector<uint32_t> boxChunkDirty, arrowChunkDirty;
    std::vector<uint8_t> boxChunkFlag, arrowChunkFlag;
    void markChunk(bool isArrow, uint32_t i);

    std::unordered_map<std::string, uint32_t> styleMap;  // style bytes -> index
    bool dashChainsDirty = false;  // a dashed arrow or a group changed: refitChunks runs fitDashChains
    void fitDashChains();          // F_DASH_PHASE and the phase of every piece of a dashed or dotted chain

    std::vector<uint32_t> selBoxCache, selArrowCache;
    uint64_t selCacheVer = 0;
    void refreshSel();
    void killBox(uint32_t i);
    void killArrow(uint32_t i);
};

template <class F> void Doc::forArrowsIn(const Rect& r, F&& f) {
    refitChunks();
    for (size_t c = 0; c < arrowChunks.size(); c++) {
        const Rect& cr = arrowChunks[c];
        if (cr.x0 > r.x1 || cr.x1 < r.x0 || cr.y0 > r.y1 || cr.y1 < r.y0) continue;
        size_t lo = c << CHUNK_SHIFT, hi = std::min(arrows.size(), lo + (size_t(1) << CHUNK_SHIFT));
        for (size_t j = lo; j < hi; j++) {
            if (!(arrows[j].flags & F_ALIVE)) continue;
            Rect a = arrowRect(arrows[j]);
            if (a.x0 > r.x1 || a.x1 < r.x0 || a.y0 > r.y1 || a.y1 < r.y0) continue;
            f(uint32_t(j));
        }
    }
}
