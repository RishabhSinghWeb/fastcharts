// export.cpp - export options -> layout (size, area, margin) -> renderImage -> PNG / JPG / BMP / TGA file.
#include "export.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

#include "stb_image_write.h"  // implementation in render.cpp

namespace {

int scaleOf(int s) { return s == 2 ? 4 : s == 1 ? 2 : 1; }
int samplesOf(int aa) { return aa == 2 ? 4 : aa == 1 ? 2 : 1; }
bool hasAlpha(int format) { return format == 0 || format == 3 || format == 4; }

}  // namespace

ExportLayout exportLayout(Doc& d, const ExportOpts& o, const View& view) {
    ExportLayout L;
    const int k = scaleOf(o.scale);
    L.ss = samplesOf(o.aa);
    double W = 0, H = 0;
    if (o.area == 0) {
        Rect b = d.bounds();
        if (b.x0 > b.x1) {  // no objects
            L.empty = true;
            return L;
        }
        // 5% of the diagram's size on each side, per axis; a single line still gets 1 unit to stand on
        double bw = std::max(double(b.x1) - b.x0, 1.0), bh = std::max(double(b.y1) - b.y0, 1.0);
        L.x0 = b.x0 - 0.05 * bw, L.y0 = b.y0 - 0.05 * bh;
        L.perUnit = k;
        W = 1.1 * bw * k, H = 1.1 * bh * k;
    } else {  // the visible view: its pixels times the scale
        L.x0 = view.cx - view.w / (2 * view.zoom), L.y0 = view.cy - view.h / (2 * view.zoom);
        L.perUnit = view.zoom * k;
        W = double(view.w) * k, H = double(view.h) * k;
    }
    L.w = int(std::max(1.0, std::round(std::min(W, 1e9))));
    L.h = int(std::max(1.0, std::round(std::min(H, 1e9))));
    L.tooBig = o.format != 4 && double(L.w) * L.h > EXPORT_MAX_MPX * 1e6;  // SVG is not held in pixels
    return L;
}

ExportLayout exportRegion(Doc& d, double scale, const double* region, double margin, int format) {
    ExportLayout L;
    L.ss = 4;
    L.perUnit = scale;
    double W = 0, H = 0;
    if (region) {
        L.x0 = region[0], L.y0 = region[1];
        W = region[2] * scale, H = region[3] * scale;
    } else {
        Rect b = d.bounds();
        if (b.x0 > b.x1) {
            L.empty = true;
            return L;
        }
        double bw = std::max(double(b.x1) - b.x0, 1.0), bh = std::max(double(b.y1) - b.y0, 1.0);
        if (margin < 0) {  // the same arithmetic as exportLayout: both give the same pixels
            L.x0 = b.x0 - 0.05 * bw, L.y0 = b.y0 - 0.05 * bh;
            W = 1.1 * bw * scale, H = 1.1 * bh * scale;
        } else {
            L.x0 = b.x0 - margin, L.y0 = b.y0 - margin;
            W = (bw + 2 * margin) * scale, H = (bh + 2 * margin) * scale;
        }
    }
    L.w = int(std::max(1.0, std::round(std::min(W, 1e9))));
    L.h = int(std::max(1.0, std::round(std::min(H, 1e9))));
    L.tooBig = format != 4 && double(L.w) * L.h > EXPORT_MAX_MPX * 1e6;
    return L;
}

std::string exportResolve(const std::string& path, ExportOpts& o) {
    size_t dot = path.find_last_of('.'), slash = path.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        std::string ext = path.substr(dot);
        for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".png") o.format = 0;
        else if (ext == ".jpg" || ext == ".jpeg") o.format = 1;
        else if (ext == ".bmp") o.format = 2;
        else if (ext == ".tga") o.format = 3;
        else if (ext == ".svg") o.format = 4;
        else return path + EXPORT_EXT[o.format];  // a dot in the name, not an extension
        return path;
    }
    return path + EXPORT_EXT[o.format];
}

bool exportWrite(Doc& d, const ExportLayout& L, const ExportOpts& o, const RenderParams& screen, const std::string& path, std::string& err) {
    if (L.empty) {
        err = "nothing to export: the diagram is empty";
        return false;
    }
    if (L.tooBig) {
        err = "image too large (limit " + std::to_string(int(EXPORT_MAX_MPX)) + " Mpx): lower the scale or antialiasing, or export a smaller area";
        return false;
    }
    RenderParams p = screen;
    p.transparent = o.background == 2 && hasAlpha(o.format);
    p.bg = o.background == 1 ? rgba(255, 255, 255) : o.background == 3 ? (o.bgColor | 0xff000000u) : screen.bg;
    p.grid = o.grid && !p.transparent;
    if (o.format == 4) return svgWrite(d, L, o, p, path, err);  // vector: no samples, no pixel thresholds
    const int ss = L.ss;
    // screen-pixel thresholds were tuned for one sample per px: scale them to the samples
    p.aaPx = ss > 1 ? screen.aaPx : 0;  // off: hard edges (the shader floors the width at 0.05 px)
    p.minLinePx *= ss, p.textMinPx *= ss, p.headMinPx *= ss, p.arrowPointPx *= ss, p.spriteMaxPx *= ss;

    ImageSpec s;
    s.x0 = L.x0, s.y0 = L.y0, s.perUnit = L.perUnit, s.w = L.w, s.h = L.h, s.ss = ss;
    std::vector<unsigned char> px;
    if (!renderImage(d, s, p, px, err)) return false;

    stbi_flip_vertically_on_write(0);  // px rows are stored top first
    int ok = 0;
    if (o.format == 0) {
        stbi_write_png_compression_level = o.compression;
        ok = stbi_write_png(path.c_str(), L.w, L.h, 4, px.data(), L.w * 4);
    } else if (o.format == 3) {
        ok = stbi_write_tga(path.c_str(), L.w, L.h, 4, px.data());
    } else {  // JPG and BMP have no alpha: transparent pixels become white
        std::vector<unsigned char> rgb(size_t(L.w) * size_t(L.h) * 3);
        for (size_t i = 0, n = size_t(L.w) * size_t(L.h); i < n; i++) {
            unsigned a = px[i * 4 + 3];
            for (size_t c = 0; c < 3; c++) rgb[i * 3 + c] = (unsigned char)((px[i * 4 + c] * a + 255 * (255 - a) + 127) / 255);
        }
        ok = o.format == 1 ? stbi_write_jpg(path.c_str(), L.w, L.h, 3, rgb.data(), o.quality)
                           : stbi_write_bmp(path.c_str(), L.w, L.h, 3, rgb.data());
    }
    if (!ok) {
        err = "cannot write " + path;
        return false;
    }
    return true;
}
