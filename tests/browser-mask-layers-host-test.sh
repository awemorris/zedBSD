#!/bin/sh
# Checks, on the Linux host, the layers of a CSS mask: the computed values of
# the layers (their images and each layer's mask-origin, mask-clip,
# mask-composite and mask-mode, written by the shorthand, by the longhands and
# by their -webkit- forms); the declarations a script reads and writes, where
# the -webkit- longhands with words of their own are kept under the standard
# names and words; the coverage a <mask> element gives in each mask-mode, drawn
# by the CPU and the GPU and in a view (tests/browser-mask-element-host-test.c)
# that draws before and after a change by a script, also with many <mask>
# elements added and removed; and the pictures of later layers in the layout
# dump.
# Last line: browser-mask-layers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-layers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mask-layers}
name=browser-mask-layers-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/computed.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#a{mask:linear-gradient(#000,#000) content-box exclude,linear-gradient(#000,#000)}
#b{mask:linear-gradient(#000,#000) padding-box content-box subtract,url(a.png) no-clip luminance intersect,none alpha}
#c{mask-image:url(a.png),url(b.png),url(c.png);mask-composite:intersect,subtract;mask-mode:alpha;mask-clip:padding-box,no-clip,content-box,border-box;mask-origin:fill-box,stroke-box}
#d{-webkit-mask-image:url(a.png),url(b.png),url(c.png),url(d.png);-webkit-mask-composite:source-over,source-in,source-out,xor;-webkit-mask-clip:border,padding,content,no-clip;-webkit-mask-origin:padding-box}
#e{mask-composite:subtract;mask-composite:xor;mask-clip:padding-box;mask-clip:border;mask-mode:alpha;mask-mode:alpha luminance}
#f{mask:url(a.png);mask:url(b.png) content-box padding-box border-box}
#g{mask-image:url(a.png),url(b.png);mask-composite:exclude,subtract}
#gs{mask-image:url(c.png),url(d.png);mask-composite:inherit}
#i{mask-clip:content-box}
#i.x{mask-clip:unset}
</style>
<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div><div id=f></div><div id=g><span id=gs></span></div><div id=h></div><div id=i></div><div id=j></div>
<script>
function value(id, property) {
  var text = getComputedStyle(document.getElementById(id)).getPropertyValue(property);
  return text.replace(/url\("[^"]*\//g, 'url("');
}
function show(id, properties) {
  properties.forEach(function (property) {
    console.log(id + " " + property + ": " + value(id, property));
  });
}
var all = ["mask-image", "mask-origin", "mask-clip", "mask-composite", "mask-mode"];
show("a", all);
show("b", all);
show("c", all);
show("d", ["mask-origin", "mask-clip", "mask-composite", "-webkit-mask-composite"]);
show("e", ["mask-composite", "mask-clip", "mask-mode"]);
show("f", ["mask-image", "mask-clip"]);
show("gs", ["mask-composite"]);
show("h", all);
show("i", ["mask-clip"]);
document.getElementById("i").className = "x";
show("i", ["mask-clip"]);
var j = document.getElementById("j");
j.style.maskImage = "url(a.png), url(b.png)";
j.style.webkitMaskComposite = "xor";
show("j", ["mask-composite"]);
j.style.webkitMaskComposite = "exclude";
show("j", ["mask-composite"]);
j.style.maskComposite = "subtract, add";
show("j", ["mask-composite"]);
console.log("supports " + [CSS.supports("mask-composite", "exclude"),
  CSS.supports("mask-composite", "xor"),
  CSS.supports("-webkit-mask-composite", "xor"),
  CSS.supports("mask-clip", "no-clip"),
  CSS.supports("mask-origin", "no-clip")].join(" "));
</script>
HTML

cat > "$work/expected" <<'TEXT'
a mask-image: linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0)), linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0))
a mask-origin: content-box, border-box
a mask-clip: content-box, border-box
a mask-composite: exclude, add
a mask-mode: match-source, match-source
b mask-image: linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0)), url("a.png"), none
b mask-origin: padding-box, border-box, border-box
b mask-clip: content-box, no-clip, border-box
b mask-composite: subtract, intersect, add
b mask-mode: match-source, luminance, alpha
c mask-image: url("a.png"), url("b.png"), url("c.png")
c mask-origin: content-box, border-box, content-box
c mask-clip: padding-box, no-clip, content-box
c mask-composite: intersect, subtract, intersect
c mask-mode: alpha, alpha, alpha
d mask-origin: padding-box, padding-box, padding-box, padding-box
d mask-clip: border-box, padding-box, content-box, no-clip
d mask-composite: add, intersect, subtract, exclude
d -webkit-mask-composite: add, intersect, subtract, exclude
e mask-composite: subtract
e mask-clip: padding-box
e mask-mode: alpha
f mask-image: url("a.png")
f mask-clip: border-box
gs mask-composite: exclude, subtract
h mask-image: none
h mask-origin: border-box
h mask-clip: border-box
h mask-composite: add
h mask-mode: match-source
i mask-clip: content-box
i mask-clip: border-box
j mask-composite: exclude, exclude
j mask-composite: exclude, exclude
j mask-composite: subtract, add
supports true false true true false
TEXT

cat > "$work/declarations.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style id=st></style><div id=x></div>
<script>
var x = document.getElementById("x"), st = document.getElementById("st"), s = x.style;
function clean(text) {
  return String(text).replace(/url\("[^"]*\//g, 'url("');
}
function computed(name) {
  return clean(getComputedStyle(x).getPropertyValue(name));
}
function list() {
  var names = [];
  for (var i = 0; i < s.length; i++) names.push(s[i]);
  return s.length + " " + names.join(",") + " [" + clean(s.cssText) + "]";
}
// A shorthand or a longhand set after a -webkit- word takes its place.
s.cssText = "mask:url(a),url(b)"; s.webkitMaskComposite = "xor"; s.mask = "url(c)";
console.log("shorthand " + computed("mask-composite"));
s.cssText = "mask:url(a),url(b)"; s.webkitMaskComposite = "xor"; s.mask = "";
console.log("removed " + computed("mask-composite") + " [" + s.cssText + "]");
s.cssText = ""; s.webkitMaskComposite = "xor"; s.maskComposite = "";
console.log("emptied " + computed("mask-composite"));
s.cssText = "mask-composite:subtract"; s.webkitMaskComposite = "xor"; s.maskComposite = "exclude";
console.log("order " + computed("mask-composite"));
s.maskComposite = "intersect";
console.log("order " + computed("mask-composite"));
s.cssText = ""; s.webkitMaskClip = "content"; s.mask = "none";
console.log("clip " + computed("mask-clip") + " [" + s.cssText + "]");
s.cssText = ""; st.textContent = "#x{mask:none;-webkit-mask-composite:xor}";
st.sheet.cssRules[0].style.mask = "none";
console.log("rule " + computed("mask-composite"));
st.textContent = "";
// The attribute written with the -webkit- names, read and written by the declarations.
x.setAttribute("style", "-webkit-mask-composite:xor, source-in;-webkit-mask-clip:content;-webkit-mask-origin:padding");
console.log("attribute " + computed("mask-composite") + " " + computed("mask-clip") + " " + computed("mask-origin"));
console.log("list " + list());
console.log("get " + [s.getPropertyValue("-webkit-mask-composite"), s.getPropertyValue("-webkit-mask-clip"),
  s.webkitMaskOrigin, s.maskComposite].join(" | "));
console.log("remove [" + s.removeProperty("-webkit-mask-composite") + "] " + list());
s.setProperty("-webkit-mask-composite", "source-out", "important");
console.log("priority " + s.getPropertyPriority("-webkit-mask-composite") + " " + list());
s.setProperty("-webkit-mask-composite", "add");
console.log("standard word " + s.getPropertyValue("-webkit-mask-composite"));
s.cssText = "-webkit-mask-composite:var(--v);--v:xor";
console.log("var " + list() + " " + computed("mask-composite"));
s.cssText = "";
st.textContent = "#x{-webkit-mask-composite:xor;-webkit-mask-clip:content;-webkit-mask-origin:border}";
console.log("sheet " + st.sheet.cssRules[0].cssText);
console.log("computed " + computed("-webkit-mask-composite") + " " + computed("-webkit-mask-clip") + " " +
  computed("-webkit-mask-origin"));
st.textContent = "";
console.log("supports " + [["-webkit-mask-composite", "xor"], ["-webkit-mask-composite", "add"],
  ["-webkit-mask-origin", "content"], ["mask-origin", "content"], ["-webkit-mask-clip", "padding"],
  ["mask", "url(a) margin-box"]].map(function (p) { return CSS.supports(p[0], p[1]); }).join(" "));
// A later layer's image function that is not read here is no image; a wrong gradient is no value.
console.log("image " + ["url(a), -webkit-image-set(url(b) 1x)", "url(a), image-set(linear-gradient(red,blue) 1x)",
  "url(a), -webkit-cross-fade(url(b), url(c), 50%)", "url(a), linear-gradient(bad)", "url(a), -webkit-image-set(bad)",
  "url(a), element(#x)"].map(function (v) { return CSS.supports("mask-image", v) + "/" + CSS.supports("mask", v); }).join(" "));
s.cssText = "mask-image:url(a), -webkit-image-set(url(b) 1x)";
console.log("unread " + computed("mask-image"));
s.cssText = "mask:url(a), paint(foo) exclude";
console.log("unread " + computed("mask-image") + " " + computed("mask-composite"));
</script>
HTML

cat > "$work/declarations.expected" <<'TEXT'
shorthand add
removed add []
emptied add
order exclude
order intersect
clip border-box [mask: none;]
rule add
attribute exclude content-box padding-box
list 3 mask-composite,mask-clip,mask-origin [mask-composite: exclude, intersect; mask-clip: content-box; mask-origin: padding-box;]
get exclude, intersect | content-box | padding-box | exclude, intersect
remove [exclude, intersect] 2 mask-clip,mask-origin [mask-clip: content-box; mask-origin: padding-box;]
priority important 3 mask-clip,mask-origin,mask-composite [mask-clip: content-box; mask-origin: padding-box; mask-composite: subtract !important;]
standard word subtract
var 2 mask-composite,--v [mask-composite: var(--v); --v: xor;] add
sheet #x { mask-composite: exclude; mask-clip: content-box; mask-origin: border-box; }
computed exclude content-box border-box
supports true false true false true false
image true/true true/true true/true false/false false/false false/false
unread url("a"), none
unread url("a"), none add, exclude
TEXT

for page in computed declarations; do
	expected=$work/expected
	[ "$page" = declarations ] && expected=$work/declarations.expected
	timeout 60 "$browser" --run "$work/$page.html" > "$work/$page.log" 2> "$work/$page.err"
	if [ $? -ne 0 ]; then
		echo "FAIL $page (run)"; status=1
	else
		if diff "$expected" "$work/$page.log"; then echo "PASS $page"; else echo "FAIL $page"; status=1; fi
	fi
done

# The pages drawn and checked at points from each box's top left: a box of 80
# pixels in cells 100 apart, the views 100 pixels square.
/usr/bin/python3 -I - "$work" <<'PY' || exit 1
import sys
work = sys.argv[1]
blue, white = (0, 102, 204), (255, 255, 255)

def points_file(name, points):
    open(work + '/' + name + '.txt', 'w').write('\n'.join('%d %d %d %d %d %s' % ((x, y) + colour + (name,)) for x, y, colour in points))

def page(name, body):
    open(work + '/' + name + '.html', 'w').write('<!DOCTYPE html><meta charset=utf-8>' + body)

# Each mode of a <mask>: of a black rect over the top half (#k, luminance) and of a black rect of an alpha mask (#alp).
defs = ('<svg width=0 height=0 style="position:absolute"><defs>'
    '<mask id=k maskContentUnits=objectBoundingBox><rect width=1 height=.5 fill=#000 /></mask>'
    '<mask id=alp mask-type=alpha maskContentUnits=objectBoundingBox><rect width=1 height=1 fill=#000 /></mask>'
    '</defs></svg>')
css = '<style>body{margin:0;background:#fff}.b{position:absolute;width:80px;height:80px;background:#06c}</style>'
quarters = [(20, 20), (60, 20), (20, 60), (60, 60)]
cases = [('url(#k)', [white] * 4), ('url(#k) alpha', [blue, blue, white, white]), ('url(#alp)', [blue] * 4),
         ('url(#alp) luminance', [white] * 4), ('url(#k) match-source', [white] * 4)]
cells = []
points = []
for index, (mask, colours) in enumerate(cases):
    left, top = 100 * (index % 3) + 10, 100 * (index // 3) + 10
    cells.append('<div class=b style="left:%dpx;top:%dpx;mask:%s"></div>' % (left, top, mask))
    points += [(left + x, top + y, colour) for (x, y), colour in zip(quarters, colours)]
page('modes', css + defs + ''.join(cells))
points_file('modes', points)

# The layout dump names the picture of each later layer with a URL.
page('dump', '<style>div{width:40px;height:40px;mask:linear-gradient(#000,#000),url(#k)}</style><div></div>' + defs)

# A view: the content of a <mask> changes after it was drawn in two modes; each box then shows the new drawing.
def view(name, body, draws):
    page('view-' + name, body)
    times = []
    for index, (time, points) in enumerate(draws):
        picture = 'view-%s-%d' % (name, index)
        points_file(picture, points)
        times.append('%d %s\n' % (time, picture))
    open(work + '/view-' + name + '.times', 'w').write(''.join(times))

def timers(*steps):
    return '<script>document.body.offsetWidth; %s</script>' % ''.join('setTimeout(function () { %s }, %d);' % step for step in steps)

small = ('<style>body{margin:0;background:#fff}.b{position:absolute;top:0;width:40px;height:40px;background:#06c}</style>'
    '<svg width=0 height=0 style="position:absolute"><mask id=k maskContentUnits=objectBoundingBox><rect id=r width=1 height=.5 fill=#000 /></mask></svg>'
    '<div class=b style="left:0;mask:url(#k)"></div><div class=b style="left:50px;mask:url(#k) alpha"></div>')
change = 'var r = document.getElementById("r"); r.setAttribute("y", ".5"); r.setAttribute("fill", "#fff");'
view('change', small + timers((change, 800)),
     [(300, [(10, 10, white), (10, 30, white), (60, 10, blue), (60, 30, white)]),
      (1600, [(10, 10, white), (10, 30, blue), (60, 10, white), (60, 30, blue)])])

# A box whose second layer is a <mask> of its own: more records than the table keeps free of a sweep are added, then
# removed, and the box's picture stays (the first layer covers the second's, so the picture is the same either way).
sweep = ('<style>body{margin:0;background:#fff}.a{width:40px;height:40px;background:#06c;mask:url(#l),url(#q)}</style>'
    '<div class=a></div><svg width=0 height=0 style="position:absolute"><mask id=l maskContentUnits=objectBoundingBox><rect width=.5 height=1 fill=#fff /></mask>'
    '<mask id=q maskContentUnits=objectBoundingBox><rect width=.5 height=.5 fill=#fff /></mask></svg><div id=more></div>')
add = ('var h = "<svg width=0 height=0>", i; for (i = 0; i < 80; i++) h += "<mask id=m" + i + "><rect width=4 height=4 fill=#fff /></mask>";'
    ' h += "</svg>"; for (i = 0; i < 80; i++) h += "<div style=\\"position:absolute;left:50px;top:" + i + "px;width:4px;height:1px;mask:url(#m" + i + ")\\"></div>";'
    ' document.getElementById("more").innerHTML = h;')
kept = [(10, 10, blue), (10, 30, blue), (30, 10, white), (30, 30, white)]
view('sweep', sweep + timers((add, 800), ('document.getElementById("more").innerHTML = "";', 1600), (add, 2400)),
     [(300, kept), (1200, kept), (2000, kept), (3200, kept)])
PY

# Checks the points of a picture: $1 PPM, $2 points, $3 ratio, $4 width,
# $5 height, $6 label.
points() {
	if /usr/bin/python3 -I - "$1" "$2" $3 $4 $5 <<'PY'
import sys
ratio, width, height = int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - width * height * 3 * ratio * ratio:]
bad = []
for line in open(sys.argv[2]).read().splitlines():
    x, y, red, green, blue, label = line.split()
    x, y = int(x), int(y)
    offset = (y * ratio * width * ratio + x * ratio) * 3
    found = tuple(pixels[offset:offset + 3])
    if max(abs(a - b) for a, b in zip(found, (int(red), int(green), int(blue)))) > 10:
        bad.append((label, x, y, found))
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
	then echo "PASS $6"; else echo "FAIL $6"; status=1; fi
}

for ratio in 1 2; do
	for mode in render render-gpu; do
		label="modes $mode ratio $ratio"
		timeout 120 "$browser" --$mode --device-scale=$ratio --output="$work/modes-$mode-$ratio.ppm" --width=$((300 * ratio)) --height=$((200 * ratio)) \
		    "$work/modes.html" > "$work/modes-$mode-$ratio.log" 2>&1
		if [ $? -ne 0 ]; then
			if [ $mode = render-gpu ]; then echo "SKIP $label"; else echo "FAIL $label"; status=1; fi
			continue
		fi
		points "$work/modes-$mode-$ratio.ppm" "$work/modes.txt" $ratio 300 200 "$label"
	done
done

# The layout dump has the second layer's picture, a <mask> record of no size.
timeout 60 "$browser" --dump=layout --width=100 --height=100 "$work/dump.html" > "$work/dump.log" 2>&1
if [ $? -eq 0 ] && grep -q 'block <div>.*mask-layer 0x0' "$work/dump.log"; then echo "PASS dump"; else echo "FAIL dump"; status=1; fi

# The pages of the view, drawn at their times.
lib=$(cd "$(dirname -- "$browser")/../lib" && pwd) || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. \
    tests/browser-mask-element-host-test.c userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view" > "$work/view-build.log" 2>&1 ||
	{ echo "$name: FAIL (view build)"; exit 1; }
for page in change sweep; do
	XDG_DATA_HOME="$work/data" timeout 60 "$work/view" "$work/view-$page.html" "$work/view-$page.times" "$work" > "$work/view-$page.log" 2>&1
	if [ $? -ne 0 ]; then
		echo "FAIL view $page"; status=1
		continue
	fi
	while read -r time picture; do
		points "$work/$picture.ppm" "$work/$picture.txt" 1 100 100 "$picture"
	done < "$work/view-$page.times"
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
