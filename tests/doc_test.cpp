// doc_test.cpp - self-checks for the document model: text format round trip, parsing, undo, paste.
#include "../src/doc.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            return 1;                                                    \
        }                                                                \
    } while (0)

int main() {
    // generated document survives save format round trip byte for byte
    Doc a;
    a.generate(2000);
    CHECK(a.nBoxes == 2000 && a.nArrows == 2000);
    std::string s1 = a.serialize(false);
    Doc b;
    ParseStats st = b.parse(s1.data(), s1.size(), nullptr, nullptr);
    CHECK(st.bad == 0 && st.boxes == 2000 && st.arrows == 2000);
    CHECK(b.serialize(false) == s1);

    // hand-written or generated input: defaults, escapes, auto-routed arrow, bad line reported
    const char* t =
        "box id=1 x=0 y=0 text=\"CEO\\nJane \\\"J\\\" Doe\"\n"
        "box id=2 x=0 y=200 fill=#fc0\n"
        "arrow from=1 to=2\n"
        "bogus line\n";
    Doc c;
    st = c.parse(t, strlen(t), nullptr, nullptr);
    CHECK(st.boxes == 2 && st.arrows == 1 && st.bad == 1 && st.firstBad == 4);
    CHECK(c.texts[0] == "CEO\nJane \"J\" Doe");
    CHECK(c.boxes[1].fill == rgba(0xff, 0xcc, 0x00));
    const Arrow& ar = c.arrows[0];
    CHECK(ar.from == 0 && ar.to == 1);
    CHECK(ar.p0x == 80 && ar.p0y == 60 && ar.p1x == 80 && ar.p1y == 200);  // bottom center -> top center
    CHECK(trimEnd(ar) > 0.8f && trimEnd(ar) < 1.f && trimStart(ar) == 0);  // default: head at the end only
    CHECK(ar.flags & F_HEAD1 && !(ar.flags & F_HEAD0));

    // move drags the attached arrow end; delete detaches; undo/redo restore exactly
    c.setSelBox(0, true);
    MoveSet ms;
    c.beginMove(ms, "move", false);
    c.endMove(ms, 10, 5);
    CHECK(c.boxes[0].x == 10 && c.arrows[0].p0x == 90 && c.arrows[0].p0y == 65);
    c.setSelBox(1, true);
    c.deleteSelected();
    CHECK(c.nBoxes == 0 && c.arrows[0].from == -1 && c.arrows[0].to == -1);
    CHECK(c.undo());
    CHECK(c.nBoxes == 2 && c.arrows[0].from == 0 && c.arrows[0].to == 1);
    CHECK(c.undo());
    CHECK(c.boxes[0].x == 0 && c.arrows[0].p0x == 80);
    CHECK(c.redo() && c.boxes[0].x == 10);
    c.beginUndo("add");
    c.addBox(Box{0, 0, 10, 10, DEF_FILL, DEF_TEXT, DEF_FONT, 0}, "x");
    c.endUndo();
    CHECK(c.nBoxes == 3 && !c.canRedo());
    CHECK(c.undo() && c.nBoxes == 2);
    CHECK(c.redo() && c.nBoxes == 3 && c.texts[2] == "x");

    // locked boxes do not move or delete
    c.clearSelection();
    c.setSelBox(2, true);
    c.lockSelected(true);
    c.beginMove(ms, "move", false);
    CHECK(ms.boxes.empty());
    c.endMove(ms, 0, 0);
    c.deleteSelected();
    CHECK(c.nBoxes == 3);

    // copy/paste of a selection keeps the attachment between the copied boxes
    c.clearSelection();
    c.setSelBox(0, true);
    c.setSelBox(1, true);
    c.setSelArrow(0, true);
    std::string clip = c.serialize(true);
    std::vector<uint32_t> nb, na;
    st = c.parse(clip.data(), clip.size(), &nb, &na);
    CHECK(nb.size() == 2 && na.size() == 1 && c.arrows[na[0]].from == int32_t(nb[0]));

    // the internal clipboard keeps attachments and groups, and pastes as new objects
    c.clearSelection();
    c.setSelBox(0, true);
    c.setSelBox(1, true);
    c.setSelArrow(0, true);
    c.groupSelected();
    Clip cl;
    c.copySelected(cl);
    CHECK(cl.boxes.size() == 2 && cl.arrows.size() == 1 && cl.arrows[0].from == 0 && cl.arrows[0].to == 1);
    nb.clear(), na.clear();
    c.beginUndo("paste");
    c.paste(cl, 100, 0, nb, na);
    CHECK(c.endUndo());
    const Arrow& pa = c.arrows[na[0]];
    CHECK(pa.from == int32_t(nb[0]) && pa.to == int32_t(nb[1]) && pa.p0x == c.arrows[0].p0x + 100);
    CHECK(c.boxGroup[nb[0]] != 0 && c.boxGroup[nb[0]] != c.boxGroup[0] && c.boxGroup[nb[0]] == c.arrowGroup[na[0]]);
    CHECK(cl.serialize().find("arrow id=3 from=1") != std::string::npos);
    CHECK(c.undo() && c.nBoxes == 5);

    // alignment and arrowheads round-trip; both heads trim both line ends
    const char* t2 =
        "box id=1 x=0 y=0 align=left valign=bottom text=\"[b]Head[/b]\\n[size=30]big[/size] [color=#c00]red[/color]\"\n"
        "arrow p0=0,0 c0=50,0 c1=50,100 p1=100,100 heads=both\n"
        "arrow p0=0,0 p1=100,0 heads=none\n";
    Doc e;
    st = e.parse(t2, strlen(t2), nullptr, nullptr);
    CHECK(st.bad == 0 && boxAlign(e.boxes[0].flags) == AL_LEFT && boxVAlign(e.boxes[0].flags) == VA_BOTTOM);
    CHECK(trimStart(e.arrows[0]) > 0 && trimEnd(e.arrows[0]) < 1 && trimStart(e.arrows[1]) == 0 && trimEnd(e.arrows[1]) == 1);
    std::string s2 = e.serialize(false);
    CHECK(s2.find("align=left valign=bottom") != std::string::npos && s2.find("heads=both") != std::string::npos &&
          s2.find("heads=none") != std::string::npos);
    Doc f;
    f.parse(s2.data(), s2.size(), nullptr, nullptr);
    CHECK(f.serialize(false) == s2);

    // rich text tags
    CHECK(textMaxSize(e.texts[0], 14) == 30 && textMaxSize("plain [x] [[size=40]", 14) == 14);
    const char* tg = "[color=#00ff00]";
    TextTag tt = parseTag(tg, tg + strlen(tg));
    CHECK(tt.kind == TextTag::Color && tt.color == rgba(0, 255, 0) && tt.len == strlen(tg));
    CHECK(parseTag("[nope]", "[nope]" + 6).kind == TextTag::None);

    // rich text model of the in-place editor: lines are self-contained, '[' escaped only where it would be a tag
    RichText rt;
    rt.insert(0, "heading\narst\n\narst", RichStyle{});
    CHECK(rt.align.size() == 4 && rt.lineOf(8) == 1);
    for (size_t i = 0; i < 7; i++) rt.style[i] = RichStyle{rgba(255, 0, 0), 0, true};
    rt.align = {AL_CENTER + 1, AL_LEFT + 1, AL_LEFT + 1, AL_LEFT + 1};
    CHECK(rt.markup() == "[center][b][color=#ff0000]heading[/b][/color]\n[left]arst\n[left]\n[left]arst");
    RichText r2 = RichText::parse(rt.markup());
    CHECK(r2.text == rt.text && r2.style == rt.style && r2.align == rt.align);
    rt.erase(7, 12);  // join "heading" and "arst": the first line keeps its alignment
    CHECK(rt.text == "heading\n\narst" && rt.align.size() == 3 && rt.align[0] == AL_CENTER + 1);
    rt.insert(7, "\nx", RichStyle{0, 20, false});
    CHECK(rt.align.size() == 4 && rt.align[1] == AL_CENTER + 1 && rt.markup().find("[size=20]x[/size]\n") != std::string::npos);
    RichText lit;
    lit.insert(0, "[b] [y] [[ [", RichStyle{});
    CHECK(lit.markup() == "[[b] [y] [[[ [" && RichText::parse(lit.markup()).text == lit.text);
    RichText old = RichText::parse("[b]a\nb[/b] [size=30]c");  // tags left open across lines
    CHECK(old.text == "a\nb c" && old.style[2].bold && !old.style[3].bold && old.style[4].size == 30);
    CHECK(old.markup() == "[b]a[/b]\n[b]b[/b] [size=30]c[/size]");

    // italic and mono: tags nest with the others in any order and survive the editor's model
    const char* ti2 = "[i]";
    CHECK(parseTag(ti2, ti2 + 3).kind == TextTag::Italic && parseTag("[/m]", "[/m]" + 4).kind == TextTag::MonoEnd);
    RichText im0 = RichText::parse("a [i]b [m]c[/i] d[/m] [b][i][color=#ff0000]e[/color][/i][/b] [m][size=9]f[/size][/m]");
    CHECK(im0.text == "a b c d e f");
    CHECK(!im0.style[0].italic && im0.style[2].italic && !im0.style[2].mono && im0.style[4].italic && im0.style[4].mono);
    CHECK(!im0.style[6].italic && im0.style[6].mono && !im0.style[7].mono);
    CHECK(im0.style[8].bold && im0.style[8].italic && im0.style[8].color == rgba(255, 0, 0) && im0.style[10].mono && im0.style[10].size == 9);
    std::string imk = im0.markup();
    CHECK(imk == "a [i]b [m]c[/i] d[/m] [b][i][color=#ff0000]e[/b][/i][/color] [m][size=9]f[/m][/size]");
    RichText im1 = RichText::parse(imk);
    CHECK(im1.text == im0.text && im1.style == im0.style && im1.markup() == imk);
    im1.insert(4, "\nx", im1.style[4]);  // a new line inside italic mono: both lines carry their own tags
    CHECK(im1.markup().find("a [i]b [/i]\n[i][m]xc[/i] d[/m] ") == 0);
    CHECK(textMaxSize(imk, 14) == 14);

    // drawing order: swap with the nearest overlapping box, arrows follow, undo restores
    const char* tz = "box id=1 x=0 y=0 text=\"a\"\nbox id=2 x=50 y=20 text=\"b\"\nbox id=3 x=500 y=0\narrow from=1 to=3\n";
    Doc z;
    z.parse(tz, strlen(tz), nullptr, nullptr);
    CHECK(z.overlapNeighbor(0, 1, false) == 1 && z.overlapNeighbor(1, -1, false) == 0 && z.overlapNeighbor(2, -1, false) == -1);
    z.beginUndo("z");
    z.swapBoxes(0, 1);
    z.endUndo();
    CHECK(z.texts[1] == "a" && z.texts[0] == "b" && z.boxes[1].x == 0 && z.arrows[0].from == 1);
    CHECK(z.undo() && z.texts[0] == "a" && z.boxes[0].x == 0 && z.arrows[0].from == 0);

    // keyboard navigation: nearest box in a direction (diagonals too), free-space test
    const char* tn = "box id=1 x=0 y=0\nbox id=2 x=300 y=0\nbox id=3 x=0 y=200\nbox id=4 x=300 y=200\nbox id=5 x=1000 y=0\n";
    Doc nv;
    nv.parse(tn, strlen(tn), nullptr, nullptr);
    CHECK(nv.nearestBoxToward(0, 1, 0) == 1 && nv.nearestBoxToward(0, 0, 1) == 2 && nv.nearestBoxToward(0, 1, 1) == 3);
    CHECK(nv.nearestBoxToward(0, -1, 0) == -1 && nv.nearestBoxToward(3, -1, -1) == 0 && nv.nearestBoxToward(0, 1, 0, 1) == 3 && nv.nearestBoxToward(1, 1, 0) == 4);
    CHECK(nv.anyBoxIn({10, 10, 20, 20}) && !nv.anyBoxIn({500, 500, 600, 600}));

    // keyboard-made arrows (auto=1) pick their sides again when a box moves, and bend around boxes in the way
    const char* ta = "box id=1 x=0 y=0\nbox id=2 x=400 y=0\nbox id=3 x=0 y=170\narrow from=1 to=2 auto=1\n";
    Doc au;
    au.parse(ta, strlen(ta), nullptr, nullptr);
    auto side = [](uint32_t anc) { float u, v; unpackAnchor(anc, u, v); return int(u * 2 + 0.5f) * 10 + int(v * 2 + 0.5f); };
    CHECK((au.arrows[0].flags & F_AUTO) && side(au.arrows[0].fromAnchor) == 21 && side(au.arrows[0].toAnchor) == 1);
    CHECK(au.serialize(false).find(" auto=1") != std::string::npos);
    au.translate({1}, {0}, -400, 400);  // box 2 now under box 1, box 3 between them
    const Arrow& aa = au.arrows[0];
    bool through = false;
    for (int k = 1; k < 16; k++) {
        float t = k / 16.f, u = 1 - t;
        float x = u * u * u * aa.p0x + 3 * u * u * t * aa.c0x + 3 * u * t * t * aa.c1x + t * t * t * aa.p1x;
        float y = u * u * u * aa.p0y + 3 * u * u * t * aa.c0y + 3 * u * t * t * aa.c1y + t * t * t * aa.p1y;
        through |= x > 0 && x < 160 && y > 170 && y < 230;
    }
    CHECK(!through && aa.from == 0 && aa.to == 1);
    au.translate({2}, {}, 1000, 0);  // out of the way: plain top/bottom again
    au.translate({1}, {0}, 0, 0);
    CHECK(side(au.arrows[0].fromAnchor) == 12 && side(au.arrows[0].toAnchor) == 10);
    au.arrows[0].flags &= ~F_AUTO;  // reshaped by hand: keeps its sides
    au.translate({1}, {0}, 400, -400);
    CHECK(side(au.arrows[0].fromAnchor) == 12);

    // box styles: keys round-trip (defaults omitted), a border color alone is 1 unit wide, plain boxes stay style 0;
    // paste into another document, the clipboard text, undo and delete keep them
    const char* ts =
        "box id=1 x=0 y=0 fill=#11223380 radius=12 border=#445566 bw=2.5\n"
        "box id=2 x=200 y=0 border=#ff000080\n"
        "box id=3 x=400 y=0 fill=#00000000 bw=0\n"
        "box id=4 x=600 y=0 radius=0\n"
        "box id=5 x=800 y=0 radius=12 border=#445566 bw=2.5\n";
    Doc sd;
    st = sd.parse(ts, strlen(ts), nullptr, nullptr);
    CHECK(st.bad == 0 && st.boxes == 5 && sd.styles.size() == 4);
    CHECK(boxStyle(sd.boxes[0].flags) == 1 && boxStyle(sd.boxes[4].flags) == 1 && boxStyle(sd.boxes[3].flags) == 0);
    CHECK(sd.styleOf(sd.boxes[0]).radius == 12 && sd.styleOf(sd.boxes[0]).bw == 2.5f && sd.styleOf(sd.boxes[0]).border == rgba(0x44, 0x55, 0x66));
    CHECK(sd.styleOf(sd.boxes[1]).hasBorder && sd.styleOf(sd.boxes[1]).bw == 1 && sd.styleOf(sd.boxes[2]).bw == 0);
    CHECK(sd.boxes[0].fill == rgba(0x11, 0x22, 0x33, 0x80) && (sd.boxes[0].flags & F_ALIVE));
    std::string ss = sd.serialize(false);
    CHECK(ss.find("fill=#11223380 radius=12 border=#445566 bw=2.5") != std::string::npos);
    CHECK(ss.find("x=200 y=0 w=160 h=60 border=#ff000080\n") != std::string::npos && ss.find("fill=#00000000 bw=0") != std::string::npos);
    CHECK(ss.find("x=600 y=0 w=160 h=60\n") != std::string::npos);
    Doc sd2;
    sd2.parse(ss.data(), ss.size(), nullptr, nullptr);
    CHECK(sd2.serialize(false) == ss);
    sd.refitChunks(), a.refitChunks();
    CHECK(sd.boxChunkStyled[0] == 1 && a.boxChunkStyled[0] == 0);
    sd.setSelBox(0, true), sd.setSelBox(2, true);
    Clip sc;
    sd.copySelected(sc);
    CHECK(sc.styles.size() == 3 && boxStyle(sc.boxes[0].flags) == 1 && boxStyle(sc.boxes[1].flags) == 2);
    CHECK(sc.serialize().find("radius=12 border=#445566 bw=2.5") != std::string::npos);
    Doc sd3;  // another document: its own table, other indices
    BoxStyle five;
    five.radius = 5;
    sd3.styleId(five);
    nb.clear(), na.clear();
    sd3.beginUndo("paste");
    sd3.paste(sc, 10, 0, nb, na);
    sd3.endUndo();
    CHECK(boxStyle(sd3.boxes[nb[0]].flags) == 2 && sd3.styleOf(sd3.boxes[nb[0]]) == sd.styleOf(sd.boxes[0]));
    CHECK(sd3.styleOf(sd3.boxes[nb[1]]).bw == 0 && sd3.boxes[nb[1]].fill == 0);
    CHECK(sd3.undo() && sd3.redo() && sd3.styleOf(sd3.boxes[nb[0]]).radius == 12);
    sd.deleteSelected();
    CHECK(sd.nBoxes == 3 && sd.undo() && sd.serialize(false) == ss);
    std::string sel = (sd.clearSelection(), sd.setSelBox(1, true), sd.serialize(true));
    CHECK(sel.find("border=#ff000080") != std::string::npos);

    // text layout keys: pad, lh, wrap (defaults 6, natural, on are not written)
    const char* tl = "box id=1 pad=0 lh=1.5 wrap=0 text=\"a\"\nbox id=2 pad=6 wrap=1\nbox id=3 pad=12.5\nbox id=4 lh=0\n";
    Doc ld;
    st = ld.parse(tl, strlen(tl), nullptr, nullptr);
    CHECK(st.bad == 1 && st.firstBad == 4 && ld.styles.size() == 3 && boxStyle(ld.boxes[1].flags) == 0);
    CHECK(ld.styleOf(ld.boxes[0]).pad == 0 && ld.styleOf(ld.boxes[0]).lh == 1.5f && ld.styleOf(ld.boxes[0]).noWrap == 1);
    CHECK(ld.styleOf(ld.boxes[2]).pad == 12.5f && ld.styleOf(ld.boxes[2]).lh == 0 && !ld.styleOf(ld.boxes[2]).noWrap);
    std::string ls = ld.serialize(false);
    CHECK(ls.find(" pad=0 lh=1.5 wrap=0 text=\"a\"") != std::string::npos && ls.find("h=60 pad=12.5\n") != std::string::npos);
    Doc ld2;
    ld2.parse(ls.data(), ls.size(), nullptr, nullptr);
    CHECK(ld2.serialize(false) == ls);

    // images: path (quoted, may hold spaces and quotes) and fit round-trip; fit alone is no style; paths resolve
    // against the file's folder
    const char* ti = "box id=1 img=\"pics/a b \\\"1\\\".png\" fit=cover\nbox id=2 img=logo.png\nbox id=3 fit=stretch\nbox id=4 img=/abs/x.jpg fit=nope\n";
    Doc im;
    st = im.parse(ti, strlen(ti), nullptr, nullptr);
    CHECK(st.bad == 1 && st.firstBad == 4 && im.styles.size() == 4 && boxStyle(im.boxes[2].flags) == 0);
    CHECK(im.styleOf(im.boxes[0]).img == "pics/a b \"1\".png" && im.styleOf(im.boxes[0]).fit == FIT_COVER && im.styleOf(im.boxes[1]).fit == FIT_CONTAIN);
    im.baseDir = "/charts/x";
    CHECK(im.imagePath(im.styleOf(im.boxes[1])) == "/charts/x/logo.png" && im.imagePath(im.styleOf(im.boxes[3])) == "/abs/x.jpg");
    CHECK(im.imagePath(im.styleOf(im.boxes[2])).empty());
    std::string is = im.serialize(false);
    CHECK(is.find(" img=\"pics/a b \\\"1\\\".png\" fit=cover\n") != std::string::npos && is.find(" img=\"logo.png\"\n") != std::string::npos);
    Doc im2;
    im2.parse(is.data(), is.size(), nullptr, nullptr);
    CHECK(im2.serialize(false) == is);
    im.refitChunks();
    CHECK(im.boxChunkFont[0] == DEF_FONT);  // an image box without text still counts for text culling (its path may show)

    // document font: a `doc font=NAME` line belongs to the file (load keeps it, save writes it after the header);
    // pasted text with such a line does not change the document
    const char* tf = "fastchart 1\ndoc font=Inter\nbox id=1 text=\"a\"\n";
    Doc fd;
    st = fd.parse(tf, strlen(tf), nullptr, nullptr);
    CHECK(st.bad == 0 && st.boxes == 1 && st.hasFont && st.font == "Inter" && fd.font.empty());
    CHECK(fd.serialize(false).find("doc ") == std::string::npos);
    std::string fpath = "build/doc_test_font.fchart", ferr;
    for (const char* nm : {"Inter", "Noto Sans"}) {
        fd.font = nm;
        CHECK(fd.save(fpath, ferr));
        Doc fl;
        CHECK(fl.load(fpath, ferr, &st) && fl.font == nm && fl.baseDir == "build" && fl.nBoxes == 1);
        CHECK(fl.serialize(false) == fd.serialize(false) && fl.serialize(true).find("doc ") == std::string::npos);
    }
    CHECK(fd.serialize(false).find("fastchart 1\ndoc font=\"Noto Sans\"\nbox ") == 0);
    fd.font = "Inter";
    CHECK(fd.serialize(false).find("fastchart 1\ndoc font=Inter\nbox ") == 0);
    const char* tb = "doc font=Inter size=3\nbox id=1\n";
    Doc fb;
    st = fb.parse(tb, strlen(tb), nullptr, nullptr);
    CHECK(st.bad == 1 && st.firstBad == 1 && st.boxes == 1);

    // arrow patterns: dash=1 dashed, dash=2 dotted, kept by the clipboard, paste and undo; other values are bad
    const char* td = "arrow p0=0,0 p1=100,0 dash=1\narrow p0=0,10 p1=100,10 dash=2 heads=none\narrow p0=0,20 p1=100,20 dash=0\narrow p0=0,30 p1=100,30 dash=3\n";
    Doc dd;
    st = dd.parse(td, strlen(td), nullptr, nullptr);
    CHECK(st.arrows == 4 && st.bad == 1 && st.firstBad == 4);
    CHECK(arrowDash(dd.arrows[0].flags) == DASH_DASHED && arrowDash(dd.arrows[1].flags) == DASH_DOTTED && arrowDash(dd.arrows[2].flags) == 0);
    CHECK((dd.arrows[0].flags & (F_ALIVE | F_HEAD1 | F_AUTO)) == (F_ALIVE | F_HEAD1));
    std::string ds = dd.serialize(false);
    CHECK(ds.find(" dash=1\n") != std::string::npos && ds.find("heads=none dash=2\n") != std::string::npos && ds.find("dash=0") == std::string::npos);
    Doc dd2;
    dd2.parse(ds.data(), ds.size(), nullptr, nullptr);
    CHECK(dd2.serialize(false) == ds);
    dd.selectAll();
    Clip dc;
    dd.copySelected(dc);
    nb.clear(), na.clear();
    dd.beginUndo("paste");
    dd.paste(dc, 0, 100, nb, na);
    dd.endUndo();
    CHECK(na.size() == 4 && arrowDash(dd.arrows[na[1]].flags) == DASH_DOTTED && dc.serialize().find("dash=1") != std::string::npos);
    dd.clearSelection(), dd.setSelArrow(0, true);
    dd.deleteSelected();
    CHECK(dd.undo() && arrowDash(dd.arrows[0].flags) == DASH_DASHED);

    // chains: arrows of one group that continue each other are one line. A dashed chain carries one pattern:
    // each piece starts where the one before stopped, and the last one ends on a dash
    const char* tc =
        "arrow p0=0,0 c0=10,0 c1=20,0 p1=33,0 group=1 dash=1 heads=none\n"
        "arrow p0=33,0 c0=38.5,0 c1=43,4.5 p1=43,10 group=1 dash=1 heads=none\n"
        "arrow p0=43,10 c0=43,30 c1=43,50 p1=43,77 group=1 dash=1\n"
        "arrow p0=0,100 c0=10,100 c1=20,100 p1=30,100 group=2 dash=2 heads=none\n"
        "arrow p0=30,100 c0=40,100 c1=50,100 p1=61,100 group=2 dash=2 heads=none\n"
        "arrow p0=0,200 p1=30,200 group=3 dash=1\n"                 // a head at the joint: two arrows
        "arrow p0=30,200 p1=60,200 group=3 dash=1\n"
        "arrow p0=0,300 p1=30,300 group=4 dash=1 heads=none\n"      // different widths: two arrows
        "arrow p0=30,300 p1=60,300 group=4 dash=1 width=3 heads=none\n"
        "arrow p0=0,400 p1=30,400 dash=1 heads=none\n"              // no group
        "arrow p0=30,400 p1=60,400 dash=1 heads=none\n"
        "arrow p0=0,500 p1=30,500 group=5 heads=none\n"             // solid chain: linked, no phase
        "arrow p0=30,500 p1=60,500 group=5\n";
    Doc cd;
    st = cd.parse(tc, strlen(tc), nullptr, nullptr);
    CHECK(st.bad == 0 && st.arrows == 13);
    std::vector<int32_t> cn;
    std::vector<uint8_t> cf;
    cd.arrowChains(cn, cf);
    CHECK(cn[0] == 1 && cn[1] == 2 && cn[2] == -1 && cf[0] && !cf[1] && !cf[2] && cn[3] == 4 && cn[11] == 12);
    CHECK(cn[5] == -1 && cn[7] == -1 && cn[9] == -1 && cf[6] && cf[8] && cf[10]);
    cd.refitChunks();
    auto phase = [&](int i) { return double(cd.arrows[i].flags >> 16) / 65536.0; };
    auto near1 = [](double a, double b) { double d = std::fabs(a - b); return d < 2e-3 || std::fabs(d - 1) < 2e-3; };  // phases wrap
    for (int i : {0, 1, 2, 3, 4}) CHECK(cd.arrows[i].flags & F_DASH_PHASE);
    for (int i : {5, 6, 7, 8, 9, 10, 11, 12}) CHECK(!(cd.arrows[i].flags & F_DASH_PHASE) && (cd.arrows[i].flags >> 16) == 0);
    double per = 5 * DEF_WIDTH, l0 = arrowLength(cd.arrows[0], 0, 1), l1 = arrowLength(cd.arrows[1], 0, 1);
    double l2 = arrowLength(cd.arrows[2], 0, trimEnd(cd.arrows[2]));
    CHECK(std::fabs(l0 - 33) < 1e-3 && std::fabs(l1 - 15.708) < 0.02 && l2 < 67 && l2 > 50);  // a quarter circle of radius 10
    CHECK(near1(phase(1), std::fmod(phase(0) + l0 / per, 1.0)) && near1(phase(2), std::fmod(phase(1) + l1 / per, 1.0)));
    CHECK(near1(std::fmod(phase(2) + l2 / per, 1.0), 3 * DEF_WIDTH / per));  // the chain ends where a dash ends
    double dper = 2 * DEF_WIDTH;  // dotted: the last dot's center is half a width before the end
    CHECK(near1(phase(4), std::fmod(phase(3) + 30 / dper, 1.0)) && near1(std::fmod(phase(4) + (31 - 0.5 * DEF_WIDTH) / dper, 1.0), 0.5 * DEF_WIDTH / dper));
    std::string cs = cd.serialize(false);  // derived: files do not carry the phase, loading finds it again
    Doc cd2;
    cd2.parse(cs.data(), cs.size(), nullptr, nullptr);
    cd2.refitChunks();
    CHECK(cd2.serialize(false) == cs && cd2.arrows[1].flags == cd.arrows[1].flags && cs.find("phase") == std::string::npos);
    cd.clearSelection(), cd.setSelArrow(1, true);  // the arc goes: the two straight pieces no longer meet
    cd.deleteSelected();
    cd.refitChunks();
    CHECK(!(cd.arrows[0].flags & F_DASH_PHASE) && !(cd.arrows[2].flags & F_DASH_PHASE) && (cd.arrows[3].flags & F_DASH_PHASE));
    CHECK(cd.undo());
    cd.refitChunks();
    CHECK(cd.arrows[0].flags == cd2.arrows[0].flags && cd.arrows[2].flags == cd2.arrows[2].flags);
    cd.clearSelection(), cd.setSelArrow(3, true), cd.setSelArrow(4, true);
    cd.ungroupSelected();
    cd.refitChunks();
    CHECK(!(cd.arrows[3].flags & F_DASH_PHASE) && !(cd.arrows[4].flags & F_DASH_PHASE));

    puts("doc_test: ok");
    return 0;
}
