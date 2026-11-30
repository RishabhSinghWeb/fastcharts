#!/usr/bin/env python3
# chain_seam.py BIN TMPDIR - not part of make: run it after touching the line shaders or the arrow level of detail.
# Needs Pillow. Exports a translucent solid chain (straight, quarter arc, straight, quarter arc,
# straight; one group) at several scales, offsets and widths and walks its centre line: a joint that leaves a gap
# shows as a lighter pixel, one that overlaps as a darker one. A clean chain has one colour all along, so the worst
# deviation printed at the end must be 0.
import sys, subprocess, os, math
from PIL import Image
binp, tmp = sys.argv[1], sys.argv[2]
K = 0.5522847
def build(width, r, off):
    pts = [("L", 0, 0, 70, 0), ("A", 70, 0, 70 + r, r, 1, 0, 0, 1), ("L", 70 + r, r, 70 + r, 80), ("A", 70 + r, 80, 70 + 2 * r, 80 + r, 0, 1, 1, 0), ("L", 70 + 2 * r, 80 + r, 200, 80 + r)]
    lines, path = ["fastchart 1"], []
    for p in pts:
        if p[0] == "L":
            _, x0, y0, x1, y1 = p
            c0 = (x0 + (x1 - x0) / 3, y0 + (y1 - y0) / 3); c1 = (x0 + (x1 - x0) * 2 / 3, y0 + (y1 - y0) * 2 / 3)
        else:
            _, x0, y0, x1, y1, ax, ay, bx, by = p
            c0 = (x0 + ax * K * r, y0 + ay * K * r); c1 = (x1 - bx * K * r, y1 - by * K * r)
        P = [(x0 + off, y0 + off), (c0[0] + off, c0[1] + off), (c1[0] + off, c1[1] + off), (x1 + off, y1 + off)]
        lines.append("arrow p0=%r,%r c0=%r,%r c1=%r,%r p1=%r,%r group=1 heads=none width=%g color=#1d4ed880" % (*P[0], *P[1], *P[2], *P[3], width))
        for i in range(200):
            t = i / 200; u = 1 - t
            path.append(tuple(u**3 * P[0][k] + 3 * u * u * t * P[1][k] + 3 * u * t * t * P[2][k] + t**3 * P[3][k] for k in (0, 1)))
    return "\n".join(lines) + "\n", path
worst = 0
for width, r, off in [(4, 10, 0), (4, 10, 0.37), (6, 6, 0.21), (3, 14, 0.5)]:
    doc, path = build(width, r, off)
    f = os.path.join(tmp, "seam.fchart"); open(f, "w").write(doc)
    for scale in (1, 1.7, 3, 4.3, 8):
        png = os.path.join(tmp, "seam.png")
        subprocess.run([binp, f, "-export", png, "-export-scale", str(scale), "-export-region", "-20,-20,260,140"], check=True, stdout=subprocess.DEVNULL)
        im = Image.open(png).convert("RGB"); px = im.load()
        vals = set(); bad = 0
        ref = None
        for (x, y) in path[40:-40]:   # skip the free ends
            X, Y = int((x + 20) * scale), int((y + 20) * scale)
            if width * scale < 3: continue
            c = px[X, Y]
            if ref is None: ref = c
            d = max(abs(c[k] - ref[k]) for k in range(3))
            worst = max(worst, d); bad += d > 2
        print(f"width {width} r {r} off {off} scale {scale}: centre colour {ref}, pixels off by more than 2 levels: {bad}")
print("worst deviation along the centre line:", worst)
sys.exit(1 if worst > 0 else 0)
