// export.h - image export of the document: options, size before export, file writers (PNG, JPG, BMP, TGA).
// The pixels come from render.cpp renderImage(); this file maps options to the layout and to render params.
#pragma once
#include <cstdint>
#include <string>

#include "doc.h"
#include "render.h"

inline constexpr const char* EXPORT_FORMATS[] = {"PNG", "JPG", "BMP", "TGA", "SVG"};
inline constexpr const char* EXPORT_EXT[] = {".png", ".jpg", ".bmp", ".tga", ".svg"};
inline constexpr double EXPORT_MAX_MPX = 1000;  // larger images are refused: the whole image is held in memory

struct ExportOpts {
    int format = 0;       // index into EXPORT_FORMATS
    int area = 0;         // 0 whole diagram plus 5% margin on each side, 1 the visible view
    int scale = 0;        // 0 1x, 1 2x, 2 4x: output px per canvas unit (2x: each unit becomes 2 x 2 px)
    int aa = 2;           // 0 off (hard edges), 1 2x2, 2 4x4 samples per output px
    int quality = 90;     // JPG 1..100 (bit rate)
    int compression = 8;  // PNG zlib level 0..9: lossless either way
    int background = 0;   // 0 canvas color, 1 white, 2 transparent (PNG and TGA; JPG and BMP get white), 3 bgColor
    uint32_t bgColor = rgba(255, 255, 255);  // background 3: picked with the Export window's color swatch
    int grid = 0;         // 1: draw the grid
};

struct ExportLayout {
    bool empty = false;    // nothing to export
    bool tooBig = false;   // more than EXPORT_MAX_MPX
    double x0 = 0, y0 = 0; // canvas point at the top-left output px
    double perUnit = 1;    // output px per canvas unit
    int w = 0, h = 0;      // output size in px
    int ss = 1;            // samples per output px side
    double mpx() const { return double(w) * h / 1e6; }
};

ExportLayout exportLayout(Doc& d, const ExportOpts& o, const View& view);
// Command line export: `scale` output px per canvas unit; region = x, y, w, h in canvas units, or null for the whole
// diagram with `margin` units around it (margin < 0: 5% of each side, as the Export window does); 4 x 4 samples per px.
ExportLayout exportRegion(Doc& d, double scale, const double* region, double margin, int format);
// Path with a known image extension sets o.format; otherwise the format's extension is appended. Returns the final path.
std::string exportResolve(const std::string& path, ExportOpts& o);
// Renders and writes the file. screen = the on-screen render params (quality profile applied); its bg is the canvas color.
bool exportWrite(Doc& d, const ExportLayout& L, const ExportOpts& o, const RenderParams& screen, const std::string& path, std::string& err);
// svg.cpp: vector export with the background already set in p (p.transparent omits it)
bool svgWrite(Doc& d, const ExportLayout& L, const ExportOpts& o, const RenderParams& p, const std::string& path, std::string& err);
