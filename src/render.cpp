// render.cpp - Doc objects live in GPU buffers, uploaded incrementally from the Doc's dirty lists.
// Each view (split pane) culls the document for its viewport plus a margin and reuses those draw lists until it
// leaves the margin, the zoom changes by 25%, its parameters change or the document changes, so panning costs
// almost no CPU. Level of detail:
//  - boxes up to ~64 px are point sprites (one vertex, shaped in the fragment shader); bigger boxes are quads
//  - arrows under 2 px are single points; others are strips tessellated in the vertex shader with a segment
//    count from their on-screen curvature
//  - spatial chunks whose objects are all sprite/point sized are drawn as whole index ranges, with no
//    per-object CPU work at all (the zoomed-out view of millions of objects)
//  - text uses a signed distance field atlas, laid out only for boxes whose text is big enough to read
// Sprites and points read their object through vertex attributes; shader storage reads per vertex were 4x
// slower on Intel. While nothing on a view changes (UI only), a cached copy is shown instead of a redraw.
// RenderParams carries every quality/cost knob, so the app can trade quality for speed per frame.
#include "render.h"

#include <epoxy/gl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"
#pragma GCC diagnostic pop

namespace {

// ---------------------------------------------------------------- shaders

// Flag bits used below (doc.h): 1 alive, 4 locked, 8 selected, 16 moving / start moving, 32 end moving.
const char* VS_HEAD = R"(#version 430 core
struct Box { vec2 pos; vec2 size; uint fill; uint textColor; float fontSize; uint flags; };
struct Arrow { vec2 p0; vec2 c0; vec2 c1; vec2 p1; uint color; float width; uint flags; uint trim;
               int from_; int to_; uint fa; uint ta; };
layout(std430, binding = 0) readonly buffer BoxBuf { Box boxes[]; };
layout(std430, binding = 1) readonly buffer ArrowBuf { Arrow arrows[]; };
uniform vec2 uCam;
uniform float uZoom;
uniform vec2 uHalf;
uniform vec2 uDrag;
uniform vec3 uSel;
uniform vec3 uSelLocked;
uniform int uAdapt;
vec2 toPx(vec2 w) { return (w - uCam) * uZoom; }
vec4 toClip(vec2 px, float z) { return vec4(px.x / uHalf.x, -px.y / uHalf.y, z, 1.0); }
// later boxes on top; their text is depth-tested against the boxes in front of it
float boxDepth(uint i) { return 1.0 - float(min(i + 1u, 8388607u)) * (1.0 / 8388608.0); }
vec2 corner() { return vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)); }
// exact HSL lightness inversion (hue and saturation kept): light diagrams on a dark canvas
vec3 adapt(vec3 c) { return uAdapt != 0 ? c + (1.0 - max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b))) : c; }
vec3 selColor(uint flags) { return (flags & 4u) != 0u ? uSelLocked : uSel; }
)";

const char* FS_HEAD = R"(#version 430 core
layout(location = 0, index = 0) out vec4 o;
// p, h: px from the box center and half size; premultiplied fill with a border of width bw inside the edge
vec4 shadeBox(vec2 p, vec2 h, vec3 fill, vec3 border, float bw) {
    vec2 q = abs(p) - h;
    float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
    float cov = clamp(0.5 - sd, 0.0, 1.0);
    float inner = clamp(0.5 - (sd + bw), 0.0, 1.0);
    return vec4(mix(border, fill, inner) * cov, cov);
}
)";

// Box fill, border and selection: a selected box shows its border in the selection color, so the visible edge
// stays the real edge (snapping to the grid lines up).
const char* BOX_COMMON = R"(
uniform float uShade;
uniform vec4 uBorderCol;
uniform int uBorders;
void boxLook(uint fillRgba, uint flags, vec2 h, out vec3 fill, out vec3 border, out float bw) {
    vec3 f = unpackUnorm4x8(fillRgba).rgb;
    bool sel = (flags & 8u) != 0u;
    fill = adapt(f);
    border = sel ? selColor(flags) : adapt(uBorderCol.a > 0.0 ? uBorderCol.rgb : f * uShade);
    bw = uBorders != 0 ? min(max(uZoom, 1.0), min(h.x, h.y)) : 0.0;
    if (sel) bw = min(max(bw, 2.0), min(h.x, h.y));
}
)";

// Quads also draw styled boxes (flags >> 13 = index into the style buffer, 0 = legacy): fill alpha, corner radius,
// border color and width in world units. For index 0 the math below is the legacy math with alpha 1 and radius 0.
const char* BOX_VS = R"(
layout(location = 0) in uint aIdx;
struct BStyle { float radius; float bw; uint border; uint flags; };  // flags: 1 = border color set
layout(std430, binding = 4) readonly buffer BStyleBuf { BStyle bstyles[]; };
out vec2 vP;
flat out vec2 vH;
flat out vec4 vFill;    // premultiplied
flat out vec4 vBorder;  // premultiplied
flat out vec2 vBR;      // border width and corner radius, px
void main() {
    Box b = boxes[aIdx];
    vec2 pos = b.pos;
    if ((b.flags & 16u) != 0u) pos += uDrag;
    vec2 h = max(b.size * 0.5 * uZoom, vec2(0.5));  // never thinner than 1 px, so every box stays visible
    vec3 fill, border;
    float bw, fa = 1.0, ba = 1.0, rad = 0.0;
    boxLook(b.fill, b.flags, h, fill, border, bw);
    uint si = b.flags >> 13;
    if (si != 0u) {
        BStyle s = bstyles[si];
        float m = min(h.x, h.y);
        fa = unpackUnorm4x8(b.fill).a;
        ba = fa;  // the automatic border fades with its fill
        rad = min(s.radius * uZoom, m);
        if (s.bw >= 0.0) bw = min(s.bw * uZoom, m);  // world units; design borders ignore the Effi borders knob
        if ((s.flags & 1u) != 0u) {
            vec4 c = unpackUnorm4x8(s.border);
            border = adapt(c.rgb), ba = c.a;
        }
        if ((b.flags & 8u) != 0u) border = selColor(b.flags), ba = 1.0, bw = min(max(bw, 2.0), m);
        if (fa == 0.0 && (bw == 0.0 || ba == 0.0)) {  // text only: nothing to rasterize
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }
    vFill = vec4(fill * fa, fa);
    vBorder = vec4(border * ba, ba);
    vBR = vec2(bw, rad);
    vP = (corner() * 2.0 - 1.0) * (h + 1.0);
    vH = h;
    gl_Position = toClip(toPx(pos + b.size * 0.5) + vP, boxDepth(aIdx));
}
)";

const char* BOX_FS = R"(
in vec2 vP;
flat in vec2 vH;
flat in vec4 vFill;
flat in vec4 vBorder;
flat in vec2 vBR;
void main() {
    float r = vBR.y;  // rounded box distance; r = 0 is shadeBox() exactly
    vec2 q = abs(vP) - vH + r;
    float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
    float cov = clamp(0.5 - sd, 0.0, 1.0);
    float inner = clamp(0.5 - (sd + vBR.x), 0.0, 1.0);
    float a = (vBorder.a + (vFill.a - vBorder.a) * inner) * cov;
    if (a < 0.004) discard;
    o = vec4(mix(vBorder.rgb, vFill.rgb, inner) * cov, a);
}
)";

const char* SPRITE_VS = R"(
layout(location = 0) in vec4 aRect;   // x, y, w, h
layout(location = 1) in uvec4 aData;  // fill, text color, font size bits, flags
flat out vec2 vH;
flat out vec3 vFill;
flat out vec3 vBorder;
flat out float vBW;
flat out float vSize;
void main() {
    uint flags = aData.w;
    gl_PointSize = 1.0;
    if ((flags & 1u) == 0u) {  // deleted
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec2 pos = aRect.xy;
    if ((flags & 16u) != 0u) pos += uDrag;
    vec2 h = max(aRect.zw * 0.5 * uZoom, vec2(0.5));
    boxLook(aData.x, flags, h, vFill, vBorder, vBW);
    vH = h;
    vSize = max(aRect.z, aRect.w) * uZoom < 1.0 ? 1.0 : 2.0 * max(h.x, h.y) + 1.0;
    gl_PointSize = vSize;
    gl_Position = toClip(toPx(pos + aRect.zw * 0.5), boxDepth(uint(gl_VertexID)));
}
)";

const char* SPRITE_FS = R"(
flat in vec2 vH;
flat in vec3 vFill;
flat in vec3 vBorder;
flat in float vBW;
flat in float vSize;
void main() {
    vec4 c = shadeBox((gl_PointCoord - 0.5) * vSize, vH, vFill, vBorder, vBW);
    if (c.a < 0.004) discard;
    o = c;
}
)";

// A box's image (BoxStyle::img): one draw per image box, over its fill and inside its border and radius.
const char* IMAGE_VS = R"(
struct BStyle { float radius; float bw; uint border; uint flags; };
layout(std430, binding = 4) readonly buffer BStyleBuf { BStyle bstyles[]; };
uniform uint uBox;
uniform vec4 uImg;  // image width and height in texels, fit (0 contain, 1 cover, 2 stretch), 1 = file missing
uniform int uBorders;
out vec2 vP;        // px from the box center
flat out vec2 vH;   // half size of the area inside the border, px
flat out float vR;  // its corner radius, px
flat out float vHatch;  // placeholder stripe spacing, px
out vec2 vUV;
void main() {
    Box b = boxes[uBox];
    vHatch = max(8.0 * uZoom, 6.0);
    vec2 pos = b.pos;
    if ((b.flags & 16u) != 0u) pos += uDrag;
    vec2 h = max(b.size * 0.5 * uZoom, vec2(0.5));
    float m = min(h.x, h.y);
    BStyle s = bstyles[b.flags >> 13];
    float bw = uBorders != 0 && (b.fill >> 24) != 0u ? min(max(uZoom, 1.0), m) : 0.0;  // the automatic border, as BOX_VS
    if (s.bw >= 0.0) bw = min(s.bw * uZoom, m);
    if ((b.flags & 8u) != 0u) bw = min(max(bw, 2.0), m);  // the selection border stays visible
    vec2 hi = max(h - bw, vec2(0.0));
    vR = max(min(s.radius * uZoom, m) - bw, 0.0);
    vH = hi;
    vP = (corner() * 2.0 - 1.0) * (hi + 1.0);
    vec2 draw = 2.0 * hi;  // size the whole image takes, px
    if (uImg.z < 1.5) {
        vec2 sc = draw / uImg.xy;
        draw = uImg.xy * (uImg.z < 0.5 ? min(sc.x, sc.y) : max(sc.x, sc.y));
    }
    vUV = vP / max(draw, vec2(1e-6)) + 0.5;
    gl_Position = toClip(toPx(pos + b.size * 0.5) + vP, boxDepth(uBox));
}
)";

const char* IMAGE_FS = R"(
uniform sampler2D uTex;
uniform vec4 uImg;
in vec2 vP;
flat in vec2 vH;
flat in float vR;
flat in float vHatch;
in vec2 vUV;
void main() {
    vec2 q = abs(vP) - vH + vR;
    float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - vR;
    float cov = clamp(0.5 - sd, 0.0, 1.0);
    vec4 c;
    if (uImg.w > 0.5) {  // missing file: light diagonal hatch; the path is drawn as text over it
        float stripe = abs(fract((vP.x + vP.y) / vHatch) - 0.5) * vHatch;  // px to the nearest stripe center
        c = vec4(mix(vec3(0.80, 0.83, 0.88), vec3(0.94, 0.95, 0.97), clamp(stripe - vHatch * 0.12 + 0.5, 0.0, 1.0)), 1.0);
    } else {
        vec2 e = (0.5 - abs(vUV - 0.5)) / max(fwidth(vUV), vec2(1e-6));  // px inside the image's own edge (contain)
        cov *= clamp(min(e.x, e.y) + 0.5, 0.0, 1.0);
        c = texture(uTex, vUV);  // premultiplied when loaded, so the mips are right
    }
    c *= cov;
    if (c.a < 0.004) discard;
    o = c;
}
)";

// Glyph instance: box index, pen position (world units from the box corner), glyph slot | rich text style << 20.
const char* GLYPH_VS = R"(
layout(location = 0) in uint aBox;
layout(location = 1) in vec2 aPen;
layout(location = 2) in uint aGlyph;
struct GInfo { vec4 uv; vec4 rect; };
layout(std430, binding = 2) readonly buffer GBuf { GInfo ginfo[]; };
struct GStyle { uint color; float scale; uint mask; uint pad; };  // mask: 1 color, 2 size, 4 italic
layout(std430, binding = 3) readonly buffer SBuf { GStyle gstyles[]; };
uniform float uBase;
uniform vec2 uAtlas;
out vec2 vUV;
flat out vec4 vCol;
void main() {
    Box b = boxes[aBox];
    vec2 pos = b.pos;
    if ((b.flags & 16u) != 0u) pos += uDrag;
    GInfo g = ginfo[aGlyph & 0xFFFFFu];
    vec4 col = unpackUnorm4x8(b.textColor);
    float sc = b.fontSize / uBase;
    uint si = aGlyph >> 20;
    if (si != 0u) {
        GStyle st = gstyles[si];
        if ((st.mask & 1u) != 0u) col = unpackUnorm4x8(st.color);
        if ((st.mask & 2u) != 0u) sc = st.scale;
    }
    vec2 k = corner();
    vUV = mix(g.uv.xy, g.uv.zw, k) / uAtlas;
    vCol = vec4(adapt(col.rgb), col.a);
    vec2 q = g.rect.xy + k * g.rect.zw;  // from the pen on the baseline, y down
    if (si != 0u && (gstyles[si].mask & 4u) != 0u) q.x -= q.y * 0.2;  // italic: the regular glyph leaning 11 degrees
    vec2 w = pos + aPen + q * sc;
    gl_Position = toClip(toPx(w), boxDepth(aBox));
}
)";

const char* GLYPH_FS = R"(
layout(location = 0, index = 1) out vec4 oMask;  // per channel coverage for subpixel blending
uniform sampler2D uTex;
uniform float uSharp;
uniform float uWeight;
uniform float uGamma;
uniform int uSuper;
uniform int uSubpixel;
in vec2 vUV;
flat in vec4 vCol;
float cov(vec2 uv, float w) { return smoothstep(0.502 - uWeight - w, 0.502 - uWeight + w, texture(uTex, uv, -1.0).r); }
void main() {
    float w = max(fwidth(texture(uTex, vUV).r) * 0.5 * uSharp, 1e-4);
    vec3 c;
    if (uSubpixel != 0) {  // three horizontal samples, one per LCD stripe
        vec2 d = dFdx(vUV) / 3.0;
        float l = cov(vUV - d, w), m = cov(vUV, w), r = cov(vUV + d, w);
        c = uSubpixel == 1 ? vec3(l, m, r) : vec3(r, m, l);
    } else if (uSuper != 0) {  // 2x2 supersampling with a one level sharper mip keeps small text readable
        vec2 dx = dFdx(vUV) * 0.25, dy = dFdy(vUV) * 0.25;
        c = vec3((cov(vUV - dx - dy, w) + cov(vUV + dx - dy, w) + cov(vUV - dx + dy, w) + cov(vUV + dx + dy, w)) * 0.25);
    } else {
        c = vec3(cov(vUV, w));
    }
    c = pow(c, vec3(uGamma)) * vCol.a;
    float a = max(c.r, max(c.g, c.b));
    if (a < 0.004) discard;
    o = vec4(vCol.rgb * c, a);
    oMask = vec4(c, a);
}
)";

const char* BEZ = R"(
vec2 bez(vec2 a, vec2 b, vec2 c, vec2 d, float t) {
    float u = 1.0 - t;
    return u * u * u * a + 3.0 * u * u * t * b + 3.0 * u * t * t * c + t * t * t * d;
}
)";

const char* LINE_VS = R"(
layout(location = 0) in uint aIdx;
uniform int uSegs;
uniform float uWScale;
uniform float uMinLine;
uniform float uAA;
out float vD;
flat out float vHW;
flat out vec4 vCol;
vec2 dbez(vec2 a, vec2 b, vec2 c, vec2 d, float t) {
    float u = 1.0 - t;
    return 3.0 * u * u * (b - a) + 6.0 * u * t * (c - b) + 3.0 * t * t * (d - c);
}
#ifdef DASH
out float vS;          // px along the curve from the trimmed start
flat out vec3 vDash;   // 1 dashed, 2 dotted; period px; dash length px / first dot center px
// curve length between t = a and t = b, world units: 8 point Gauss-Legendre, the same at every segment count
float arcLen(vec2 p0, vec2 c0, vec2 c1, vec2 p1, float a, float b) {
    const vec4 X = vec4(0.1834346424956498, 0.5255324099163290, 0.7966664774136267, 0.9602898564975363);
    const vec4 W = vec4(0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763);
    float h = 0.5 * (b - a), m = 0.5 * (a + b), s = 0.0;
    for (int i = 0; i < 4; i++)
        s += W[i] * (length(dbez(p0, c0, c1, p1, m - h * X[i])) + length(dbez(p0, c0, c1, p1, m + h * X[i])));
    return s * h;
}
#endif
void main() {
    Arrow A = arrows[aIdx];
    vec2 p0 = A.p0, c0 = A.c0, c1 = A.c1, p1 = A.p1;
    if ((A.flags & 16u) != 0u) { p0 += uDrag; c0 += uDrag; }
    if ((A.flags & 32u) != 0u) { p1 += uDrag; c1 += uDrag; }
    vec2 tr = unpackUnorm2x16(A.trim);  // the line stops short of its arrowheads
    float t = mix(tr.x, tr.y, float(gl_VertexID >> 1) / float(uSegs));
    vec2 T = dbez(p0, c0, c1, p1, t);
    if (dot(T, T) < 1e-12) T = t < 0.5 ? c1 - p0 : p1 - c0;  // handle sitting on its end point
    if (dot(T, T) < 1e-12) T = p1 - p0;
    if (dot(T, T) < 1e-12) T = vec2(1.0, 0.0);
    T = normalize(T);
    bool sel = (A.flags & 8u) != 0u;
    vHW = max(A.width * uWScale * uZoom, uMinLine) * 0.5 + (sel ? 0.75 : 0.0);
    vD = ((gl_VertexID & 1) != 0 ? 1.0 : -1.0) * (vHW + uAA);
    vCol = sel ? vec4(selColor(A.flags), 1.0) : vec4(adapt(unpackUnorm4x8(A.color).rgb), unpackUnorm4x8(A.color).a);
#ifdef DASH
    {  // pattern in world units from the arrow's stored width: it zooms with the drawing
        float w = A.width, s = arcLen(p0, c0, c1, p1, tr.x, t);
        bool dashed = ((A.flags >> 13) & 3u) == 1u;
        if ((A.flags & 0x8000u) != 0u) {  // a piece of a chain: nominal lengths, starting where Doc::fitDashChains says
            float period = dashed ? 5.0 * w : 2.0 * w;
            vS = (float(A.flags >> 16) / 65536.0 * period + s) * uZoom;
            vDash = vec3(dashed ? 1.0 : 2.0, period * uZoom, (dashed ? 3.0 : 0.5) * w * uZoom);
        } else {
            float len = arcLen(p0, c0, c1, p1, tr.x, tr.y);
            vS = s * uZoom;
            if (dashed) {  // a whole number of dash + gap, less one gap: a dash at both ends
                float n = max(1.0, floor((len + 2.0 * w) / (5.0 * w) + 0.5));
                vDash = vec3(1.0, (len + 2.0 * w) / n * uZoom, 3.0 * w * uZoom);
            } else {  // round dots one width across, the first and the last touching the ends
                float n = max(1.0, floor(max(len - w, 0.0) / (2.0 * w) + 0.5));
                vDash = vec3(2.0, max(len - w, 0.0) / n * uZoom, 0.5 * w * uZoom);
            }
        }
    }
#endif
    gl_Position = toClip(toPx(bez(p0, c0, c1, p1, t)) + vec2(-T.y, T.x) * vD, 0.0);
}
)";

const char* LINE_FS = R"(
uniform float uAA;
in float vD;
flat in float vHW;
flat in vec4 vCol;
#ifdef DASH
in float vS;
flat in vec3 vDash;
#endif
void main() {
    float a = clamp((vHW - abs(vD)) / uAA + 0.5, 0.0, 1.0) * vCol.a;
#ifdef DASH
    float period = max(vDash.y, 1e-3);
    if (period < 2.5) {  // too fine for the pixels: an even tone instead of noise
        a *= vDash.x < 1.5 ? 0.6 : 0.45;
    } else if (vDash.x < 1.5) {
        float s = mod(vS, period);
        a *= clamp(min(s, vDash.z - s) + 0.5, 0.0, 1.0);
    } else {
        float s = mod(vS - vDash.z + 0.5 * period, period) - 0.5 * period;  // px from the nearest dot center
        a = clamp((vHW - length(vec2(s, vD))) / uAA + 0.5, 0.0, 1.0) * vCol.a;
    }
#endif
    if (a < 0.004) discard;
    o = vec4(vCol.rgb * a, a);
}
)";

// One instance per arrowhead: arrow index, top bit set for the head at the start.
const char* HEAD_VS = R"(
layout(location = 0) in uint aIdx;
uniform float uWScale;
uniform float uAA;
out vec2 vL;
flat out vec2 vQ;
flat out vec4 vCol;
void main() {
    bool start = (aIdx & 0x80000000u) != 0u;
    Arrow A = arrows[aIdx & 0x7fffffffu];
    vec2 p0 = A.p0, c0 = A.c0, c1 = A.c1, p1 = A.p1;
    if ((A.flags & 16u) != 0u) { p0 += uDrag; c0 += uDrag; }
    if ((A.flags & 32u) != 0u) { p1 += uDrag; c1 += uDrag; }
    vec2 tr = unpackUnorm2x16(A.trim);
    vec2 tip = start ? p0 : p1;
    // aim at the curve point under the head's base (the line is cut at 0.7 head lengths, Doc::finishArrow), so
    // the base sits across the curve and the line enters it in the middle
    float tb = start ? min(tr.x / 0.7, 1.0) : max(1.0 - (1.0 - tr.y) / 0.7, 0.0);
    vec2 d = tip - bez(p0, c0, c1, p1, tb);
    if (dot(d, d) < 1e-12) d = start ? p0 - c0 : p1 - c1;
    if (dot(d, d) < 1e-12) d = start ? p0 - c1 : p1 - c0;
    if (dot(d, d) < 1e-12) d = start ? p0 - p1 : p1 - p0;
    if (dot(d, d) < 1e-12) d = vec2(0.0, 1.0);
    d = normalize(d);
    bool sel = (A.flags & 8u) != 0u;
    float len = (6.0 + 3.0 * A.width * max(uWScale, 1.0)) * uZoom + (sel ? 1.5 : 0.0);  // headLength() in doc.h
    float hw = len * 0.45;
    vQ = vec2(hw, len);
    vec2 k = corner();
    vL = vec2(mix(-hw - uAA, hw + uAA, k.x), mix(-0.5 - uAA, len + uAA, k.y));  // x across, y from tip back
    vCol = sel ? vec4(selColor(A.flags), 1.0) : vec4(adapt(unpackUnorm4x8(A.color).rgb), unpackUnorm4x8(A.color).a);
    gl_Position = toClip(toPx(tip) + vec2(-d.y, d.x) * vL.x - d * vL.y, 0.0);
}
)";

const char* HEAD_FS = R"(
uniform float uAA;
in vec2 vL;
flat in vec2 vQ;
flat in vec4 vCol;
float sdTriangleIsosceles(vec2 p, vec2 q) {  // Inigo Quilez; apex at origin, base at y = q.y
    p.x = abs(p.x);
    vec2 a = p - q * clamp(dot(p, q) / dot(q, q), 0.0, 1.0);
    vec2 b = p - q * vec2(clamp(p.x / q.x, 0.0, 1.0), 1.0);
    float s = -sign(q.y);
    vec2 d = min(vec2(dot(a, a), s * (p.x * q.y - p.y * q.x)), vec2(dot(b, b), s * (p.y - q.y)));
    return -sqrt(d.x) * sign(d.y);
}
void main() {
    float a = clamp(0.5 - sdTriangleIsosceles(vL, vQ) / uAA, 0.0, 1.0) * vCol.a;
    if (a < 0.004) discard;
    o = vec4(vCol.rgb * a, a);
}
)";

const char* APOINT_VS = R"(
layout(location = 0) in vec4 aA;   // p0, c0
layout(location = 1) in vec4 aB;   // c1, p1
layout(location = 2) in uvec4 aC;  // color, width bits, flags, trim
flat out vec4 vCol;
void main() {
    uint flags = aC.z;
    gl_PointSize = 1.0;
    if ((flags & 1u) == 0u) {  // deleted
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec2 p0 = aA.xy, p1 = aB.zw;
    if ((flags & 16u) != 0u) p0 += uDrag;
    if ((flags & 32u) != 0u) p1 += uDrag;
    // premultiplied with the arrow's own alpha: a translucent line must not get solid dots where its small pieces
    // (the arcs of a chain) shrink to points
    float al = (flags & 8u) != 0u ? 1.0 : unpackUnorm4x8(aC.x).a;
    vCol = vec4(((flags & 8u) != 0u ? selColor(flags) : adapt(unpackUnorm4x8(aC.x).rgb)) * al, al);
    gl_Position = toClip(toPx((p0 + p1) * 0.5), 0.0);
}
)";

const char* APOINT_FS = R"(
flat in vec4 vCol;
void main() { o = vCol; }
)";

const char* GRID_VS = R"(
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

const char* GRID_FS = R"(
uniform vec2 uCam;
uniform float uZoom;
uniform vec2 uCenter;  // canvas center in framebuffer px (gl_FragCoord)
uniform float uGrid;
uniform vec3 uBg;
uniform vec3 uMinor;
uniform vec3 uMajor;
float lineCov(vec2 w, float g) {
    vec2 f = abs(fract(w / g + 0.5) - 0.5) * g * uZoom;
    return clamp(1.0 - min(f.x, f.y), 0.0, 1.0);
}
void main() {
    vec2 w = vec2(gl_FragCoord.x - uCenter.x, uCenter.y - gl_FragCoord.y) / uZoom + uCam;
    float g = uGrid;
    for (int i = 0; i < 24 && g * uZoom < 12.0; i++) g *= 5.0;
    float minor = lineCov(w, g) * smoothstep(12.0, 40.0, g * uZoom);
    vec3 c = mix(uBg, uMinor, minor);
    o = vec4(mix(c, uMajor, lineCov(w, g * 5.0)), 1.0);
}
)";

// ---------------------------------------------------------------- font atlas and text layout

constexpr float BASE = 40.f;  // SDF glyphs are rasterized at this em size in px
constexpr int PAD = 5;
constexpr int GAP = 8;        // empty texels between atlas glyphs, so mip levels 0-3 do not bleed into neighbours
const char* REG_FONTS[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                           "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                           "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                           "/usr/share/fonts/truetype/freefont/FreeSans.ttf"};
const char* BOLD_FONTS[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                            "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf"};

struct GInfo { float u0, v0, u1, v1, xoff, yoff, w, h; };  // atlas px; offset and size in base px
struct LGlyph { float px, py; uint32_t glyph; };            // pen position from the box corner (world units), slot | style << 20

bool readFile(const char* path, std::vector<unsigned char>& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    out.clear();
    unsigned char buf[1 << 16];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return !out.empty();
}

// Material Icons, compiled into ui.o (assets/): the last font tried for a codepoint, so icons work in box text.
extern "C" const unsigned char fc_icon_font[], fc_icon_font_end[];

const char* MONO_FONTS[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                            "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
                            "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
                            "/usr/share/fonts/truetype/freefont/FreeMono.ttf"};
const char* MONO_BOLD_FONTS[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
                                 "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf",
                                 "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf",
                                 "/usr/share/fonts/truetype/freefont/FreeMonoBold.ttf"};

// Faces: the document font (regular, bold), the default font when the document names another one (fallback),
// monospace for [m], icons. With the default document font FC_REG / FC_BOLD are the default font itself.
enum { FC_REG, FC_BOLD, FC_DEF, FC_DEF_BOLD, FC_MONO, FC_MONO_BOLD, FC_ICON, FC_COUNT };

// Pair kerning from GPOS, the kern feature's lookups in order, extension lookups included (stb_truetype stops at the
// first pair lookup and skips extensions: Inter gets no kerning from it). Used for named document fonts only; the
// default font keeps stb's result, which old documents were laid out with.
struct KernTable {
    std::vector<uint16_t> lookups;
    static uint16_t u16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
    static uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
    void init(const stbtt_fontinfo& f) {
        lookups.clear();
        if (!f.gpos) return;
        const uint8_t* g = f.data + f.gpos;
        if (u16(g) != 1) return;
        const uint8_t* fl = g + u16(g + 6);
        for (int i = 0, n = u16(fl); i < n; i++) {
            const uint8_t* rec = fl + 2 + 6 * i;
            if (memcmp(rec, "kern", 4) != 0) continue;
            const uint8_t* ft = fl + u16(rec + 4);
            for (int k = 0, m = u16(ft + 2); k < m; k++) lookups.push_back(u16(ft + 4 + 2 * k));
        }
        std::sort(lookups.begin(), lookups.end());
        lookups.erase(std::unique(lookups.begin(), lookups.end()), lookups.end());
    }
    static int bits(unsigned v) { return __builtin_popcount(v); }
    // x advance of one pair subtable for (a, b); false = the subtable does not apply
    static bool pairSub(const uint8_t* t, int a, int b, int& adv) {
        const unsigned fmt = u16(t), vf1 = u16(t + 4), vf2 = u16(t + 6);
        const int ci = stbtt__GetCoverageIndex(const_cast<uint8_t*>(t + u16(t + 2)), a);
        if (ci < 0) return false;
        const int v1 = 2 * bits(vf1), rec = v1 + 2 * bits(vf2), xoff = 2 * bits(vf1 & 3);  // XAdvance follows X/YPlacement
        if (fmt == 1) {
            if (ci >= u16(t + 8)) return false;
            const uint8_t* set = t + u16(t + 10 + 2 * ci);
            int lo = 0, hi = u16(set) - 1;
            while (lo <= hi) {
                int m = (lo + hi) / 2, g = u16(set + 2 + (2 + rec) * m);
                if (b < g) hi = m - 1;
                else if (b > g) lo = m + 1;
                else return adv = (vf1 & 4) ? int16_t(u16(set + 2 + (2 + rec) * m + 2 + xoff)) : 0, true;
            }
            return false;
        }
        if (fmt == 2) {
            const int c1 = stbtt__GetGlyphClass(const_cast<uint8_t*>(t + u16(t + 8)), a), c2 = stbtt__GetGlyphClass(const_cast<uint8_t*>(t + u16(t + 10)), b);
            const int n1 = u16(t + 12), n2 = u16(t + 14);
            if (c1 < 0 || c1 >= n1 || c2 < 0 || c2 >= n2) return false;
            return adv = (vf1 & 4) ? int16_t(u16(t + 16 + (c1 * n2 + c2) * rec + xoff)) : 0, true;
        }
        return false;
    }
    int kern(const stbtt_fontinfo& f, int a, int b) const {
        if (lookups.empty()) return 0;
        const uint8_t* g = f.data + f.gpos;
        const uint8_t* ll = g + u16(g + 8);
        const int count = u16(ll);
        int sum = 0;
        for (uint16_t li : lookups) {
            if (li >= count) continue;
            const uint8_t* lk = ll + u16(ll + 2 + 2 * li);
            const unsigned type = u16(lk);
            if (type != 2 && type != 9) continue;
            for (int s = 0, n = u16(lk + 4); s < n; s++) {  // the first subtable that applies ends the lookup
                const uint8_t* t = lk + u16(lk + 6 + 2 * s);
                if (type == 9) {
                    if (u16(t) != 1 || u16(t + 2) != 2) continue;
                    t += u32(t + 4);
                }
                int adv = 0;
                if (pairSub(t, a, b, adv)) {
                    sum += adv;
                    break;
                }
            }
        }
        return sum;
    }
};

std::string selfDir() {
    char b[4096] = {};
    ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    std::string s(b, n > 0 ? size_t(n) : 0);
    size_t sl = s.find_last_of('/');
    return sl == std::string::npos ? "." : s.substr(0, sl);
}

struct Font {
    stbtt_fontinfo info[FC_COUNT];
    std::vector<unsigned char> data[FC_COUNT];  // FC_REG / FC_BOLD: empty while they are the default font
    bool ok[FC_COUNT] = {};
    float scale[FC_COUNT] = {};
    KernTable gposKern[2];       // FC_REG, FC_BOLD of a named font
    std::string path[2];         // the default font's files (the UI font follows them)
    std::string name;            // document font in use, empty = default
    bool named = false;          // FC_REG / FC_BOLD hold the font called `name` (false too when it was not found)
    bool hasBold = false, monoTried = false;
    float ascent = 0, descent = 0, lineH = 0;  // base px; descent below the baseline, positive
    float iconShift = 0;         // base px down: puts the icons' design grid on the middle of the capitals
    std::unordered_map<uint32_t, uint32_t> map;  // codepoint | bold << 21 | mono << 22 -> slot
    std::vector<GInfo> ginfo;
    std::vector<float> adv;  // base px
    std::vector<int> gidx;
    std::vector<uint8_t> gfont;
    std::vector<uint8_t> atlas;
    int aw = 2048, ah = 1024, penX = GAP, penY = GAP, rowH = 0;
    int dirtyY0 = INT_MAX, dirtyY1 = 0;
    bool grew = true, infoDirty = true;
    bool loaded = false, metricsOnly = false;

    bool open(int f, const std::string& file) {
        if (!readFile(file.c_str(), data[f]) || !stbtt_InitFont(&info[f], data[f].data(), stbtt_GetFontOffsetForIndex(data[f].data(), 0)))
            return data[f].clear(), ok[f] = false;
        scale[f] = stbtt_ScaleForMappingEmToPixels(&info[f], BASE);
        return ok[f] = true;
    }

    void metrics() {  // of the document font
        int a, d, g, x0, y0, x1, y1;
        stbtt_GetFontVMetrics(&info[FC_REG], &a, &d, &g);
        ascent = a * scale[FC_REG];
        descent = -d * scale[FC_REG];
        lineH = (a - d + g) * scale[FC_REG];
        float cap = stbtt_GetCodepointBox(&info[FC_REG], 'H', &x0, &y0, &x1, &y1) ? y1 * scale[FC_REG] : 0.72f * BASE;
        iconShift = 0.5f * BASE - 0.5f * cap;  // Material Icons: a 1 em grid standing on the baseline
    }

    void useDefault() {  // FC_REG / FC_BOLD = the default font
        named = false;
        data[FC_REG].clear(), data[FC_BOLD].clear();
        info[FC_REG] = info[FC_DEF], scale[FC_REG] = scale[FC_DEF], ok[FC_REG] = true;
        hasBold = ok[FC_DEF_BOLD];
        if (hasBold) info[FC_BOLD] = info[FC_DEF_BOLD], scale[FC_BOLD] = scale[FC_DEF_BOLD];
        ok[FC_BOLD] = hasBold;
        metrics();
    }

    bool load(std::string& err) {
        if (loaded) return true;
        const char* env[2] = {getenv("FASTCHART_FONT"), getenv("FASTCHART_FONT_BOLD")};
        for (int f = 0; f < 2; f++) {
            std::vector<std::string> cands;
            if (env[f]) cands.push_back(env[f]);
            for (const char* p : f ? BOLD_FONTS : REG_FONTS) cands.push_back(p);
            for (const std::string& c : cands)
                if (open(FC_DEF + f, c)) {
                    path[f] = c;
                    break;
                }
        }
        if (!ok[FC_DEF]) {
            err = "no usable TrueType font found (set FASTCHART_FONT)";
            return false;
        }
        if (!ok[FC_DEF_BOLD]) path[1] = path[0];
        ok[FC_ICON] = stbtt_InitFont(&info[FC_ICON], fc_icon_font, 0) != 0;
        if (ok[FC_ICON]) scale[FC_ICON] = stbtt_ScaleForMappingEmToPixels(&info[FC_ICON], BASE);
        useDefault();
        atlas.assign(size_t(aw) * ah, 0);
        return loaded = true;
    }

    // Document font: assets/fonts/NAME-Regular.ttf (+ NAME-Bold.ttf) next to the binary, or under the current folder.
    // Every glyph slot and the atlas start over; the caller drops the layouts.
    void setDocFont(const std::string& want) {
        name = want;
        bool found = false;
        if (!want.empty() && want.find_first_of("/\\.") == std::string::npos) {
            for (const std::string& dir : {selfDir() + "/assets/fonts/", std::string("assets/fonts/")})
                if ((found = open(FC_REG, dir + want + "-Regular.ttf"))) {
                    hasBold = open(FC_BOLD, dir + want + "-Bold.ttf");
                    break;
                }
        }
        if (found) {
            named = true;
            for (int f = 0; f < 2; f++) gposKern[f].init(info[hasBold ? f : 0]);
            metrics();
        } else {
            if (!want.empty()) fprintf(stderr, "fastchart: font '%s' not found (assets/fonts/%s-Regular.ttf): using the default\n", want.c_str(), want.c_str());
            useDefault();
        }
        map.clear(), ginfo.clear(), adv.clear(), gidx.clear(), gfont.clear();
        std::fill(atlas.begin(), atlas.end(), 0);
        penX = penY = GAP, rowH = 0;
        dirtyY0 = INT_MAX, dirtyY1 = 0;
        grew = infoDirty = true;
    }

    void loadMono() {
        monoTried = true;
        const char* env = getenv("FASTCHART_FONT_MONO");
        if (!(env && open(FC_MONO, env)))
            for (const char* p : MONO_FONTS)
                if (open(FC_MONO, p)) break;
        for (const char* p : MONO_BOLD_FONTS)
            if (ok[FC_MONO] && open(FC_MONO_BOLD, p)) break;
    }

    uint32_t glyph(uint32_t cp, bool bold, bool mono = false) {
        uint32_t key = cp | uint32_t(bold) << 21 | uint32_t(mono) << 22;
        auto it = map.find(key);
        if (it != map.end()) return it->second;
        // the first face that has the codepoint; none: the first face's "missing glyph" box. Private use codepoints
        // go to the icon font first: text fonts park their own extras there (Inter does, on icon codepoints)
        int chain[FC_COUNT + 1], n = 0;
        if (cp >= 0xE000 && cp <= 0xF8FF && ok[FC_ICON]) chain[n++] = FC_ICON;
        if (mono) {
            if (!monoTried) loadMono();
            if (bold && ok[FC_MONO_BOLD]) chain[n++] = FC_MONO_BOLD;
            if (ok[FC_MONO]) chain[n++] = FC_MONO;
        }
        if (bold && hasBold) chain[n++] = FC_BOLD;
        chain[n++] = FC_REG;
        if (named) {
            if (bold && ok[FC_DEF_BOLD]) chain[n++] = FC_DEF_BOLD;
            chain[n++] = FC_DEF;
        }
        if (ok[FC_ICON]) chain[n++] = FC_ICON;
        int f = chain[0] == FC_ICON ? chain[1] : chain[0], gi = 0;
        for (int k = 0; k < n; k++)
            if ((gi = stbtt_FindGlyphIndex(&info[chain[k]], int(cp)))) {
                f = chain[k];
                break;
            }
        int advW, lsb;
        stbtt_GetGlyphHMetrics(&info[f], gi, &advW, &lsb);
        GInfo g{};
        int w = 0, h = 0, xo = 0, yo = 0;
        unsigned char* bm = metricsOnly ? nullptr : stbtt_GetGlyphSDF(&info[f], scale[f], gi, PAD, 128, 128.f / PAD, &w, &h, &xo, &yo);
        if (bm) {
            if (penX + w + GAP > aw) penX = GAP, penY += rowH + GAP, rowH = 0;
            while (penY + h + GAP > ah && ah < 16384) ah *= 2, atlas.resize(size_t(aw) * ah, 0), grew = true;
            if (penY + h + GAP <= ah) {  // shortcut: a full 2048x16384 atlas draws further new glyphs as blanks
                for (int y = 0; y < h; y++) memcpy(&atlas[size_t(penY + y) * aw + penX], bm + size_t(y) * w, size_t(w));
                g = {float(penX), float(penY), float(penX + w), float(penY + h), float(xo), float(yo), float(w), float(h)};
                if (f == FC_ICON) g.yoff += iconShift;
                dirtyY0 = std::min(dirtyY0, penY);
                dirtyY1 = std::max(dirtyY1, penY + h);
                penX += w + GAP;
                rowH = std::max(rowH, h);
            }
            stbtt_FreeSDF(bm, nullptr);
        }
        uint32_t slot = uint32_t(ginfo.size());
        ginfo.push_back(g);
        adv.push_back(advW * scale[f]);
        gidx.push_back(gi);
        gfont.push_back(uint8_t(f));
        map.emplace(key, slot);
        infoDirty = true;
        return slot;
    }

    float kern(uint32_t a, uint32_t b) {
        int fa = gfont[a], fb = gfont[b];
        if (fa <= FC_BOLD && fb <= FC_BOLD)  // regular next to bold kerns in the first one's table, as it always did
            return (named ? gposKern[fa].kern(info[fa], gidx[a], gidx[b]) : stbtt_GetGlyphKernAdvance(&info[fa], gidx[a], gidx[b])) * scale[fa];
        return fa == fb && fa != FC_ICON ? stbtt_GetGlyphKernAdvance(&info[fa], gidx[a], gidx[b]) * scale[fa] : 0.f;
    }
};


uint32_t nextCodepoint(const char*& p, const char* e) {
    unsigned char c = static_cast<unsigned char>(*p);
    uint32_t cp;
    size_t n;
    if (c < 0x80) cp = c, n = 1;
    else if ((c >> 5) == 6) cp = c & 31, n = 2;
    else if ((c >> 4) == 14) cp = c & 15, n = 3;
    else if ((c >> 3) == 30) cp = c & 7, n = 4;
    else return p++, 0xFFFD;
    size_t k = 1;
    for (; k < n && p + k < e && (static_cast<unsigned char>(p[k]) >> 6) == 2; k++) cp = cp << 6 | (p[k] & 63);
    p += k;
    return k == n ? cp : 0xFFFD;
}

// Rich text styles: color and/or size overrides shared by all boxes. Index 0 = the box's own color and size.
struct GStyle { uint32_t color; float scale; uint32_t mask; uint32_t pad; };
std::vector<GStyle> gstyles(1, GStyle{0, 0, 0, 0});
std::map<std::array<uint32_t, 3>, uint32_t> gstyleMap;
bool gstylesDirty = true;
constexpr uint32_t MAX_STYLES = 4095, SLOT_MASK = 0xFFFFF;  // glyph field: slot in 20 bits, style in 12

uint32_t styleIndex(bool hasColor, uint32_t color, bool hasSize, float size, bool italic) {
    if (!hasColor && !hasSize && !italic) return 0;
    float scale = hasSize ? size / BASE : 0.f;
    uint32_t bits;
    memcpy(&bits, &scale, 4);
    std::array<uint32_t, 3> key{hasColor ? color : 0u, bits, uint32_t(hasColor) | uint32_t(hasSize) << 1 | uint32_t(italic) << 2};
    auto it = gstyleMap.find(key);
    if (it != gstyleMap.end()) return it->second;
    if (gstyles.size() > MAX_STYLES) return 0;  // shortcut: past 4095 distinct styles new ones draw unstyled
    uint32_t i = uint32_t(gstyles.size());
    gstyles.push_back({key[0], scale, key[2], 0});
    gstyleMap.emplace(key, i);
    gstylesDirty = true;
    return i;
}

// Word-wrapped layout in world units relative to the box's top-left corner, honoring the box alignment, the
// rich text tags (doc.h) and the style's pad / lh / wrap. Plain text takes the same path with every glyph in style 0.
// ext, when given, gets the widest line, the height of all lines and the line count (no padding).
struct TextExtent { float w = 0, h = 0; int lines = 0; };
void layoutBox(Font& font, const Box& b, const BoxStyle& st, const std::string& text, std::vector<LGlyph>& out,
               std::vector<Caret>* carets = nullptr, TextExtent* ext = nullptr) {
    struct G1 { uint32_t slot, style, cp; float scale; };  // scale: world units per base px
    struct Line { size_t a, e; uint32_t align; };
    static std::vector<G1> gl;
    static std::vector<Line> lines;
    static std::vector<uint32_t> lineAlign, colors;
    static std::vector<float> sizes;
    constexpr uint32_t NL = UINT32_MAX, KEEP = UINT32_MAX;
    const float s0 = b.fontSize / BASE, pad = st.pad;
    const bool boxBold = b.flags & F_BOLD;
    const bool rich = memchr(text.data(), '[', text.size()) != nullptr;
    gl.clear(), lineAlign.assign(1, KEEP), colors.clear(), sizes.clear();
    int bold = 0, italic = 0, mono = 0;
    uint32_t style = 0;
    float scale = s0;
    auto restyle = [&] {
        bool hc = !colors.empty(), hs = !sizes.empty();
        style = styleIndex(hc, hc ? colors.back() : 0, hs, hs ? sizes.back() : 0, italic > 0);
        scale = hs ? sizes.back() / BASE : s0;
    };
    auto push = [&](uint32_t cp) {
        uint32_t slot = font.glyph(cp == '\t' ? ' ' : cp, boxBold || bold > 0, mono > 0);
        if (slot > SLOT_MASK) slot = font.glyph('?', false);
        gl.push_back({slot, style, cp == '\t' ? ' ' : cp, scale});
    };
    for (const char *p = text.data(), *e = p + text.size(); p < e;) {
        if (rich && *p == '[') {
            TextTag t = parseTag(p, e);
            if (t.kind != TextTag::None) {
                p += t.len;
                switch (t.kind) {
                case TextTag::Literal: push('['); break;
                case TextTag::Bold: bold++; break;
                case TextTag::BoldEnd: bold = std::max(0, bold - 1); break;
                case TextTag::Italic: italic++, restyle(); break;
                case TextTag::ItalicEnd: italic = std::max(0, italic - 1), restyle(); break;
                case TextTag::Mono: mono++; break;
                case TextTag::MonoEnd: mono = std::max(0, mono - 1); break;
                case TextTag::Color: colors.push_back(t.color), restyle(); break;
                case TextTag::ColorEnd: if (!colors.empty()) colors.pop_back(), restyle(); break;
                case TextTag::Size: sizes.push_back(t.size), restyle(); break;
                case TextTag::SizeEnd: if (!sizes.empty()) sizes.pop_back(), restyle(); break;
                case TextTag::Left: lineAlign.back() = AL_LEFT; break;
                case TextTag::Center: lineAlign.back() = AL_CENTER; break;
                case TextTag::Right: lineAlign.back() = AL_RIGHT; break;
                case TextTag::None: break;
                }
                continue;
            }
        }
        uint32_t cp = nextCodepoint(p, e);
        if (cp == '\r') continue;
        if (cp == '\n') {
            gl.push_back({NL, 0, '\n', scale});
            lineAlign.push_back(KEEP);
            continue;
        }
        push(cp);
    }
    auto adv = [&](size_t i, size_t start) {
        const G1& g = gl[i];
        float a = font.adv[g.slot] * g.scale;
        if (i > start && gl[i - 1].scale == g.scale) a += font.kern(gl[i - 1].slot, g.slot) * g.scale;
        return a;
    };
    if (carets) carets->assign(gl.size() + 1, Caret{pad, pad, font.lineH * s0, pad + font.ascent * s0});
    float maxW = st.noWrap ? INFINITY : std::max(b.w - 2 * pad, b.fontSize);
    lines.clear();
    size_t start = 0, lastSpace = SIZE_MAX, li = 0;
    float w = 0;
    for (size_t i = 0; i < gl.size(); i++) {
        if (gl[i].slot == NL) {
            lines.push_back({start, i, lineAlign[li++]});
            start = i + 1, w = 0, lastSpace = SIZE_MAX;
            continue;
        }
        float a = adv(i, start);
        if (gl[i].cp == ' ') {
            lastSpace = i;
        } else if (w + a > maxW && i > start) {
            if (lastSpace != SIZE_MAX && lastSpace > start) {  // wrap after the last space
                lines.push_back({start, lastSpace, lineAlign[li]});
                start = lastSpace + 1, w = 0;
                for (size_t k = start; k < i; k++) w += adv(k, start);
            } else {  // one long word: break it
                lines.push_back({start, i, lineAlign[li]});
                start = i, w = 0;
            }
            a = adv(i, start);
            lastSpace = SIZE_MAX;
        }
        w += a;
    }
    lines.push_back({start, gl.size(), lineAlign[std::min(li, lineAlign.size() - 1)]});
    // line heights follow the largest glyph in each line
    static std::vector<float> lineScale;
    lineScale.assign(lines.size(), 0.f);
    float total = 0;
    for (size_t l = 0; l < lines.size(); l++) {
        float m = 0;
        for (size_t k = lines[l].a; k < lines[l].e; k++) m = std::max(m, gl[k].scale);
        if (m == 0) m = lines[l].e < gl.size() ? gl[lines[l].e].scale : scale;  // empty line: size at its newline
        lineScale[l] = m;
        total += st.lh > 0 ? st.lh * BASE * m : font.lineH * m;
    }
    if (ext) *ext = {0, total, int(lines.size())};
    uint32_t va = boxVAlign(b.flags);
    float y = va == VA_TOP ? pad : va == VA_BOTTOM ? b.h - pad - total : (b.h - total) * 0.5f;
    for (size_t l = 0; l < lines.size(); l++) {
        size_t a = lines[l].a, e = lines[l].e;
        while (e > a && gl[e - 1].cp == ' ') e--;
        float lw = 0;
        for (size_t k = a; k < e; k++) lw += adv(k, a);
        uint32_t al = lines[l].align == KEEP ? boxAlign(b.flags) : lines[l].align;
        float x = al == AL_LEFT ? pad : al == AL_RIGHT ? b.w - pad - lw : (b.w - lw) * 0.5f;
        float base = y + font.ascent * lineScale[l], h = font.lineH * lineScale[l];
        if (st.lh > 0) {  // CSS line-height: the font's ascent + descent centered in the line (half-leading)
            h = st.lh * BASE * lineScale[l];
            base = y + (h - (font.ascent + font.descent) * lineScale[l]) * 0.5f + font.ascent * lineScale[l];
        }
        if (ext) ext->w = std::max(ext->w, lw);
        for (size_t k = a; k < e; k++) {
            if (k > a && gl[k - 1].scale == gl[k].scale) x += font.kern(gl[k - 1].slot, gl[k].slot) * gl[k].scale;
            if (carets) (*carets)[k] = {x, y, h, base};
            if (font.ginfo[gl[k].slot].w > 0 && !ext) out.push_back({x, base, gl[k].slot | gl[k].style << 20});
            x += font.adv[gl[k].slot] * gl[k].scale;
        }
        if (carets)  // trailing spaces, then the line end (its newline, the space it wrapped at, or the text end)
            for (size_t k = e; k <= lines[l].e; k++) {
                (*carets)[k] = {x, y, h, base};
                if (k < lines[l].e) x += font.adv[gl[k].slot] * gl[k].scale;
            }
        y += h;
    }
}

// ---------------------------------------------------------------- GL state

enum Uni {
    U_CAM, U_ZOOM, U_HALF, U_DRAG, U_SEGS, U_BASE, U_ATLAS, U_GRID, U_CENTER, U_SEL, U_SELL, U_ADAPT, U_SHADE, U_BORDERS,
    U_WSCALE, U_MINLINE, U_AA, U_BG, U_MINOR, U_MAJOR, U_SHARP, U_WEIGHT, U_GAMMA, U_SUPER, U_SUBPIX, U_BCOL, U_BOX, U_IMG,
    U_COUNT
};
const char* UNI_NAMES[U_COUNT] = {"uCam", "uZoom", "uHalf", "uDrag", "uSegs", "uBase", "uAtlas", "uGrid", "uCenter",
                                  "uSel", "uSelLocked", "uAdapt", "uShade", "uBorders", "uWScale", "uMinLine", "uAA",
                                  "uBg", "uMinor", "uMajor", "uSharp", "uWeight", "uGamma", "uSuper", "uSubpixel", "uBorderCol", "uBox", "uImg"};
struct Prog { GLuint id = 0; GLint u[U_COUNT]; };
struct GlyphInst { uint32_t box; float px, py; uint32_t glyph; };

// One per view (split pane): draw lists, cull cache, canvas cache.
struct RView {
    std::vector<uint32_t> boxList, spriteList, arrowPts, headList, arrowList, bucket[14];  // bucket k: 2^k segments; 7..13 the same for dashed and dotted arrows
    std::vector<GLint> spriteRunFirst, ptRunFirst;  // whole chunks drawn as index ranges
    std::vector<GLsizei> spriteRunCount, ptRunCount;
    size_t runBoxes = 0, runArrows = 0;
    uint32_t bucketOff[14] = {}, bucketCnt[14] = {};
    std::vector<GlyphInst> glyphList;
    // Styled documents (every box a quad): draw boxes up to boxEnd, then glyphs up to glyphEnd, per segment, so text
    // under a translucent box is drawn before that box. Empty = the legacy order (all boxes, sprites, all glyphs).
    // imgBox >= 0: then that box's image (it is the last box of the segment), from image slot imgSlot.
    struct Seg { uint32_t boxEnd, glyphEnd; int32_t imgBox, imgSlot; uint32_t fit; };
    std::vector<Seg> segs;
    GLuint vbo[6] = {};  // lists: box quads, arrow strips (bucketed), arrowheads, glyphs, box sprites, arrow points
    GLuint vao[7] = {};  // one per list in the same order, except 4 = empty VAO for the grid

    bool valid = false;  // cull cache
    Rect cull{};
    double cullZoom = 1;
    uint64_t builtVersion = 0;
    float builtDX = 0, builtDY = 0;
    RenderParams builtParams{};

    GLuint fbo = 0, fboColor = 0, fboDepth = 0;  // canvas cache, also the target when renderScale < 1
    int fbW = 0, fbH = 0;
    bool canvasValid = false, fboOk = true;
    View lastView{};
    float lastDX = 0, lastDY = 0;
    int lastX = 0, lastY = 0;
    RenderParams lastParams{};
    uint64_t lastContent = 0;

    GLuint query[4] = {};
    bool queryUsed[4] = {};
    int queryIdx = 0;
    RenderStats stats;
};

struct State {
    Prog box, sprite, glyph, line, lineDash, head, apoint, grid, image;
    // Images of box styles: one texture per file, loaded when a box that shows it is first culled into a view.
    struct Img { std::string path; GLuint tex = 0; int w = 1, h = 1; bool tried = false, ok = false; int64_t mtime = 0, bytes = 0; };
    std::vector<Img> imgs;
    std::unordered_map<std::string, int32_t> imgIndex;
    std::vector<int32_t> styleImg;  // Doc style index -> image slot, -1 = none
    bool layoutsStale = false;      // an image came or went: the path text of missing images is part of the layouts
    GLuint ssbo[5] = {};  // boxes, arrows, glyph info, rich text styles, box styles
    size_t cap[5] = {};
    uint64_t styleVersion = 0;  // Doc::styleVersion in ssbo[4]
    GLuint atlasTex = 0;
    int texH = 0;
    Font font;
    float spriteMaxHw = 64;  // largest point size the GPU draws, minus margin
    int guard = 40;          // viewport guard band, px: sprites whose center is just off screen still draw
    std::vector<uint32_t> layStart, layCount;  // text layout cache per box, ranges into layPool (shared by views)
    std::vector<LGlyph> layPool;
    size_t layGarbage = 0;
    uint64_t contentVersion = 1;  // bumped when GPU-side document data changes
    uint64_t uploadBytes = 0;
    bool useCache = true, oom = false;
    std::vector<std::unique_ptr<RView>> views;
    std::string info;
} G;

GLuint compileShader(GLenum type, std::initializer_list<const char*> parts, std::string& err) {
    GLuint s = glCreateShader(type);
    std::vector<const char*> src(parts);
    glShaderSource(s, GLsizei(src.size()), src.data(), nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        err = log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

bool makeProg(Prog& p, std::initializer_list<const char*> vs, std::initializer_list<const char*> fs, std::string& err) {
    GLuint v = compileShader(GL_VERTEX_SHADER, vs, err);
    if (!v) return false;
    GLuint f = compileShader(GL_FRAGMENT_SHADER, fs, err);
    if (!f) {
        glDeleteShader(v);
        return false;
    }
    p.id = glCreateProgram();
    glAttachShader(p.id, v);
    glAttachShader(p.id, f);
    glLinkProgram(p.id);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p.id, sizeof log, nullptr, log);
        err = log;
        return false;
    }
    for (int k = 0; k < U_COUNT; k++) p.u[k] = glGetUniformLocation(p.id, UNI_NAMES[k]);
    GLint tex = glGetUniformLocation(p.id, "uTex");
    if (tex >= 0) glUseProgram(p.id), glUniform1i(tex, 0), glUseProgram(0);
    return true;
}

bool ensureCap(int k, size_t bytes) {
    if (bytes <= G.cap[k]) return false;
    size_t want = std::max(bytes + bytes / 2, size_t(4096));
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, G.ssbo[k]);
    while (glGetError() != GL_NO_ERROR) {}
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(want), nullptr, GL_DYNAMIC_DRAW);
    if (glGetError() == GL_OUT_OF_MEMORY) {  // retry without slack, then give up drawing instead of crashing
        want = bytes;
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(want), nullptr, GL_DYNAMIC_DRAW);
        if (glGetError() == GL_OUT_OF_MEMORY) {
            G.oom = true;
            G.cap[k] = 0;
            return true;
        }
    }
    G.cap[k] = want;
    return true;
}

template <class T>
bool uploadArray(int k, const std::vector<T>& v, std::vector<uint32_t>& dirty, bool& all) {
    bool any = all || !dirty.empty();
    if (ensureCap(k, v.size() * sizeof(T))) all = true;
    if (G.oom) return dirty.clear(), all = false, any;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, G.ssbo[k]);
    if (all) {
        if (!v.empty()) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(v.size() * sizeof(T)), v.data());
        G.uploadBytes += v.size() * sizeof(T);
    } else if (!dirty.empty()) {
        std::sort(dirty.begin(), dirty.end());
        for (size_t i = 0; i < dirty.size();) {  // merge nearby indices into runs
            uint32_t a = dirty[i], b = a;
            while (i < dirty.size() && dirty[i] <= b + 64) b = std::max(b, dirty[i++]);
            b = std::min<uint32_t>(b, uint32_t(v.size() - 1));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, GLintptr(size_t(a) * sizeof(T)), GLsizeiptr(size_t(b - a + 1) * sizeof(T)), &v[a]);
            G.uploadBytes += size_t(b - a + 1) * sizeof(T);
        }
    }
    dirty.clear();
    all = false;
    return any;
}

void invalidateLayouts(Doc& d) {
    if (d.allLayoutDirty || G.layoutsStale || G.layPool.size() > 8000000 || (G.layGarbage > 1000000 && G.layGarbage * 2 > G.layPool.size())) {
        G.layStart.assign(d.boxes.size(), UINT32_MAX);
        G.layCount.assign(d.boxes.size(), 0);
        G.layPool.clear();
        G.layGarbage = 0;
    } else {
        for (uint32_t i : d.layoutDirty)
            if (i < G.layStart.size() && G.layStart[i] != UINT32_MAX) G.layGarbage += G.layCount[i], G.layStart[i] = UINT32_MAX;
    }
    if (G.layStart.size() < d.boxes.size()) G.layStart.resize(d.boxes.size(), UINT32_MAX), G.layCount.resize(d.boxes.size(), 0);
    d.layoutDirty.clear();
    d.allLayoutDirty = false;
    G.layoutsStale = false;
}

bool statFile(const std::string& path, int64_t& mtime, int64_t& bytes) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return mtime = bytes = 0, false;
    mtime = int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec, bytes = int64_t(st.st_size);
    return true;
}

// Slot of an image file, created on first sight. A file that changed on disk since it was loaded is loaded again.
int32_t imageSlot(const std::string& path) {
    auto [it, fresh] = G.imgIndex.try_emplace(path, int32_t(G.imgs.size()));
    if (fresh) {
        G.imgs.push_back({});
        G.imgs.back().path = path;
        return it->second;
    }
    State::Img& im = G.imgs[size_t(it->second)];
    int64_t mt = 0, sz = 0;
    statFile(path, mt, sz);
    if (im.tried && (mt != im.mtime || sz != im.bytes)) {
        if (im.tex) glDeleteTextures(1, &im.tex);
        im.tex = 0, im.tried = im.ok = false;
        G.layoutsStale = true;
    }
    return it->second;
}

// Loads the image on first use (decode on this thread: a first view of many big images takes a moment).
bool ensureImage(int32_t slot) {
    State::Img& im = G.imgs[size_t(slot)];
    if (im.tried) return im.ok;
    im.tried = true;
    statFile(im.path, im.mtime, im.bytes);
    int w = 0, h = 0, n = 0;
    unsigned char* px = stbi_load(im.path.c_str(), &w, &h, &n, 4);
    if (!px) return false;
    for (size_t i = 0, e = size_t(w) * h * 4; i < e; i += 4) {  // premultiply: transparent texels must not tint the mips
        unsigned a = px[i + 3];
        if (a == 255) continue;
        for (int c = 0; c < 3; c++) px[i + c] = (unsigned char)((px[i + c] * a + 127) / 255);
    }
    GLint maxTex = 4096;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    const int limit = std::min(int(maxTex), 4096);  // shortcut: larger images are halved (box filter) to save GPU memory
    std::vector<unsigned char> half;
    const unsigned char* src = px;
    while (std::max(w, h) > limit) {
        int w2 = std::max(1, w / 2), h2 = std::max(1, h / 2);
        std::vector<unsigned char> out(size_t(w2) * h2 * 4);
        for (int y = 0; y < h2; y++)
            for (int x = 0; x < w2; x++)
                for (int c = 0; c < 4; c++) {
                    const int x1 = std::min(2 * x + 1, w - 1), y1 = std::min(2 * y + 1, h - 1);
                    unsigned v = src[(size_t(2 * y) * w + 2 * x) * 4 + c] + src[(size_t(2 * y) * w + x1) * 4 + c] +
                                 src[(size_t(y1) * w + 2 * x) * 4 + c] + src[(size_t(y1) * w + x1) * 4 + c];
                    out[(size_t(y) * w2 + x) * 4 + c] = (unsigned char)((v + 2) / 4);
                }
        half.swap(out), src = half.data(), w = w2, h = h2;
    }
    glGenTextures(1, &im.tex);
    glBindTexture(GL_TEXTURE_2D, im.tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    while (glGetError() != GL_NO_ERROR) {}
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
    bool ok = glGetError() == GL_NO_ERROR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (epoxy_gl_version() >= 46 || epoxy_has_gl_extension("GL_EXT_texture_filter_anisotropic"))
        glTexParameterf(GL_TEXTURE_2D, 0x84FE, 8.f);  // TEXTURE_MAX_ANISOTROPY: boxes far from the image's shape
    if (ok) glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    stbi_image_free(px);
    if (!ok) glDeleteTextures(1, &im.tex), im.tex = 0;
    im.w = w, im.h = h;
    return im.ok = ok;
}

inline int32_t imageOf(const Box& b) {
    uint32_t si = boxStyle(b.flags);
    return si && si < G.styleImg.size() ? G.styleImg[si] : -1;
}

void emitText(Doc& d, RView& V, uint32_t i) {
    if (G.layStart[i] == UINT32_MAX) {
        size_t s = G.layPool.size();
        const Box& b = d.boxes[i];
        layoutBox(G.font, b, d.styleOf(b), d.texts[i], G.layPool);
        if (int32_t slot = imageOf(b); slot >= 0 && !ensureImage(slot)) {  // missing image: its path, small, top left
            Box pb = b;
            pb.flags = (b.flags & ~(F_BOLD | 15u << ALIGN_SHIFT)) | AL_LEFT << ALIGN_SHIFT | VA_TOP << VALIGN_SHIFT;
            pb.fontSize = std::clamp(std::min(b.w, b.h) / 10, 4.f, 12.f);
            BoxStyle ps;
            ps.pad = 4;
            char open[64];  // the size as a tag: the shader scales glyphs by the real box's font size otherwise
            snprintf(open, sizeof open, "[color=#6b7280][size=%g]", double(pb.fontSize));
            std::string t = open;
            for (char c : d.styleOf(b).img) t += c, t += c == '[' ? "[" : "";
            layoutBox(G.font, pb, ps, t + "[/size][/color]", G.layPool);
        }
        G.layStart[i] = uint32_t(s);
        G.layCount[i] = uint32_t(G.layPool.size() - s);
    }
    const LGlyph* g = &G.layPool[G.layStart[i]];
    for (uint32_t k = 0; k < G.layCount[i]; k++) V.glyphList.push_back({i, g[k].px, g[k].py, g[k].glyph});
}

struct GBStyle { float radius, bw; uint32_t border, flags; };  // BStyle in BOX_VS

// A styled box that later text and boxes must be ordered against: its fill lets what is under it show through.
inline bool isSpecial(const Box& b) {
    uint32_t a = b.fill >> 24;
    return (a != 0 && a != 255) || imageOf(b) >= 0;
}

// Styled view: emits the text of `text` (box indices in order) and cuts the draw into segments. Opaque boxes hide
// earlier text through the depth buffer; a translucent box cannot, so the text it covers is flushed before it.
void segment(Doc& d, RView& V, const std::vector<uint32_t>& text, const std::vector<uint32_t>& special, size_t maxGlyphs) {
    static std::vector<Rect> pend;  // extents of the text not flushed yet
    pend.clear();
    bool flushAny = false;  // too many to test one by one, or one of them is being dragged
    size_t ti = 0, flushed = 0;
    auto emitBelow = [&](uint32_t limit) {
        for (; ti < text.size() && text[ti] < limit; ti++) {
            uint32_t i = text[ti];
            if (V.glyphList.size() >= maxGlyphs) continue;
            emitText(d, V, i);
            if (!G.layCount[i]) continue;
            const Box& b = d.boxes[i];
            if (pend.size() >= 64 || (b.flags & F_MOVING)) {
                flushAny = true;
                continue;
            }
            const LGlyph* g = &G.layPool[G.layStart[i]];
            Rect r{g[0].px, g[0].py, g[0].px, g[0].py};
            for (uint32_t k = 1; k < G.layCount[i]; k++)
                r.x0 = std::min(r.x0, g[k].px), r.x1 = std::max(r.x1, g[k].px), r.y0 = std::min(r.y0, g[k].py), r.y1 = std::max(r.y1, g[k].py);
            float m = d.boxChunkFont[i >> Doc::CHUNK_SHIFT];  // at least the largest glyph of this box
            pend.push_back({b.x + r.x0 - 0.3f * m, b.y + r.y0 - 1.1f * m, b.x + r.x1 + 1.3f * m, b.y + r.y1 + 0.4f * m});
        }
    };
    for (uint32_t t : special) {
        emitBelow(t);
        const Box& b = d.boxes[t];
        const uint32_t a = b.fill >> 24, pos = uint32_t(std::lower_bound(V.boxList.begin(), V.boxList.end(), t) - V.boxList.begin());
        if (a != 0 && a != 255 && V.glyphList.size() != flushed) {  // translucent fill with text waiting
            bool hit = flushAny || (b.flags & F_MOVING);
            for (size_t k = 0; !hit && k < pend.size(); k++)
                hit = pend[k].x0 < b.x + b.w && pend[k].x1 > b.x && pend[k].y0 < b.y + b.h && pend[k].y1 > b.y;
            if (hit) {
                V.segs.push_back({pos, uint32_t(V.glyphList.size()), -1, -1, 0});
                flushed = V.glyphList.size();
                pend.clear(), flushAny = false;
            }
        }
        if (int32_t slot = imageOf(b); slot >= 0) {  // boxes up to this one, the text waiting, then the image over both
            ensureImage(slot);
            V.segs.push_back({pos + 1, uint32_t(V.glyphList.size()), int32_t(t), slot, d.styleOf(b).fit});
            flushed = V.glyphList.size();
            pend.clear(), flushAny = false;
        }
    }
    emitBelow(UINT32_MAX);
    V.segs.push_back({uint32_t(V.boxList.size()), uint32_t(V.glyphList.size()), -1, -1, 0});
}

// The document names its font: a change starts the glyph atlas and every layout over.
void syncFont(Doc& d) {
    if (d.font == G.font.name) return;
    G.font.setDocFont(d.font);
    G.layoutsStale = true;
    for (auto& v : G.views) v->valid = false;
}

bool sameBuild(const RenderParams& a, const RenderParams& b) {
    return a.spriteMaxPx == b.spriteMaxPx && a.arrowPointPx == b.arrowPointPx && a.textMinPx == b.textMinPx &&
           a.headMinPx == b.headMinPx && a.curveQuality == b.curveQuality && a.cullMargin == b.cullMargin &&
           a.threads == b.threads && a.maxGlyphs == b.maxGlyphs && a.widthScale == b.widthScale;
}

bool needBuild(const Doc& d, const RView& V, const View& v, float dx, float dy, const RenderParams& p) {
    if (!V.valid || d.listVersion != V.builtVersion || !sameBuild(p, V.builtParams)) return true;
    double hw = v.w * 0.5 / v.zoom, hh = v.h * 0.5 / v.zoom;
    if (v.cx - hw < V.cull.x0 || v.cx + hw > V.cull.x1 || v.cy - hh < V.cull.y0 || v.cy + hh > V.cull.y1) return true;
    double r = v.zoom / V.cullZoom;
    if (r > 1.25 || r < 0.8) return true;  // arrow detail and text legibility were picked for that zoom
    // dragged objects that were culled could drift into view: rebuild before they cross the margin
    float margin = float(std::min(hw, hh) * std::max(p.cullMargin, 0.05f));
    return std::fabs(dx - V.builtDX) > margin || std::fabs(dy - V.builtDY) > margin;
}

void build(Doc& d, RView& V, const View& v, float dx, float dy, const RenderParams& p) {
    auto t0 = std::chrono::steady_clock::now();
    d.refitChunks();
    double ext = 0.5 + std::max(p.cullMargin, 0.f);  // half view plus the margin on every side
    double hw = v.w * ext / v.zoom, hh = v.h * ext / v.zoom;
    Rect cr{float(v.cx - hw), float(v.cy - hh), float(v.cx + hw), float(v.cy + hh)};
    float z = float(v.zoom);
    const float spriteMax = std::min(p.spriteMaxPx, G.spriteMaxHw), ptPx = p.arrowPointPx, textPx = p.textMinPx;
    const float headPx = p.headMinPx, cq = std::max(p.curveQuality, 0.05f), ws = std::max(p.widthScale, 1.f);
    auto chunkHit = [&](Rect r) {
        if (r.x0 > r.x1) return false;
        r.x0 += std::min(dx, 0.f), r.x1 += std::max(dx, 0.f), r.y0 += std::min(dy, 0.f), r.y1 += std::max(dy, 0.f);
        return r.x0 <= cr.x1 && r.x1 >= cr.x0 && r.y0 <= cr.y1 && r.y1 >= cr.y0;
    };
    const size_t CH = size_t(1) << Doc::CHUNK_SHIFT;
    // Cull in parallel over contiguous chunk ranges, then merge in order (keeps draw order = index order).
    struct Part {
        std::vector<uint32_t> quads, sprites, text, special, pts, heads, bucket[14];
        std::vector<GLint> sFirst, pFirst;
        std::vector<GLsizei> sCount, pCount;
        size_t runBoxes = 0, runArrows = 0;
    };
    static Part parts[8];
    auto addRun = [](std::vector<GLint>& first, std::vector<GLsizei>& count, size_t lo, size_t n) {
        if (!first.empty() && size_t(first.back()) + size_t(count.back()) == lo) count.back() += GLsizei(n);
        else first.push_back(GLint(lo)), count.push_back(GLsizei(n));
    };
    // A styled box in reach turns the whole view to quads in index order (sprites know no styles, and translucent
    // fills need the painter's order). Documents without styles never take this path.
    size_t hit = 0;  // threads only pay off when many chunks need a look
    bool styled = false;
    for (size_t c = 0; c < d.boxChunks.size(); c++)
        if (chunkHit(d.boxChunks[c])) hit++, styled |= d.boxChunkStyled[c] != 0;
    for (const Rect& r : d.arrowChunks) hit += chunkHit(r);
    auto work = [&](int t, int T) {
        Part& P = parts[t];
        P.quads.clear(), P.sprites.clear(), P.text.clear(), P.special.clear(), P.pts.clear(), P.heads.clear();
        for (auto& b : P.bucket) b.clear();
        P.sFirst.clear(), P.sCount.clear(), P.pFirst.clear(), P.pCount.clear();
        P.runBoxes = P.runArrows = 0;
        for (size_t c = d.boxChunks.size() * t / T, ce = d.boxChunks.size() * (t + 1) / T; c < ce; c++) {
            if (!chunkHit(d.boxChunks[c])) continue;
            size_t lo = c * CH, hi = std::min(d.boxes.size(), lo + CH);
            bool allSprites = !styled && d.boxChunkExt[c] * z <= spriteMax, text = d.boxChunkFont[c] * z >= textPx;
            if (allSprites) {
                addRun(P.sFirst, P.sCount, lo, hi - lo);
                P.runBoxes += hi - lo;
                if (!text) continue;
            }
            for (size_t i = lo; i < hi; i++) {
                const Box& b = d.boxes[i];
                if (!(b.flags & F_ALIVE)) continue;
                float x = b.x, y = b.y;
                if (b.flags & F_MOVING) x += dx, y += dy;
                if (x > cr.x1 || x + b.w < cr.x0 || y > cr.y1 || y + b.h < cr.y0) continue;
                if (styled) {
                    P.quads.push_back(uint32_t(i));
                    if ((b.flags & STYLE_MASK) && isSpecial(b)) P.special.push_back(uint32_t(i));
                } else if (!allSprites) (std::max(b.w, b.h) * z <= spriteMax ? P.sprites : P.quads).push_back(uint32_t(i));
                if (text && !d.texts[i].empty() ? textMaxSize(d.texts[i], b.fontSize) * z >= textPx
                                                : text && styled && imageOf(b) >= 0 && b.fontSize * z >= textPx)  // may show its path
                    P.text.push_back(uint32_t(i));
            }
        }
        for (size_t c = d.arrowChunks.size() * t / T, ce = d.arrowChunks.size() * (t + 1) / T; c < ce; c++) {
            if (!chunkHit(d.arrowChunks[c])) continue;
            size_t lo = c * CH, hi = std::min(d.arrows.size(), lo + CH);
            if (d.arrowChunkExt[c] * z < ptPx) {
                addRun(P.pFirst, P.pCount, lo, hi - lo);
                P.runArrows += hi - lo;
                continue;
            }
            for (size_t j = lo; j < hi; j++) {
                const Arrow& a = d.arrows[j];
                if (!(a.flags & F_ALIVE)) continue;
                float p0x = a.p0x, p0y = a.p0y, c0x = a.c0x, c0y = a.c0y, c1x = a.c1x, c1y = a.c1y, p1x = a.p1x, p1y = a.p1y;
                if (a.flags & F_MOVE_P0) p0x += dx, p0y += dy, c0x += dx, c0y += dy;
                if (a.flags & F_MOVE_P1) p1x += dx, p1y += dy, c1x += dx, c1y += dy;
                float hl = headLength(a.width * ws), m = hl + a.width * ws;
                // explicit pairs: std::min({...}) was twice as slow here
                float ax0 = std::min(std::min(p0x, c0x), std::min(c1x, p1x)), ax1 = std::max(std::max(p0x, c0x), std::max(c1x, p1x));
                float ay0 = std::min(std::min(p0y, c0y), std::min(c1y, p1y)), ay1 = std::max(std::max(p0y, c0y), std::max(c1y, p1y));
                if (ax0 - m > cr.x1 || ax1 + m < cr.x0 || ay0 - m > cr.y1 || ay1 + m < cr.y0) continue;
                // a tiny grouped arrow may be the arc between two pieces of a chain: as a one-segment strip its ends
                // still meet theirs, where a dot would leave a nick in the line
                if (std::max(ax1 - ax0, ay1 - ay0) * z < ptPx && !d.arrowGroup[j]) {
                    P.pts.push_back(uint32_t(j));
                    continue;
                }
                // polyline within 0.2 px of the curve: n >= sqrt(0.75 * max|second difference| / tol)
                float ax = p0x - 2 * c0x + c1x, ay = p0y - 2 * c0y + c1y, bx = c0x - 2 * c1x + p1x, by = c0y - 2 * c1y + p1y;
                float M = std::sqrt(std::max(ax * ax + ay * ay, bx * bx + by * by)) * z;
                int n = int(std::ceil(std::sqrt(3.75f * M) * cq)), k = 0;
                while ((1 << k) < n && k < 6) k++;
                P.bucket[a.flags & (3u << DASH_SHIFT) ? k + 7 : k].push_back(uint32_t(j));
                if (hl * z >= headPx) {
                    if (a.flags & F_HEAD1) P.heads.push_back(uint32_t(j));
                    if (a.flags & F_HEAD0) P.heads.push_back(uint32_t(j) | 0x80000000u);
                }
            }
        }
    };
    int T = hit > 256 ? int(std::clamp<unsigned>(std::thread::hardware_concurrency(), 1u, unsigned(std::clamp(p.threads, 1, 8)))) : 1;
    std::thread th[8];
    for (int t = 1; t < T; t++) th[t] = std::thread(work, t, T);
    work(0, T);
    for (int t = 1; t < T; t++) th[t].join();

    V.boxList.clear(), V.spriteList.clear(), V.glyphList.clear(), V.segs.clear();
    static std::vector<uint32_t> textAll, special;
    textAll.clear(), special.clear();
    V.arrowPts.clear(), V.headList.clear();
    for (auto& b : V.bucket) b.clear();
    V.spriteRunFirst.clear(), V.spriteRunCount.clear(), V.ptRunFirst.clear(), V.ptRunCount.clear();
    V.runBoxes = V.runArrows = 0;
    auto append = [](std::vector<uint32_t>& to, const std::vector<uint32_t>& from) { to.insert(to.end(), from.begin(), from.end()); };
    const size_t maxGlyphs = size_t(std::max(p.maxGlyphs, 0));
    for (int t = 0; t < T; t++) {
        Part& P = parts[t];
        append(V.boxList, P.quads), append(V.spriteList, P.sprites), append(V.arrowPts, P.pts), append(V.headList, P.heads);
        for (int k = 0; k < 14; k++) append(V.bucket[k], P.bucket[k]);
        for (size_t r = 0; r < P.sFirst.size(); r++) addRun(V.spriteRunFirst, V.spriteRunCount, size_t(P.sFirst[r]), size_t(P.sCount[r]));
        for (size_t r = 0; r < P.pFirst.size(); r++) addRun(V.ptRunFirst, V.ptRunCount, size_t(P.pFirst[r]), size_t(P.pCount[r]));
        V.runBoxes += P.runBoxes, V.runArrows += P.runArrows;
        if (styled) {
            append(textAll, P.text), append(special, P.special);
            continue;
        }
        for (uint32_t i : P.text)  // layout cache and atlas are single-threaded
            if (V.glyphList.size() < maxGlyphs) emitText(d, V, i);
    }
    if (styled) segment(d, V, textAll, special, maxGlyphs);

    V.arrowList.clear();
    for (int k = 0; k < 14; k++) {
        V.bucketOff[k] = uint32_t(V.arrowList.size());
        V.bucketCnt[k] = uint32_t(V.bucket[k].size());
        V.arrowList.insert(V.arrowList.end(), V.bucket[k].begin(), V.bucket[k].end());
    }

    auto up = [](GLuint vbo, const void* ptr, size_t bytes) {
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(bytes), ptr, GL_STREAM_DRAW);
        G.uploadBytes += bytes;
    };
    up(V.vbo[0], V.boxList.data(), V.boxList.size() * 4);
    up(V.vbo[1], V.arrowList.data(), V.arrowList.size() * 4);
    up(V.vbo[2], V.headList.data(), V.headList.size() * 4);
    up(V.vbo[3], V.glyphList.data(), V.glyphList.size() * sizeof(GlyphInst));
    up(V.vbo[4], V.spriteList.data(), V.spriteList.size() * 4);
    up(V.vbo[5], V.arrowPts.data(), V.arrowPts.size() * 4);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    V.valid = true;
    V.cull = cr;
    V.cullZoom = v.zoom;
    V.builtVersion = d.listVersion;
    V.builtDX = dx, V.builtDY = dy;
    V.builtParams = p;
    RenderStats& s = V.stats;
    s.quads = V.boxList.size(), s.sprites = V.spriteList.size(), s.runBoxes = V.runBoxes;
    s.strips = V.arrowList.size(), s.points = V.arrowPts.size(), s.runArrows = V.runArrows;
    s.boxes = s.quads + s.sprites + s.runBoxes;
    s.arrows = s.strips + s.points + s.runArrows;
    s.heads = V.headList.size();
    s.glyphs = V.glyphList.size();
    s.builds++;
    s.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool uploadFont() {
    Font& f = G.font;
    bool changed = false;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (f.grew || G.texH != f.ah) {
        glBindTexture(GL_TEXTURE_2D, G.atlasTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, f.aw, f.ah, 0, GL_RED, GL_UNSIGNED_BYTE, f.atlas.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 3);
        glGenerateMipmap(GL_TEXTURE_2D);
        G.texH = f.ah;
        f.grew = false;
        f.dirtyY0 = INT_MAX, f.dirtyY1 = 0;
        changed = true;
    } else if (f.dirtyY0 < f.dirtyY1) {
        glBindTexture(GL_TEXTURE_2D, G.atlasTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, f.dirtyY0, f.aw, f.dirtyY1 - f.dirtyY0, GL_RED, GL_UNSIGNED_BYTE,
                        &f.atlas[size_t(f.dirtyY0) * f.aw]);
        glGenerateMipmap(GL_TEXTURE_2D);
        f.dirtyY0 = INT_MAX, f.dirtyY1 = 0;
        changed = true;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    if (f.infoDirty) {
        size_t bytes = f.ginfo.size() * sizeof(GInfo);
        ensureCap(2, bytes);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, G.ssbo[2]);
        if (!G.oom) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(bytes), f.ginfo.data());
        f.infoDirty = false;
        changed = true;
    }
    if (gstylesDirty) {
        size_t bytes = gstyles.size() * sizeof(GStyle);
        ensureCap(3, bytes);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, G.ssbo[3]);
        if (!G.oom) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(bytes), gstyles.data());
        gstylesDirty = false;
        changed = true;
    }
    return changed;
}

void rgb3(uint32_t c, float f[3]) {
    for (int i = 0; i < 3; i++) f[i] = float((c >> (8 * i)) & 255) / 255.f;
}

// Draws into the bound framebuffer; (ox, oy) = canvas bottom-left corner in it.
void drawCanvas(RView& V, const View& v, int ox, int oy, float dx, float dy, const RenderParams& p) {
    int gb = G.guard;  // points are clipped by their center; a guard band keeps edge sprites from popping
    glViewport(ox - gb, oy - gb, v.w + 2 * gb, v.h + 2 * gb);
    glEnable(GL_SCISSOR_TEST);
    glScissor(ox, oy, v.w, v.h);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    float bg[3], minor[3], major[3], sel[3], sell[3];
    rgb3(p.bg, bg), rgb3(p.gridMinor, minor), rgb3(p.gridMajor, major), rgb3(p.sel, sel), rgb3(p.selLocked, sell);
    if (p.transparent) glClearColor(0, 0, 0, 0);  // premultiplied: a background color would bleed into the edges
    else glClearColor(bg[0], bg[1], bg[2], 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (GLuint k = 0; k < 5; k++) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, k, G.ssbo[k]);
    float cam[2] = {float(v.cx), float(v.cy)}, half[2] = {v.w * 0.5f + gb, v.h * 0.5f + gb};
    auto use = [&](const Prog& pr) {
        const GLint* u = pr.u;
        glUseProgram(pr.id);
        glUniform2fv(u[U_CAM], 1, cam);
        glUniform1f(u[U_ZOOM], float(v.zoom));
        glUniform2fv(u[U_HALF], 1, half);
        glUniform2f(u[U_DRAG], dx, dy);
        glUniform3fv(u[U_SEL], 1, sel);
        glUniform3fv(u[U_SELL], 1, sell);
        glUniform1i(u[U_ADAPT], p.adapt);
        glUniform1f(u[U_SHADE], p.borderShade);
        glUniform4f(u[U_BCOL], float(p.borderColor & 255) / 255.f, float((p.borderColor >> 8) & 255) / 255.f,
                    float((p.borderColor >> 16) & 255) / 255.f, float(p.borderColor >> 24) / 255.f);
        glUniform1i(u[U_BORDERS], p.borders);
        glUniform1f(u[U_WSCALE], p.widthScale);
        glUniform1f(u[U_MINLINE], p.minLinePx);
        glUniform1f(u[U_AA], std::max(p.aaPx, 0.05f));
    };
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    if (p.grid) {
        use(G.grid);
        glUniform1f(G.grid.u[U_GRID], p.gridSize);
        glUniform2f(G.grid.u[U_CENTER], ox + v.w * 0.5f, oy + v.h * 0.5f);
        glUniform3fv(G.grid.u[U_BG], 1, bg);
        glUniform3fv(G.grid.u[U_MINOR], 1, minor);
        glUniform3fv(G.grid.u[U_MAJOR], 1, major);
        glBindVertexArray(V.vao[4]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // shaders output premultiplied alpha
    // Within and across draws the GPU keeps submission (= index) order, so the depth buffer is only needed when
    // text must hide behind later boxes, or when quads and sprites must interleave. The zoomed-out view skips it.
    bool depth = !V.glyphList.empty() || (!V.boxList.empty() && (!V.spriteList.empty() || !V.spriteRunFirst.empty()));
    if (depth) glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    bool boxReady = false, glyphReady = false;  // uniforms are set once per program
    auto drawBoxes = [&](uint32_t first, uint32_t count) {
        if (!count) return;
        if (boxReady) glUseProgram(G.box.id);
        else use(G.box), boxReady = true;
        glBindVertexArray(V.vao[0]);
        glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, GLsizei(count), first);
    };
    auto drawGlyphs = [&](uint32_t first, uint32_t count) {
        if (!count) return;
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        if (glyphReady) glUseProgram(G.glyph.id);
        else {
            use(G.glyph), glyphReady = true;
            const GLint* u = G.glyph.u;
            glUniform1f(u[U_BASE], BASE);
            glUniform2f(u[U_ATLAS], float(G.font.aw), float(G.texH));
            glUniform1f(u[U_SHARP], std::max(p.textSharpness, 0.05f));
            glUniform1f(u[U_WEIGHT], p.textWeight);
            glUniform1f(u[U_GAMMA], std::max(p.textGamma, 0.1f));
            glUniform1i(u[U_SUPER], p.textSupersample);
            glUniform1i(u[U_SUBPIX], p.subpixel);
        }
        if (p.subpixel) glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC1_COLOR);  // per channel coverage (dual source)
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, G.atlasTex);
        glBindVertexArray(V.vao[3]);
        glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, GLsizei(count), first);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
    };
    if (!V.segs.empty()) {  // styled view: quads only, text interleaved where a translucent box needs it
        uint32_t b0 = 0, g0 = 0;
        bool imageReady = false;
        for (const RView::Seg& sg : V.segs) {
            drawBoxes(b0, sg.boxEnd - b0);
            drawGlyphs(g0, sg.glyphEnd - g0);
            b0 = sg.boxEnd, g0 = sg.glyphEnd;
            if (sg.imgBox < 0) continue;
            const State::Img& im = G.imgs[size_t(sg.imgSlot)];
            if (imageReady) glUseProgram(G.image.id);
            else use(G.image), imageReady = true;
            glUniform1ui(G.image.u[U_BOX], uint32_t(sg.imgBox));
            glUniform4f(G.image.u[U_IMG], float(im.w), float(im.h), float(sg.fit), im.ok ? 0.f : 1.f);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, im.ok ? im.tex : G.atlasTex);
            if (depth) glDisable(GL_DEPTH_TEST);  // everything drawn so far is under it
            glBindVertexArray(V.vao[4]);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            if (depth) glEnable(GL_DEPTH_TEST);
        }
    } else {
        drawBoxes(0, uint32_t(V.boxList.size()));
        glEnable(GL_PROGRAM_POINT_SIZE);
        use(G.sprite);
        glBindVertexArray(V.vao[5]);
        if (!V.spriteRunFirst.empty())
            glMultiDrawArrays(GL_POINTS, V.spriteRunFirst.data(), V.spriteRunCount.data(), GLsizei(V.spriteRunFirst.size()));
        if (!V.spriteList.empty()) glDrawElements(GL_POINTS, GLsizei(V.spriteList.size()), GL_UNSIGNED_INT, nullptr);
        drawGlyphs(0, uint32_t(V.glyphList.size()));
    }
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    use(G.line);
    glBindVertexArray(V.vao[1]);
    for (int k = 0; k < 7; k++) {
        if (!V.bucketCnt[k]) continue;
        glUniform1i(G.line.u[U_SEGS], 1 << k);
        glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 2 * ((1 << k) + 1), GLsizei(V.bucketCnt[k]), V.bucketOff[k]);
    }
    bool dashReady = false;  // dashed and dotted arrows: their own program, so solid ones pay nothing for it
    for (int k = 7; k < 14; k++) {
        if (!V.bucketCnt[k]) continue;
        if (!dashReady) use(G.lineDash), dashReady = true;
        glUniform1i(G.lineDash.u[U_SEGS], 1 << (k - 7));
        glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 2 * ((1 << (k - 7)) + 1), GLsizei(V.bucketCnt[k]), V.bucketOff[k]);
    }
    use(G.apoint);
    glBindVertexArray(V.vao[6]);
    if (!V.ptRunFirst.empty()) glMultiDrawArrays(GL_POINTS, V.ptRunFirst.data(), V.ptRunCount.data(), GLsizei(V.ptRunFirst.size()));
    if (!V.arrowPts.empty()) glDrawElements(GL_POINTS, GLsizei(V.arrowPts.size()), GL_UNSIGNED_INT, nullptr);
    if (!V.headList.empty()) {
        use(G.head);
        glBindVertexArray(V.vao[2]);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, GLsizei(V.headList.size()));
    }
    glBindVertexArray(0);
    glUseProgram(0);
    glDisable(GL_SCISSOR_TEST);
    V.stats.redraws++;
}

void timedDraw(RView& V, const View& v, int ox, int oy, float dx, float dy, const RenderParams& p) {
    int qi = V.queryIdx;
    if (V.queryUsed[qi]) {
        GLint avail = 0;
        glGetQueryObjectiv(V.query[qi], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
            GLuint64 ns = 0;
            glGetQueryObjectui64v(V.query[qi], GL_QUERY_RESULT, &ns);
            V.stats.gpuMs = double(ns) / 1e6;
        }
    }
    glBeginQuery(GL_TIME_ELAPSED, V.query[qi]);
    drawCanvas(V, v, ox, oy, dx, dy, p);
    glEndQuery(GL_TIME_ELAPSED);
    V.queryUsed[qi] = true;
    V.queryIdx = (qi + 1) & 3;
}

bool ensureFbo(RView& V, int w, int h) {
    if (V.fbo && V.fbW == w && V.fbH == h) return V.fboOk;
    if (!V.fbo) glGenFramebuffers(1, &V.fbo), glGenRenderbuffers(1, &V.fboColor), glGenRenderbuffers(1, &V.fboDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, V.fboColor);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
    glBindRenderbuffer(GL_RENDERBUFFER, V.fboDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, V.fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, V.fboColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, V.fboDepth);
    V.fboOk = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    V.fbW = w, V.fbH = h;
    V.canvasValid = false;
    return V.fboOk;
}

void setupViewVaos(RView& V) {
    glGenBuffers(6, V.vbo);
    glGenVertexArrays(7, V.vao);
    glGenQueries(4, V.query);
    for (int k = 0; k < 3; k++) {
        glBindVertexArray(V.vao[k]);
        glBindBuffer(GL_ARRAY_BUFFER, V.vbo[k]);
        glEnableVertexAttribArray(0);
        glVertexAttribIPointer(0, 1, GL_UNSIGNED_INT, 4, nullptr);
        glVertexAttribDivisor(0, 1);
    }
    glBindVertexArray(V.vao[3]);
    glBindBuffer(GL_ARRAY_BUFFER, V.vbo[3]);
    glEnableVertexAttribArray(0);
    glVertexAttribIPointer(0, 1, GL_UNSIGNED_INT, sizeof(GlyphInst), reinterpret_cast<void*>(0));
    glVertexAttribDivisor(0, 1);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(GlyphInst), reinterpret_cast<void*>(4));
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribIPointer(2, 1, GL_UNSIGNED_INT, sizeof(GlyphInst), reinterpret_cast<void*>(12));
    glVertexAttribDivisor(2, 1);
    // sprites and arrow points: object buffers as vertex attributes, list = element indices
    glBindVertexArray(V.vao[5]);
    glBindBuffer(GL_ARRAY_BUFFER, G.ssbo[0]);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Box), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribIPointer(1, 4, GL_UNSIGNED_INT, sizeof(Box), reinterpret_cast<void*>(16));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, V.vbo[4]);
    glBindVertexArray(V.vao[6]);
    glBindBuffer(GL_ARRAY_BUFFER, G.ssbo[1]);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Arrow), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Arrow), reinterpret_cast<void*>(16));
    glEnableVertexAttribArray(2);
    glVertexAttribIPointer(2, 4, GL_UNSIGNED_INT, sizeof(Arrow), reinterpret_cast<void*>(32));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, V.vbo[5]);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

}  // namespace

bool renderFontInit(std::string& err, bool metricsOnly) {
    if (!G.font.loaded) G.font.metricsOnly = metricsOnly;
    return G.font.load(err);
}

bool renderInit(std::string& err) {
    if (epoxy_gl_version() < 43) {
        err = "OpenGL 4.3 or newer required";
        return false;
    }
    G.info = std::string(reinterpret_cast<const char*>(glGetString(GL_RENDERER))) + " | OpenGL " +
             reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (!renderFontInit(err)) return false;
    if (!makeProg(G.box, {VS_HEAD, BOX_COMMON, BOX_VS}, {FS_HEAD, BOX_FS}, err) ||
        !makeProg(G.sprite, {VS_HEAD, BOX_COMMON, SPRITE_VS}, {FS_HEAD, SPRITE_FS}, err) ||
        !makeProg(G.glyph, {VS_HEAD, GLYPH_VS}, {FS_HEAD, GLYPH_FS}, err) ||
        !makeProg(G.line, {VS_HEAD, BEZ, LINE_VS}, {FS_HEAD, LINE_FS}, err) ||
        !makeProg(G.lineDash, {VS_HEAD, "#define DASH 1\n", BEZ, LINE_VS}, {FS_HEAD, "#define DASH 1\n", LINE_FS}, err) ||
        !makeProg(G.head, {VS_HEAD, BEZ, HEAD_VS}, {FS_HEAD, HEAD_FS}, err) ||
        !makeProg(G.grid, {VS_HEAD, GRID_VS}, {FS_HEAD, GRID_FS}, err) ||
        !makeProg(G.image, {VS_HEAD, IMAGE_VS}, {FS_HEAD, IMAGE_FS}, err) ||
        !makeProg(G.apoint, {VS_HEAD, APOINT_VS}, {FS_HEAD, APOINT_FS}, err)) {
        err = "shader error: " + err;
        return false;
    }
    glGenBuffers(5, G.ssbo);
    glGenTextures(1, &G.atlasTex);
    for (int k = 0; k < 5; k++) ensureCap(k, 4096);  // never bind a buffer without storage
    GLfloat ps[2] = {1, 1};
    glGetFloatv(GL_POINT_SIZE_RANGE, ps);
    G.spriteMaxHw = std::clamp(ps[1] - 14.f, 1.f, 64.f);
    G.guard = int(std::ceil(G.spriteMaxHw * 0.5f)) + 8;
    G.useCache = !getenv("FASTCHART_NOCACHE");
    return true;
}

int renderNewView() {
    G.views.push_back(std::make_unique<RView>());
    setupViewVaos(*G.views.back());
    return int(G.views.size() - 1);
}

void renderUpload(Doc& d) {
    syncFont(d);
    d.refitChunks();  // may still set derived arrow flags (dash chains): before the arrows go to the GPU
    bool changed = uploadArray(0, d.boxes, d.dirtyBoxes, d.allBoxesDirty);
    changed |= uploadArray(1, d.arrows, d.dirtyArrows, d.allArrowsDirty);
    if (d.styleVersion != G.styleVersion) {  // small table: sent whole
        static std::vector<GBStyle> gs;
        gs.resize(d.styles.size());
        for (size_t i = 0; i < gs.size(); i++) gs[i] = {d.styles[i].radius, d.styles[i].bw, d.styles[i].border, d.styles[i].hasBorder};
        ensureCap(4, gs.size() * sizeof(GBStyle));
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, G.ssbo[4]);
        if (!G.oom) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(gs.size() * sizeof(GBStyle)), gs.data());
        G.uploadBytes += gs.size() * sizeof(GBStyle);
        G.styleImg.assign(d.styles.size(), -1);
        for (size_t i = 1; i < d.styles.size(); i++)
            if (!d.styles[i].img.empty()) G.styleImg[i] = imageSlot(d.imagePath(d.styles[i]));
        G.styleVersion = d.styleVersion;
        changed = true;
    }
    if (changed) {  // the sprite and point VAOs read the object buffers directly; reallocation keeps the names
        G.contentVersion++;
    }
    invalidateLayouts(d);
}

void renderView(Doc& d, int id, const View& vIn, int x, int y, float dx, float dy, const RenderParams& p) {
    if (id < 0 || size_t(id) >= G.views.size() || vIn.w <= 0 || vIn.h <= 0 || G.oom) return;
    RView& V = *G.views[size_t(id)];
    // below 1, the canvas is drawn at reduced resolution into the view's framebuffer and scaled up
    float rs = std::clamp(p.renderScale, 0.1f, 1.f);
    View v = vIn;
    if (rs < 1) {
        v.w = std::max(1, int(std::lround(vIn.w * rs)));
        v.h = std::max(1, int(std::lround(vIn.h * rs)));
        v.zoom = vIn.zoom * double(v.w) / vIn.w;
    }
    bool changed = false;
    if (needBuild(d, V, v, dx, dy, p)) build(d, V, v, dx, dy, p), changed = true;
    if (uploadFont()) G.contentVersion++;
    const View& lv = V.lastView;
    changed |= V.lastContent != G.contentVersion || v.cx != lv.cx || v.cy != lv.cy || v.zoom != lv.zoom || v.w != lv.w ||
               v.h != lv.h || dx != V.lastDX || dy != V.lastDY || memcmp(&p, &V.lastParams, sizeof p) != 0;
    bool moved = x != V.lastX || y != V.lastY;
    V.lastView = v, V.lastDX = dx, V.lastDY = dy, V.lastParams = p, V.lastContent = G.contentVersion, V.lastX = x, V.lastY = y;
    V.stats.frames++;
    V.stats.canvasCached = false;
    bool viaFbo = rs < 1 || (G.useCache && p.cache && !changed);
    if (viaFbo && !ensureFbo(V, v.w, v.h)) viaFbo = false;  // FBOs unsupported: always draw directly
    if (!viaFbo || (changed && rs >= 1)) {
        // changing canvas (panning, dragging): draw straight to the window, no copy
        V.canvasValid = false;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        timedDraw(V, v, x, y, dx, dy, p);
        return;
    }
    if (!V.canvasValid || changed) {
        glBindFramebuffer(GL_FRAMEBUFFER, V.fbo);
        timedDraw(V, v, 0, 0, dx, dy, p);
        V.canvasValid = true;
    } else {
        V.stats.canvasCached = !moved;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, V.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, v.w, v.h, x, y, x + vIn.w, y + vIn.h, GL_COLOR_BUFFER_BIT, rs < 1 ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    V.stats.blits++;
}

void renderInvalidate() {
    for (auto& v : G.views) v->valid = false;
}
const RenderStats& renderStats(int id) {
    static RenderStats none;
    return id >= 0 && size_t(id) < G.views.size() ? G.views[size_t(id)]->stats : none;
}
uint64_t renderUploadBytes() { return G.uploadBytes; }
std::string renderInfo() { return G.info; }
const char* renderFontPath(bool bold) { return G.font.path[bold ? 1 : 0].c_str(); }
bool renderOutOfMemory() { return G.oom; }

std::string renderDebug(int id) {
    if (id < 0 || size_t(id) >= G.views.size()) return {};
    const RView& V = *G.views[size_t(id)];
    char b[2048];
    size_t layBytes = G.layPool.size() * sizeof(LGlyph) + G.layStart.size() * 8;
    snprintf(b, sizeof b,
             "cull rect: %.6g,%.6g .. %.6g,%.6g at zoom %.4g%s\n"
             "box quads %zu, sprites %zu, sprite runs %zu (%zu boxes)\n"
             "arrow strips %zu (by segments 1..64: %u %u %u %u %u %u %u), points %zu, point runs %zu (%zu arrows)\n"
             "arrowheads %zu, glyphs %zu\n"
             "canvas cache %s %dx%d%s\n"
             "GPU buffers: boxes %.1f MB, arrows %.1f MB, glyph info %.1f MB, styles %zu\n"
             "font atlas %dx%d, %zu glyph slots (%s / %s; document font: %s)\n"
             "text layout cache %.1f MB (%zu glyphs, %zu garbage)\n"
             "largest point sprite %.0f px, guard band %d px%s",
             V.cull.x0, V.cull.y0, V.cull.x1, V.cull.y1, V.cullZoom, V.valid ? "" : " (stale)", V.boxList.size(),
             V.spriteList.size(), V.spriteRunFirst.size(), V.runBoxes, V.arrowList.size(), V.bucketCnt[0] + V.bucketCnt[7],
             V.bucketCnt[1] + V.bucketCnt[8], V.bucketCnt[2] + V.bucketCnt[9], V.bucketCnt[3] + V.bucketCnt[10],
             V.bucketCnt[4] + V.bucketCnt[11], V.bucketCnt[5] + V.bucketCnt[12], V.bucketCnt[6] + V.bucketCnt[13], V.arrowPts.size(),
             V.ptRunFirst.size(), V.runArrows, V.headList.size(), V.glyphList.size(),
             V.canvasValid ? "valid" : "empty", V.fbW, V.fbH, V.fboOk ? "" : " (unsupported)", G.cap[0] / 1048576.0,
             G.cap[1] / 1048576.0, G.cap[2] / 1048576.0, gstyles.size() - 1, G.font.aw, G.font.ah, G.font.ginfo.size(),
             G.font.path[0].c_str(), G.font.path[1].c_str(),
             G.font.name.empty() ? "default" : G.font.named ? G.font.name.c_str() : "not found, default", layBytes / 1048576.0, G.layPool.size(), G.layGarbage,
             double(G.spriteMaxHw), G.guard, G.oom ? "\nOUT OF GPU MEMORY: drawing stopped" : "");
    return b;
}

bool renderScreenshot(const char* path, int x, int y, int w, int h) {
    std::vector<unsigned char> px(size_t(w) * h * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    stbi_flip_vertically_on_write(1);
    return stbi_write_png(path, w, h, 4, px.data(), w * 4) != 0;
}

void renderCarets(Doc& d, uint32_t i, std::vector<Caret>& out) {
    static std::vector<LGlyph> scratch;
    scratch.clear();
    syncFont(d);
    layoutBox(G.font, d.boxes[i], d.styleOf(d.boxes[i]), d.texts[i], scratch, &out);
}

void renderMeasure(Doc& d, uint32_t i, float& textW, float& textH, int& lines) {
    static std::vector<LGlyph> scratch;
    TextExtent e;
    syncFont(d);
    const BoxStyle& st = d.styleOf(d.boxes[i]);
    layoutBox(G.font, d.boxes[i], st, d.texts[i], scratch, nullptr, &e);
    textW = e.w + 2 * st.pad, textH = e.h + 2 * st.pad, lines = e.lines;
}

bool renderImage(Doc& d, const ImageSpec& s, const RenderParams& p, std::vector<unsigned char>& out, std::string& err) {
    if (G.oom) {
        err = "out of GPU memory";
        return false;
    }
    if (s.w < 1 || s.h < 1 || s.ss < 1 || !(s.perUnit > 0)) {
        err = "bad export size";
        return false;
    }
    static int view = -1;
    if (view < 0) view = renderNewView();
    RView& V = *G.views[size_t(view)];
    if (uploadFont()) G.contentVersion++;
    const int ss = s.ss, tile = std::max(1, 2048 / ss);  // tile side in output px: samples stay within 2048
    out.assign(size_t(s.w) * size_t(s.h) * 4, 0);
    GLuint fbo = 0, col = 0, dep = 0;
    glGenFramebuffers(1, &fbo);
    glGenRenderbuffers(1, &col);
    glGenRenderbuffers(1, &dep);
    int fw = 0, fh = 0;
    std::vector<unsigned char> buf;
    bool ok = true;
    for (int ty = 0; ok && ty < s.h; ty += tile)
        for (int tx = 0; ok && tx < s.w; tx += tile) {
            const int tw = std::min(tile, s.w - tx), th = std::min(tile, s.h - ty), rw = tw * ss, rh = th * ss;
            if (rw != fw || rh != fh) {
                glBindRenderbuffer(GL_RENDERBUFFER, col);
                glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, rw, rh);
                glBindRenderbuffer(GL_RENDERBUFFER, dep);
                glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, rw, rh);
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, col);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, dep);
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    err = "framebuffer incomplete";
                    ok = false;
                    break;
                }
                fw = rw, fh = rh;
            }
            View v;  // the tile's center in canvas units; zoom = output px per unit times samples per px
            v.cx = s.x0 + (tx + tw * 0.5) / s.perUnit;
            v.cy = s.y0 + (ty + th * 0.5) / s.perUnit;
            v.zoom = s.perUnit * ss;
            v.w = rw, v.h = rh;
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            if (needBuild(d, V, v, 0, 0, p)) build(d, V, v, 0, 0, p);
            if (uploadFont()) G.contentVersion++;  // the build may have added glyphs no pane has drawn yet
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            timedDraw(V, v, 0, 0, 0, 0, p);
            buf.resize(size_t(rw) * rh * 4);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
            const unsigned n = unsigned(ss * ss);
            for (int oy = 0; oy < th; oy++) {
                unsigned char* dst = &out[(size_t(ty + oy) * s.w + tx) * 4];
                for (int ox = 0; ox < tw; ox++, dst += 4) {
                    unsigned sum[4] = {0, 0, 0, 0};  // premultiplied samples; GL row 0 is the bottom
                    for (int sy = 0; sy < ss; sy++) {
                        const unsigned char* src = &buf[(size_t(rh - 1 - (oy * ss + sy)) * rw + size_t(ox * ss)) * 4];
                        for (int i = 0; i < ss * 4; i++) sum[i & 3] += src[i];
                    }
                    if (sum[3] == 0) {
                        dst[0] = dst[1] = dst[2] = dst[3] = 0;
                        continue;
                    }
                    for (int c = 0; c < 3; c++) dst[c] = (unsigned char)std::min(255u, (sum[c] * 255 + sum[3] / 2) / sum[3]);
                    dst[3] = (unsigned char)((sum[3] + n / 2) / n);
                }
            }
        }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &col);
    glDeleteRenderbuffers(1, &dep);
    return ok;
}
