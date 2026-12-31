#!/bin/sh
# Checks, on the Linux host, the layers of a CSS mask: the computed values of
# the layers (their images and each layer's mask-origin, mask-clip,
# mask-composite and mask-mode, written by the shorthand, by the longhands and
# by their -webkit- forms); the declarations a script reads and writes, where
# the -webkit- longhands with words of their own are kept under the standard
# names and words; the coverage a <mask> element gives in each mask-mode; the
# layers joined by mask-composite, cut by mask-clip, placed by mask-origin and
# read by mask-mode, on the page, inside boxes drawn apart and scrolled, by the
# CPU and the GPU (with the renderer's own check of its damage); the same in a
# view (tests/browser-mask-element-host-test.c) that draws before and after a
# change by a script, also with many <mask> elements added and removed, and while
# a layer's picture is on its way, then come or failed; and the layers in the
# layout and paint dumps.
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
unread url("a"), image-set(url("b") 1dppx)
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
import math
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

# Boxes whose later layers are <mask> elements, one drawn by its later layer alone, and more records than the table keeps
# free of a sweep: first of inline svg elements with no id, whose coming leaves the boxes as they were laid out, so only
# the sweep's marks keep their pictures; then of <mask> elements.  The boxes' pictures stay.
sweep = ('<style>body{margin:0;background:#fff}.a{float:left;width:40px;height:40px;margin-right:10px;background:#06c}</style>'
    '<div id=keep style="height:40px"><div class=a style="mask:url(#l),url(#q)"></div><div class=a style="mask:none,url(#q)"></div></div>'
    '<svg width=0 height=0 style="position:absolute"><mask id=l maskContentUnits=objectBoundingBox><rect width=.5 height=1 fill=#fff /></mask>'
    '<mask id=q maskContentUnits=objectBoundingBox><rect width=.5 height=.5 fill=#fff /></mask></svg><div id=more></div>')
plain = ('var h = "", i; for (i = 0; i < 80; i++) h += "<svg width=4 height=1 style=\\"position:absolute;left:94px;top:" + i + "px\\">'
    '<rect width=4 height=1 /></svg>"; document.getElementById("more").innerHTML = h;')
add = ('var h = "<svg width=0 height=0>", i; for (i = 0; i < 80; i++) h += "<mask id=m" + i + "><rect width=4 height=4 fill=#fff /></mask>";'
    ' h += "</svg>"; for (i = 0; i < 80; i++) h += "<div style=\\"position:absolute;left:94px;top:" + i + "px;width:4px;height:1px;mask:url(#m" + i + ")\\"></div>";'
    ' document.getElementById("more").innerHTML = h;')
kept = [(10, 10, blue), (10, 30, blue), (30, 10, white), (30, 30, white),
        (60, 10, blue), (60, 30, white), (80, 10, white), (80, 30, white)]
view('sweep', sweep + timers((plain, 800), ('document.getElementById("more").innerHTML = "";', 1600), (add, 2400)),
     [(300, kept), (1200, kept), (2000, kept), (3200, kept)])

# The layers joined, cut, placed and colored: a box in each cell, checked at points from its top left.
F = 'linear-gradient(#000,#000)'
L = 'linear-gradient(90deg,#000 50%,#0000 50%)'
T = 'linear-gradient(#000 50%,#0000 50%)'
red, green = (255, 0, 0), (0, 170, 0)

def quarter(shown):
    names = {'LT': (20, 20), 'RT': (60, 20), 'LB': (20, 60), 'RB': (60, 60)}
    return [(x, y, blue if name in shown.split() else white) for name, (x, y) in names.items()]

def at(colour, *places):
    return [(x, y, colour) for x, y in places]

two = 'mask:%s,%s;mask-composite:' % (L, T)
ring = [(5, 40, blue), (40, 40, white)]
rounded = 'width:48px;height:48px;border:8px solid #06c;padding:8px;border-radius:24px;mask:%s;mask-clip:' % F
placed = 'width:60px;height:60px;padding:10px;mask-origin:content-box;mask-image:'
# A layer of no size, which draws nothing and so takes no part.
nothing = '%s 0 0/0 0 no-repeat' % F
shadowed = 'box-shadow:0 0 0 6px red;mask:%s;' % F
layered = [
    (two + 'add', quarter('LT RT LB')),
    (two + 'subtract', quarter('LB')),
    (two + 'intersect', quarter('LT')),
    (two + 'exclude', quarter('RT LB')),
    ('mask:linear-gradient(90deg,#000 75%%,#0000 75%%),%s,%s;mask-composite:subtract,add' % (L, T),
     at(blue, (50, 60)) + at(white, (20, 20), (50, 20), (20, 60), (70, 60))),
    ('mask:none,%s;mask-composite:intersect' % L, quarter('LT LB')),
    ('mask:%s,none;mask-composite:intersect' % F, quarter('')),
    ('mask:%s,none,%s;mask-composite:subtract,intersect' % (F, L), quarter('RT RB')),
    ('mask:url(#missing),%s;mask-composite:intersect' % L, quarter('LT LB')),
    ('mask:url(nofile.png),%s;mask-composite:intersect' % L, quarter('LT LB')),
    ('mask:url(#e),%s;mask-composite:intersect' % L, quarter('')),
    ('mask:%s,%s;mask-composite:intersect' % (nothing, L), quarter('LT LB')),
    ('mask:%s 0 0/0 40px no-repeat,%s;mask-composite:intersect' % (F, L), quarter('LT LB')),
    ('mask:%s,%s;mask-composite:subtract' % (L, nothing), quarter('LT LB')),
    ('mask:%s,%s;mask-composite:intersect' % (L, nothing), quarter('')),
    ('mask:none,none', quarter('LT RT LB RB')),
    ('mask:url(#missing),url(nofile.png)', quarter('')),
    ('mask:%s intersect' % F, quarter('LT RT LB RB')),
    ('mask:none,url(#l)', quarter('LT LB')),
    ('mask:url(#k),url(#l)', quarter('LT LB')),
    ('mask:url(#k) alpha,url(#l)', quarter('LT RT LB')),
    ('width:60px;height:60px;padding:10px;mask:%s content-box exclude,%s' % (F, F), ring),
    ('width:60px;height:60px;padding:10px;-webkit-mask:%s content-box,%s;-webkit-mask-composite:xor' % (F, F), ring),
    (rounded + 'padding-box', at(blue, (12, 40), (14, 14)) + at(white, (4, 40), (10, 10))),
    (rounded + 'content-box', at(blue, (20, 40), (20, 20)) + at(white, (12, 40), (17, 17))),
    (placed + T, at(blue, (40, 20), (40, 75)) + at(white, (40, 5), (40, 60))),
    (placed + T + ';mask-repeat:no-repeat', at(blue, (40, 20)) + at(white, (40, 5), (40, 60), (40, 75))),
    ('mask:linear-gradient(#0008,#0008),linear-gradient(#0008,#0008)', at((56, 135, 215), (40, 40))),
    ('mask:linear-gradient(#f00,#f00) luminance', at((201, 222, 244), (40, 40))),
    (shadowed + 'mask-clip:no-clip', at(red, (-3, 40)) + at(blue, (40, 40))),
    (shadowed, at(white, (-3, 40)) + at(blue, (40, 40))),
    (shadowed + 'border-radius:20px;mask-clip:no-clip', at(red, (-3, 40)) + at(green, (-3, -3))),
]
masks = ('<svg width=0 height=0 style="position:absolute"><defs>'
    '<mask id=l maskContentUnits=objectBoundingBox><rect width=.5 height=1 fill=#fff /></mask>'
    '<mask id=k maskContentUnits=objectBoundingBox><rect width=1 height=.5 fill=#000 /></mask>'
    '<mask id=e></mask></defs></svg>')
cells = []
points = []
for index, (style, checks) in enumerate(layered):
    left, top = 100 * (index % 6) + 10, 100 * (index // 6) + 10
    # A child past the corner of the box that rounds its no-clip area, which the box's radius must not cut.
    child = '<i style="position:absolute;left:-6px;top:-6px;width:6px;height:6px;background:#0a0"></i>' if 'border-radius:20px' in style else ''
    cells.append('<div class=b style="left:%dpx;top:%dpx;%s">%s</div>' % (left, top, style, child))
    points += [(left + x, top + y, colour) for x, y, colour in checks]
page('layered', css + masks + ''.join(cells))
points_file('layered', points)

# Inside boxes drawn apart (turned, filtered, blended, turned twice): the middles of the quarters, turned with them.
turns = [('', 0), ('transform:rotate(20deg)', 20), ('filter:contrast(1.0001)', 0), ('mix-blend-mode:multiply', 0),
         ('transform:rotate(20deg)', 45)]
cells = []
points = []
for index, (effect, angle) in enumerate(turns):
    left = 10 + 80 * index
    inner = '<div class=m></div>'
    if angle == 45:
        inner = '<div style="transform:rotate(25deg)">%s</div>' % inner
    cells.append('<div style="position:absolute;top:10px;left:%dpx;width:60px;height:60px;%s">%s</div>' % (left, effect, inner))
    cos, sin = math.cos(math.radians(angle)), math.sin(math.radians(angle))
    for dx, dy, colour in ((-15, -15, white), (15, -15, blue), (-15, 15, blue), (15, 15, white)):
        points.append((int(left + 30 + dx * cos - dy * sin), int(10 + 30 + dx * sin + dy * cos), colour))
page('turned', '<style>body{margin:0;background:#fff}.m{width:60px;height:60px;background:#06c;mask:%s,%s;mask-composite:exclude}</style>' % (L, T)
     + ''.join(cells))
points_file('turned', points)

# A scrolled page, for the renderer's check of the parts it draws again.
page('scrolled', css + masks + '<div class=b style="left:10px;top:50px;mask:%s,%s;mask-composite:exclude"></div>'
     '<div class=b style="left:110px;top:50px;mask:none,url(#l)"></div><div style="height:600px"></div>'
     '<script>window.scrollTo(0, 37);</script>' % (L, T))
points_file('scrolled', [(30, 33, white), (70, 33, blue), (30, 73, blue), (70, 73, white), (130, 33, blue), (170, 33, white)])

# Views: the operator, the mode, the clip and the layers of boxes changed by a script, on the view's threads too.
def corners(left, top, shown, colour=blue):
    names = {'LT': (10, 10), 'RT': (30, 10), 'LB': (10, 30), 'RB': (30, 30)}
    return [(left + x, top + y, colour if name in shown.split() else white) for name, (x, y) in names.items()]

quad = '<style>body{margin:0;background:#fff}.q{position:absolute;width:40px;height:40px;background:#06c}</style>'
boxes = ('<div class=q id=a style="left:0;top:0;mask:%s,%s"></div><div class=q id=b style="left:50px;top:0;mask:linear-gradient(#f00,#f00)"></div>'
    '<div class=q id=c style="left:0;top:50px;width:20px;height:20px;padding:10px;mask:%s"></div>'
    '<div class=q id=d style="left:50px;top:50px;mask:%s"></div>') % (L, T, F, L)
change = ('function set(composite, mode, clip, image) { var by = function (id) { return document.getElementById(id).style; };'
    ' by("a").maskComposite = composite; by("b").maskMode = mode; by("c").maskClip = clip; by("d").maskImage = image; }')
first = corners(0, 0, 'LT RT LB') + at(blue, (70, 20), (5, 70), (20, 70)) + corners(50, 50, 'LT LB')
second = corners(0, 0, 'RT LB') + at((201, 222, 244), (70, 20)) + at(white, (5, 70)) + at(blue, (20, 70)) + corners(50, 50, 'LT RT LB')
third = corners(0, 0, 'LB') + at(blue, (70, 20), (5, 70), (20, 70)) + corners(50, 50, 'LT LB')
steps = (('set("exclude", "luminance", "content-box", "%s, %s");' % (L, T), 800),
         ('set("subtract", "match-source", "border-box", "%s");' % L, 2000))
for name in ('restyle', 'own-restyle'):
    view(name, quad + boxes + '<script>' + change + '</script>' + timers(*steps), [(300, first), (1400, second), (2600, third)])

# A scroll, with a box cut by the edge of the view before and after it.
half = '<style>body{margin:0;background:#fff}.q{position:absolute;width:40px;height:40px;background:#06c;mask:%s,%s;mask-composite:exclude}</style>' % (L, T)
view('scroll', half + '<div class=q style="left:0;top:30px"></div><div class=q style="left:50px;top:80px"></div><div style="height:400px"></div>'
     + timers(('window.scrollTo(0, 37);', 800)),
     [(300, at(white, (10, 40), (30, 60), (60, 90)) + at(blue, (30, 40), (10, 60), (80, 90))),
      (1600, at(white, (10, 3), (30, 23), (60, 53), (80, 73)) + at(blue, (30, 3), (10, 23), (80, 53), (60, 73)))])

# Only the color of the box beside changes: the masked box is as before in the parts painted again.
beside = half + '<div class=q style="left:0;top:0"></div><div id=n style="position:absolute;left:40px;top:0;width:40px;height:40px;background:#0a0"></div>'
view('own-beside', beside + timers(('document.getElementById("n").style.background = "#f00";', 800)),
     [(300, corners(0, 0, 'RT LB') + at(green, (60, 20))), (1600, corners(0, 0, 'RT LB') + at(red, (60, 20)))])

# Pictures of layers that come late, or fail, from a server on 127.0.0.1 (PORT is put in when the server has one): the
# boxes show nothing while one is on its way, then the layers joined, the failed one left out.  The failure comes first, so
# that its box is drawn again while the others still wait.  The last box has no mask.
late = 'url(http://127.0.0.1:PORT/slow.png)'
gone = 'url(http://127.0.0.1:PORT/fail.png)'
waiting = (quad + '<svg width=0 height=0 style="position:absolute"><mask id=k maskContentUnits=objectBoundingBox>'
    '<rect width=1 height=.5 fill=#fff /></mask></svg>'
    '<div class=q style="left:0;top:0;mask:%s,%s;mask-composite:intersect"></div>'
    '<div class=q style="left:50px;top:0;mask:%s,%s;mask-composite:intersect"></div>'
    '<div class=q style="left:0;top:50px;mask:%s,url(#k)"></div><div class=q style="left:50px;top:50px"></div>') % (late, T, gone, L, late)
loading = corners(0, 0, '') + corners(50, 0, '') + corners(0, 50, '') + corners(50, 50, 'LT RT LB RB')
failed = corners(0, 0, '') + corners(50, 0, 'LT LB') + corners(0, 50, '') + corners(50, 50, 'LT RT LB RB')
loaded = corners(0, 0, 'LT') + corners(50, 0, 'LT LB') + corners(0, 50, 'LT RT LB') + corners(50, 50, 'LT RT LB RB')
for name in ('pending', 'own-pending'):
    view(name, waiting, [(1000, loading), (4000, failed), (9000, loaded)])

# A picture whose size is known and whose pixels are not made yet, a large one that takes seconds to decode: drawn again and again from the load on, the box shows nothing until the layers are joined.
huge = (quad + '<div class=q id=h style="left:0;top:0;mask:linear-gradient(#0000,#0000)"></div>'
    + timers(('document.getElementById("h").style.mask = "url(http://127.0.0.1:PORT/huge.png) 0 0/40px 40px,%s";' % T, 500)))
view('huge', huge, [(at, corners(0, 0, '')) for at in range(100, 12100, 100)])

# The paint dump marks each layer with the operator joining it (0 add at the bottom) and a luminance layer.
page('paint', '<style>div{width:40px;height:40px;background:#06c;mask:%s,linear-gradient(#f00,#f00) luminance;mask-composite:exclude}</style><div></div>' % L)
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

# The layered boxes, on the page and inside boxes drawn apart: $1 page, $2 width, $3 height; each drawing checked, and the
# GPU's alike the CPU's.
for spec in "layered 600 600" "turned 400 80"; do
	set -- $spec
	for ratio in 1 2; do
		for mode in render render-gpu; do
			label="$1 $mode ratio $ratio"
			output="$work/$1-$mode-$ratio.ppm"
			timeout 120 "$browser" --$mode --device-scale=$ratio --output="$output" --width=$(($2 * ratio)) --height=$(($3 * ratio)) \
			    "$work/$1.html" > "$work/$1-$mode-$ratio.log" 2>&1
			if [ $? -ne 0 ]; then
				if [ $mode = render-gpu ]; then echo "SKIP $label"; else echo "FAIL $label"; status=1; fi
				continue
			fi
			points "$output" "$work/$1.txt" $ratio $2 $3 "$label"
			[ $mode = render-gpu ] || continue
			if /usr/bin/python3 -I - "$work/$1-render-$ratio.ppm" "$output" $(($2 * $3 * ratio * ratio)) <<'PY'
import sys
count = int(sys.argv[3]) * 3
cpu, gpu = [open(path, 'rb').read()[-count:] for path in sys.argv[1:3]]
apart = max(abs(a - b) for a, b in zip(cpu, gpu))
if apart > 8:
    print('unlike the CPU drawing by', apart)
sys.exit(1 if apart > 8 else 0)
PY
			then echo "PASS $1 alike ratio $ratio"; else echo "FAIL $1 alike ratio $ratio"; status=1; fi
		done
	done
done

# The scrolled page by the CPU, and by the GPU three frames with its check of what it draws again.
timeout 60 "$browser" --render --output="$work/scrolled.ppm" --width=200 --height=100 "$work/scrolled.html" > "$work/scrolled.log" 2>&1
if [ $? -eq 0 ]; then points "$work/scrolled.ppm" "$work/scrolled.txt" 1 200 100 "scrolled render"; else echo "FAIL scrolled render"; status=1; fi
BROWSER_GPU_CHECK=1 timeout 120 "$browser" --render-gpu --render-frames=3 --output="$work/scrolled-gpu.ppm" --width=200 --height=100 \
    "$work/scrolled.html" > "$work/scrolled-gpu.log" 2>&1
if [ $? -ne 0 ]; then
	echo "SKIP scrolled render-gpu"
else
	points "$work/scrolled-gpu.ppm" "$work/scrolled.txt" 1 200 100 "scrolled render-gpu"
	if grep -q 'frames compared, 0 differed' "$work/scrolled-gpu.log" && ! grep -q 'differs in' "$work/scrolled-gpu.log"; then
		echo "PASS scrolled gpu check"
	else
		echo "FAIL scrolled gpu check"; status=1
	fi
fi

# The paint dump's marks.
timeout 60 "$browser" --dump=paint --width=100 --height=100 "$work/paint.html" > "$work/paint.log" 2>&1
if [ $? -eq 0 ] && grep -q 'mask-layer 0 luminance' "$work/paint.log" && grep -q 'mask-layer 3$' "$work/paint.log"; then
	echo "PASS paint dump"
else
	echo "FAIL paint dump"; status=1
fi

# The layout dump has the second layer's picture, a <mask> record of no size.
timeout 60 "$browser" --dump=layout --width=100 --height=100 "$work/dump.html" > "$work/dump.log" 2>&1
if [ $? -eq 0 ] && grep -q 'block <div>.*mask-layer 0x0' "$work/dump.log"; then echo "PASS dump"; else echo "FAIL dump"; status=1; fi

# The pages of the view, drawn at their times.
lib=$(cd "$(dirname -- "$browser")/../lib" && pwd) || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. \
    tests/browser-mask-element-host-test.c userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view" > "$work/view-build.log" 2>&1 ||
	{ echo "$name: FAIL (view build)"; exit 1; }
for page in change sweep restyle own-restyle scroll own-beside; do
	threads=
	case $page in
	own-*) threads=own ;;
	esac
	XDG_DATA_HOME="$work/data" timeout 60 "$work/view" "$work/view-$page.html" "$work/view-$page.times" "$work" $threads > "$work/view-$page.log" 2>&1
	if [ $? -ne 0 ]; then
		echo "FAIL view $page"; status=1
		continue
	fi
	while read -r time picture; do
		points "$work/$picture.ppm" "$work/$picture.txt" 1 100 100 "$picture"
	done < "$work/view-$page.times"
done

# The large picture: its left half is opaque.
/usr/bin/python3 -I - "$work/huge.png" <<'PY'
import struct, sys, zlib
def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
side = 8000
row = b'\x00' + b'\x00\x00\x00\xff' * (side // 2) + b'\x00\x00\x00\x00' * (side // 2)
open(sys.argv[1], 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', side, side, 8, 6, 0, 0, 0)) +
    chunk(b'IDAT', zlib.compress(row * side, 1)) + chunk(b'IEND', b''))
PY

# The late pictures' server: the left half of slow.png is opaque; it comes after 6 seconds, fail.png's 404 after 2.5.
: > "$work/port"
/usr/bin/python3 -I - "$work/huge.png" > "$work/port" 2> "$work/server.log" <<'PY' &
import http.server, os, struct, sys, threading, time, zlib

huge = open(sys.argv[1], 'rb').read()

def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)

rows = b''.join(b'\x00' + b'\x00\x00\x00\xff' * 20 + b'\x00\x00\x00\x00' * 20 for row in range(40))
picture = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 40, 40, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b'')

class Late(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/huge.png':
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(huge)))
            self.end_headers()
            self.wfile.write(huge)
            return
        found = self.path == '/slow.png'
        time.sleep(6 if found else 2.5)
        self.send_response(200 if found else 404)
        self.send_header('Content-Type', 'image/png' if found else 'text/plain')
        self.send_header('Content-Length', str(len(picture) if found else 0))
        self.end_headers()
        if found:
            self.wfile.write(picture)

# It ends by itself should the test not end it.
threading.Timer(150, os._exit, [0]).start()
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Late)
print(server.server_address[1], flush=True)
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
if [ -z "$port" ]; then
	echo "FAIL pictures' server"; status=1
else
	for page in pending own-pending; do
		threads=loader
		[ $page = own-pending ] && threads=own-loader
		sed "s/PORT/$port/g" "$work/view-$page.html" > "$work/view-$page-served.html"
		XDG_DATA_HOME="$work/data-$page" timeout 60 "$work/view" "$work/view-$page-served.html" "$work/view-$page.times" "$work" $threads \
		    > "$work/view-$page.log" 2>&1
		if [ $? -ne 0 ]; then
			echo "FAIL view $page"; status=1
			continue
		fi
		while read -r time picture; do
			points "$work/$picture.ppm" "$work/$picture.txt" 1 100 100 "$picture"
		done < "$work/view-$page.times"
	done
	for threads in loader own-loader; do
		sed "s/PORT/$port/g" "$work/view-huge.html" > "$work/view-huge-served.html"
		XDG_DATA_HOME="$work/data-huge" timeout 60 "$work/view" "$work/view-huge-served.html" "$work/view-huge.times" "$work" $threads > "$work/view-huge.log" 2>&1
		if [ $? -eq 0 ] && /usr/bin/python3 -I - "$work" <<'PY'
import sys
seen = []
for index in range(120):
    data = open('%s/view-huge-%d.ppm' % (sys.argv[1], index), 'rb').read()[-30000:]
    seen.append(''.join('.' if min(data[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3]) > 245 else '#' for x, y in ((10, 10), (30, 10), (10, 30), (30, 30))))
states = [state for index, state in enumerate(seen) if index == 0 or state != seen[index - 1]]
print(states, seen.count('....'))
sys.exit(0 if states == ['....', '###.'] else 1)
PY
		then echo "PASS view huge $threads"; else echo "FAIL view huge $threads"; status=1; fi
	done
fi
kill "$server" 2> /dev/null
wait "$server" 2> /dev/null

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
