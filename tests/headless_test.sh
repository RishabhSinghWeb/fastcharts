#!/bin/sh
# Headless modes: -export (PNG, JPG, SVG, region, list), -measure, exit codes; nothing may appear in the config or
# data folders. Run from the repository root (make uitest does).
set -e
T=build/headless
rm -rf $T
mkdir -p $T
export XDG_CONFIG_HOME=$PWD/$T/xdg/config XDG_DATA_HOME=$PWD/$T/xdg/data
F=examples/orgchart.fchart
fail() { echo "headless_test: FAIL: $1"; exit 1; }

./fastchart $F -export $T/a.png > $T/out.txt || fail "export exit code"
grep -q "^wrote $T/a.png 1408x418\$" $T/out.txt || fail "export report: $(cat $T/out.txt)"
[ "$(head -c 4 $T/a.png | tail -c 3)" = PNG ] || fail "not a PNG"
./fastchart $F -export $T/b.jpg -export-scale 0.5 -export-region 0,0,400,200 -export-bg '#102030' | grep -q " 200x100\$" || fail "region x scale size"
./fastchart $F -export $T/c.svg -export-margin 0 -export-bg transparent > /dev/null || fail "svg exit code"
grep -q '<svg' $T/c.svg || fail "not an SVG"
grep -q '<rect x="0" y="0" width="1280"' $T/c.svg && fail "svg background despite transparent"
printf '# two tiles and an overview\n%s/t 1.png 2 0 0 100 50\n%s/t2.png 1 100 0 100 50\n%s/all.png 0.25\n' $T $T $T > $T/list.txt
./fastchart $F -export-list $T/list.txt > $T/out.txt || fail "list exit code"
[ "$(wc -l < $T/out.txt)" = 3 ] && grep -q "t 1.png 200x100\$" $T/out.txt && grep -q "all.png 352x105\$" $T/out.txt || fail "list report: $(cat $T/out.txt)"

./fastchart $F -export /nonexistent-dir/x.png > /dev/null 2>&1 && fail "unwritable path must exit 1"
./fastchart $T/missing.fchart -export $T/x.png > /dev/null 2>&1 && fail "missing input must exit 1"
./fastchart $F -export $T/x.png -export-scale 9 > /dev/null 2>&1 && fail "scale out of range must exit 1"
./fastchart $F -export $T/x.png -no-such-flag 1 > /dev/null 2>&1 && fail "unknown flag must exit 1"

# -measure: id x y w h textW textH lines, tab separated, one line per box with text; overflow shows as textW > w
printf 'fastchart 1\nbox id=7 x=1 y=2 w=40 h=20 wrap=0 pad=0 text="a line that cannot fit in forty units"\nbox id=8 w=300 h=100 text="fits\\nin two"\nbox id=9\nbox w=300 h=100 lh=2 size=10 pad=5 text="x"\n' > $T/m.fchart
./fastchart $T/m.fchart -measure > $T/m.tsv || fail "measure exit code"
[ "$(wc -l < $T/m.tsv)" = 3 ] || fail "measure line count"
awk -F'\t' 'NF != 8 { exit 1 }
    NR == 1 && !($1 == 7 && $2 == 1 && $3 == 2 && $4 == 40 && $5 == 20 && $6 > 200 && $8 == 1) { exit 1 }
    NR == 2 && !($1 == 8 && $6 < 300 && $7 < 100 && $8 == 2) { exit 1 }
    NR == 3 && !($1 == -4 && $7 == 30 && $8 == 1) { exit 1 }' $T/m.tsv || fail "measure values: $(cat $T/m.tsv)"

# images: relative to the .fchart, embedded in the SVG; a missing one is a placeholder, not an error
mkdir -p $T/pics && cp examples/img/mark.png "$T/pics/a mark.png"
printf 'fastchart 1\nbox id=1 w=200 h=100 radius=10 bw=0 img="pics/a mark.png" fit=cover\nbox id=2 x=220 w=200 h=100 bw=0 img="pics/none.jpg"\n' > $T/i.fchart
./fastchart $T/i.fchart -export $T/i.svg > /dev/null || fail "image svg exit code"
[ "$(grep -c 'preserveAspectRatio="xMidYMid slice" clip-path="url(#fc0)" href="data:image/png;base64,iVBOR' $T/i.svg)" = 1 ] || fail "svg image"
grep -q '>pics/none.jpg</text>' $T/i.svg || fail "svg placeholder"
./fastchart $T/i.fchart -export $T/i.png | grep -q " 462x110\$" || fail "image png"

# document font: Inter has its own metrics; an unknown font warns and falls back, still exit 0
printf 'fastchart 1\ndoc font=Inter\nbox id=1 w=400 text="AVATAR To Ty We"\n' > $T/f1.fchart
printf 'fastchart 1\nbox id=1 w=400 text="AVATAR To Ty We"\n' > $T/f2.fchart
printf 'fastchart 1\ndoc font=NoSuchFont\nbox id=1 w=400 text="AVATAR To Ty We"\n' > $T/f3.fchart
W1=$(./fastchart $T/f1.fchart -measure 2> $T/err.txt | cut -f6); [ -s $T/err.txt ] && fail "Inter: $(cat $T/err.txt)"
W2=$(./fastchart $T/f2.fchart -measure | cut -f6)
W3=$(./fastchart $T/f3.fchart -measure 2> $T/err.txt | cut -f6) || fail "unknown font exit code"
grep -q "NoSuchFont" $T/err.txt || fail "unknown font warning"
[ "$W2" = "$W3" ] || fail "unknown font must measure as the default ($W2 vs $W3)"
[ -n "$W1" ] && [ "$W1" != "$W2" ] || fail "Inter must measure differently from the default ($W1 vs $W2)"
./fastchart $T/f1.fchart -export $T/f1.svg > /dev/null && grep -q "font-family=\"'Inter', DejaVu Sans" $T/f1.svg || fail "svg font"
./fastchart $T/f1.fchart -export $T/f1.png > /dev/null || fail "Inter png"

# arrow patterns reach the SVG: dashes fitted to the length, dots as round caps
printf 'fastchart 1\narrow p0=0,0 p1=100,0 dash=1 heads=none\narrow p0=0,20 p1=100,20 dash=2 heads=none\n' > $T/d.fchart
./fastchart $T/d.fchart -export $T/d.svg > /dev/null || fail "dash svg exit code"
grep -q 'stroke-dasharray="6 4.4"' $T/d.svg && grep -q 'stroke-linecap="round" stroke-dasharray="0 3.92" stroke-dashoffset="-1"' $T/d.svg || fail "dash svg: $(grep path $T/d.svg)"

# a chain (pieces of one group that continue each other) is one path in the SVG, with one dash pattern
printf 'fastchart 1\narrow p0=0,0 c0=10,0 c1=20,0 p1=30,0 group=1 dash=1 heads=none\narrow p0=30,0 c0=35.5,0 c1=40,4.5 p1=40,10 group=1 dash=1 heads=none\narrow p0=40,10 c0=40,20 c1=40,30 p1=40,60 group=1 dash=1\narrow p0=0,80 p1=30,80 heads=none\narrow p0=30,80 p1=60,80 heads=none\n' > $T/c.fchart
./fastchart $T/c.fchart -export $T/c.svg > /dev/null || fail "chain svg exit code"
[ "$(grep -c '<path' $T/c.svg)" = 3 ] || fail "chain svg: want 3 paths (1 chain + 2 loose arrows), got $(grep -c '<path' $T/c.svg)"
grep -q '<path d="M0 0 C10 0 20 0 30 0 C35.5 0 40 4.5 40 10 C40 [^"]*" fill="none" stroke="#404040" stroke-width="2" stroke-dasharray="6 4" stroke-dashoffset="' $T/c.svg || fail "chain svg path: $(grep '<path' $T/c.svg | head -1)"
[ "$(grep -c '<polygon' $T/c.svg)" = 1 ] || fail "chain svg: one head"
./fastchart $T/c.fchart -export $T/c.png > /dev/null || fail "chain png"

[ -e $T/xdg ] && fail "headless run touched the config or data folder"
echo "headless_test: ok"
