// render.h - GPU renderer for a Doc. Any number of views (split panes) share the document's GPU buffers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "doc.h"

struct View { double cx = 0, cy = 0; double zoom = 1; int w = 1, h = 1; };  // center (world), px per unit, size px

// Everything that changes how a view looks or how much work it costs. Only 4-byte members: compared bytewise.
struct RenderParams {
    // look (theme and display settings)
    uint32_t bg = rgba(255, 255, 255), gridMinor = rgba(236, 236, 236), gridMajor = rgba(219, 219, 219);
    uint32_t sel = rgba(26, 115, 242), selLocked = rgba(235, 115, 26);
    float borderShade = 0.55f;  // box border = fill * shade
    uint32_t borderColor = 0;   // every box border in this color instead; alpha 0 = use borderShade
    int adapt = 0;              // 1: draw document colors with inverted lightness (dark themes); files keep true colors
    int grid = 1;
    int transparent = 0;        // export only: no background, clears to alpha 0 (premultiplied output)
    float gridSize = 10;
    float widthScale = 1;       // multiplies every arrow width
    float minLinePx = 1;        // thinnest arrow on screen
    float textSharpness = 1;    // edge smoothing width factor: < 1 crisper, > 1 softer
    float textWeight = 0;       // > 0 bolder, < 0 thinner
    float textGamma = 1;        // coverage curve: < 1 darker, > 1 lighter
    int subpixel = 0;           // text coverage: 0 grayscale, 1 RGB stripes, 2 BGR stripes
    // cost (efficiency profiles; see settings.cpp QKNOBS)
    float spriteMaxPx = 64;     // boxes up to this size are drawn as one point sprite each
    float arrowPointPx = 2;     // arrows smaller than this are single points
    float textMinPx = 3;        // text smaller than this is not drawn
    float headMinPx = 1.5f;     // arrowheads shorter than this are not drawn
    float curveQuality = 1;     // curve segment count factor
    float aaPx = 1;             // edge smoothing width of lines and arrowheads, px
    float renderScale = 1;      // canvas resolution factor; < 1 renders smaller and scales up
    float cullMargin = 0.5f;    // area culled beyond each view edge, in view sizes; panning inside it is free
    int textSupersample = 1, borders = 1, cache = 1, threads = 8, maxGlyphs = 4000000;
};

struct RenderStats {
    size_t boxes = 0, arrows = 0, heads = 0, glyphs = 0;  // drawn, from the last cull
    size_t quads = 0, sprites = 0, runBoxes = 0, strips = 0, points = 0, runArrows = 0;
    double buildMs = 0, gpuMs = 0;
    bool canvasCached = false;
    uint64_t frames = 0, builds = 0, redraws = 0, blits = 0;  // running counters
};

bool renderInit(std::string& err);
// The canvas font alone, without GL: enough for renderCarets and renderMeasure. renderInit calls it too.
// metricsOnly: glyphs get advances but no atlas image (a process that never draws).
bool renderFontInit(std::string& err, bool metricsOnly = false);
int renderNewView();
void renderUpload(Doc& d);  // once per frame before the views: sends changed objects to the GPU
// Draws view `id` into the window area whose bottom-left corner is (x, y) in framebuffer px (GL convention).
void renderView(Doc& d, int id, const View& v, int x, int y, float dragX, float dragY, const RenderParams& p);
void renderInvalidate();  // forces a new cull in every view
const RenderStats& renderStats(int id);
uint64_t renderUploadBytes();     // running total
std::string renderInfo();         // GPU and GL version
std::string renderDebug(int id);  // renderer internals, one per line
const char* renderFontPath(bool bold);
bool renderScreenshot(const char* path, int x, int y, int w, int h);  // back buffer area, GL convention
bool renderOutOfMemory();
struct Caret { float x, y, h, base; };  // caret before a character, world units from the box corner; y = line top, base = baseline
// Caret stops of box i's text: one per codepoint of its plain text (RichText::text) plus one at the end.
void renderCarets(Doc& d, uint32_t i, std::vector<Caret>& out);
// Size box i's text needs with the box's width, pad, lh and wrap: widest line and all lines, each plus 2 x pad
// (so textW <= w and textH <= h means it fits), and the number of lines after wrapping.
void renderMeasure(Doc& d, uint32_t i, float& textW, float& textH, int& lines);
// Whole-image export: canvas area from (x0, y0), perUnit output px per canvas unit, w x h px, each px averaged over ss x ss samples.
struct ImageSpec { double x0 = 0, y0 = 0, perUnit = 1; int w = 1, h = 1, ss = 1; };
// Straight RGBA8 into out, top row first. Own view and framebuffer: the panes and the window are not touched.
bool renderImage(Doc& d, const ImageSpec& s, const RenderParams& p, std::vector<unsigned char>& out, std::string& err);
