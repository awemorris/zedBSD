#!/bin/sh
# Checks, on the Linux host, mask: url(#id) of a <mask> element on a box of
# HTML: the coverage (luminance, alpha, content and region units, gradients),
# references that cannot be had, the area (border box, inline spans, images, an
# svg's own box, shadows), changes by script, an iframe's document, and that the
# page itself is not fetched as an image.  Drawn by the CPU and the GPU, and in
# a view (tests/browser-mask-element-host-test.c), where a change after a
# drawing takes boxes of the layout before, also on threads of the view's own,
# where only the parts of a scene that changed are painted again.
# Last line: browser-mask-element-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-element-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mask-element}
name=browser-mask-element-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The pages and the points that are checked in each: cells 100 pixels apart,
# each with a box at 10 pixels in it, and the points from the box's top left.
/usr/bin/python3 -I - "$work" "$root" <<'PY' || exit 1
import sys
work, root = sys.argv[1], sys.argv[2]
blue, white, red, green, teal = (0, 102, 204), (255, 255, 255), (255, 0, 0), (0, 136, 0), (0, 128, 128)
checks = {}

def write(page, body, points):
    open(work + '/' + page + '.html', 'w').write('<!DOCTYPE html><meta charset=utf-8>' + body)
    open(work + '/' + page + '.txt', 'w').write('\n'.join('%d %d %d %d %d %s' % ((x, y) + c + (label,)) for label, x, y, c in points))

defs = ('<svg width=0 height=0 style="position:absolute"><defs>'
    '<mask id=lum><circle cx=40 cy=40 r=36 fill=#fff /><circle cx=40 cy=40 r=16 fill=#000 /></mask>'
    '<mask id=alp mask-type=alpha><circle cx=40 cy=40 r=36 fill=#000 /></mask>'
    '<mask id=obb maskContentUnits=objectBoundingBox><circle cx=.5 cy=.5 r=.4 fill=#fff /></mask>'
    '<mask id=reg maskUnits=userSpaceOnUse x=20 y=0 width=40 height=80><rect width=80 height=80 fill=#fff /></mask>'
    '<linearGradient id=gr><stop offset=0 stop-color=#fff /><stop offset=1 stop-color=#000 /></linearGradient>'
    '<mask id=grm><rect width=80 height=80 fill="url(#gr)"/></mask>'
    '<clipPath id=cp><circle cx=40 cy=40 r=30 /></clipPath>'
    '<mask id=empty></mask>'
    '<mask id=pc><rect width=50% height=50% fill=#fff /></mask>'
    '<mask id=all maskUnits=userSpaceOnUse x=-100 y=-100 width=400 height=400><rect x=-100 y=-100 width=400 height=400 fill=#fff /></mask>'
    '<mask id=hv><rect class=k width=80 height=80 fill=#fff /></mask>'
    '<mask id=em maskUnits=userSpaceOnUse x=0 y=0 width=1em height=1em><rect width=80 height=80 fill=#fff /></mask>'
    '<mask id=em30 style="font-size:30px" maskUnits=userSpaceOnUse x=0 y=0 width=1em height=1em><rect width=80 height=80 fill=#fff /></mask>'
    '</defs></svg>')
css = ('<style>body{margin:0;background:#fff}.c{position:absolute;width:100px;height:100px}'
    '.b{position:absolute;left:10px;top:10px;width:80px;height:80px;background:#06c}.k{fill:#888}</style>')
cells = []
points = []

def cell(label, inner, expected):
    index = len(cells)
    left, top = 100 * (index % 6), 100 * (index // 6)
    cells.append('<div class=c style="left:%dpx;top:%dpx">%s</div>' % (left, top, inner))
    for x, y, colour in expected:
        points.append((label, left + 10 + x, top + 10 + y, colour))

def box(mask, extra=''):
    return '<div class=b style="mask:%s;%s"></div>' % (mask, extra)

# 1 to 5: the coverage of a mask.
ring = [(40, 40, white), (14, 40, blue), (4, 4, white)]
cell('luminance', box('url(#lum)'), ring)
cell('alpha', box('url(#alp)'), [(40, 40, blue), (4, 4, white)])
cell('content-units', box('url(#obb)'), [(40, 40, blue), (70, 40, blue), (75, 40, white), (4, 4, white)])
cell('region', box('url(#reg)'), [(30, 40, blue), (10, 40, white), (70, 40, white)])
cell('gradient', box('url(#grm)'), [(1, 40, (3, 104, 205)), (40, 40, (129, 179, 230)), (79, 40, (252, 253, 254))])
# 6: what names no <mask> element shows nothing.
for label, mask in (('missing', 'url(#missing)'), ('clip-path-id', 'url(#cp)'), ('empty', 'url(#empty)'), ('missing-png', 'url(missing.png)'),
                    ('percent-of-empty-svg', 'url(#pc)')):
    cell(label, box(mask), [(40, 40, white), (10, 10, white), (30, 40, white)])
# 7 and 8: the area is the border box; size, position and repeat do not apply.
cell('border-padding', box('url(#lum)', 'width:52px;height:52px;border:8px solid #f00;padding:6px'),
     [(40, 40, white), (14, 40, blue), (6, 40, red), (4, 4, white)])
cell('size-no-apply', box('url(#lum) no-repeat center/20px 20px'), ring)
# 9: the zoom scales the content, and a transform the drawing.
cell('zoom', '<div style="position:absolute;left:0;top:0"><div style="zoom:1.2;width:80px;height:80px;background:#06c;margin:0;mask:url(#lum)"></div></div>',
     [(48 - 10, 48 - 10, white), (17 - 10, 48 - 10, blue), (4 - 10, 4 - 10, white)])
cell('transform', '<div style="position:absolute;left:0;top:0;width:80px;height:80px;background:#06c;transform-origin:0 0;transform:scale(1.25);mask:url(#lum)"></div>',
     [(50 - 10, 50 - 10, white), (17 - 10, 50 - 10, blue), (5 - 10, 5 - 10, white)])
# 10: an inline span, an image and an svg's own box (in CSS pixels, not the viewBox).
cell('inline', '<div style="position:absolute;left:10px;top:10px;line-height:80px;font-size:16px;width:200px">'
     '<span style="padding:30px 0;padding-right:63px;background:#0a0;color:#0a0;mask:url(#lum)">xx</span></div>',
     [(40, 40, white), (14, 40, (0, 170, 0)), (4, 4, white)])
cell('image', '<img class=b style="background:none;mask:url(#lum)" src="data:image/svg+xml,<svg xmlns=\'http://www.w3.org/2000/svg\' width=\'80\' height=\'80\'>'
     '<rect width=\'80\' height=\'80\' fill=\'teal\'/></svg>">', [(40, 40, white), (14, 40, teal), (4, 4, white)])
cell('svg-box', '<svg class=b style="background:none;mask:url(#lum)" width=80 height=80 viewBox="0 0 40 40"><rect width=40 height=40 fill=#080 /></svg>',
     [(40, 40, white), (14, 40, green), (4, 4, white)])
# 11: the area reaches the box's shadows.
cell('shadow', box('url(#all)', 'box-shadow:0 0 0 6px #f00;width:80px'), [(-3, 40, red), (40, 40, blue), (83, 40, red), (40, -3, red)])
# 12: the page's rules style the content.
cell('class-rule', box('url(#hv)'), [(40, 40, (119, 173, 228))])
# A length in em in the region is of the <mask>'s own font size, not the box's.
cell('em-region', box('url(#em)', 'font-size:40px'), [(8, 8, blue), (20, 20, white)])
cell('em-region-own', box('url(#em30)', 'font-size:10px'), [(24, 24, blue), (40, 40, white)])
write('still', css + defs + ''.join(cells), points)

# 13: changes by a script after the first layout, one page each.
def script(body):
    return '<script>document.body.offsetWidth; setTimeout(function () { %s }, 100);</script>' % body

scripted = '<style>body{margin:0;background:#fff}.b{width:80px;height:80px;background:#06c;mask:url(#m)}.a{fill:#fff}.z{fill:#000}</style>'
circle = '<svg width=0 height=0><mask id=m><circle id=r class=a cx=40 cy=40 r=36 /></mask></svg>'
write('add', scripted + '<div class=b></div>' + script('document.body.insertAdjacentHTML("beforeend", "<svg width=0 height=0><mask id=m><circle cx=40 cy=40 r=36 fill=#fff /></mask></svg>");'),
      [('add', 40, 40, blue), ('add', 4, 4, white)])
write('radius', scripted + '<div class=b></div>' + circle + script('document.getElementById("r").setAttribute("r", "10");'),
      [('radius', 40, 40, blue), ('radius', 14, 40, white)])
write('class', scripted + '<div class=b></div>' + circle + script('document.getElementById("r").setAttribute("class", "z");'),
      [('class', 40, 40, white), ('class', 14, 40, white)])
write('remove', scripted + '<div class=b></div>' + circle + script('document.getElementById("m").remove();'),
      [('remove', 40, 40, white), ('remove', 14, 40, white)])

# 14: an iframe's document, as it is and changed by its own script.
def frame(inner, script=''):
    document = ("<body style='margin:0'><style>.b{width:80px;height:80px;background:%23069;mask:url(%23m)}</style>"
        "<div class=b></div>" + inner + script).replace('%23', '#')
    return '<style>body{margin:0;background:#fff}iframe{border:0;width:90px;height:90px}</style><iframe srcdoc="%s"></iframe>' % document.replace('"', '&quot;')

inside = "<svg width=0 height=0><mask id=m><circle id=r cx=40 cy=40 r=36 fill=#fff /></mask></svg>"
later = "<script>document.body.offsetWidth; setTimeout(function () { %s }, 100);</script>"
frame_blue = (0, 102, 153)
write('frame', frame(inside), [('frame', 40, 40, frame_blue), ('frame', 4, 4, white)])
write('frame-radius', frame(inside, later % "document.getElementById('r').setAttribute('r', '10');"),
      [('frame-radius', 40, 40, frame_blue), ('frame-radius', 14, 40, white)])
add_mask = ('var n = "http://www.w3.org/2000/svg", m = document.createElementNS(n, "mask"), c = document.createElementNS(n, "circle");'
    'm.setAttribute("id", "m"); c.setAttribute("cx", 40); c.setAttribute("cy", 40); c.setAttribute("r", 36); c.setAttribute("fill", "#fff");'
    'm.appendChild(c); document.getElementById("s").appendChild(m);')
empty = '<svg id=s width=0 height=0></svg>'
frame_hidden = [(40, 40, white), (14, 40, white)]
frame_shown = [(40, 40, frame_blue), (4, 4, white)]
write('frame-add', frame(empty, later % add_mask), [('frame-add',) + point for point in frame_shown])
write('frame-remove', frame(inside, later % "document.getElementById('m').remove();"), [('frame-remove',) + point for point in frame_hidden])

# 15: the same in a view, drawn before and after each change, so that a change takes boxes of the layout before.
def timers(*steps):
    return '<script>document.body.offsetWidth; %s</script>' % ''.join('setTimeout(function () { %s }, %d);' % step for step in steps)

def view(page, body, draws):
    open(work + '/view-' + page + '.html', 'w').write('<!DOCTYPE html><meta charset=utf-8>' + body)
    times = []
    for index, (time, points) in enumerate(draws):
        picture = 'view-%s-%d' % (page, index)
        open(work + '/' + picture + '.txt', 'w').write('\n'.join('%d %d %d %d %d %s' % ((x, y) + colour + (picture,)) for x, y, colour in points))
        times.append('%d %s\n' % (time, picture))
    open(work + '/view-' + page + '.times', 'w').write(''.join(times))

shown = [(40, 40, blue), (4, 4, white)]
hidden = [(40, 40, white), (14, 40, white)]
narrow = [(40, 40, blue), (14, 40, white)]
wide = [(40, 40, blue), (14, 40, blue)]
plain = scripted + '<div><div><div class=b></div></div></div><div><p id=p style="position:absolute;left:90px;top:80px">x</p></div>'
named = circle.replace('<svg', '<svg id=s')
# Changes of the text first, each laid out, so that the masked box is taken from the layout before twice or more.
text = 'document.getElementById("p").firstChild.data = "%s";'
steps = [(text % 'a', 300), (text % 'b', 600), (text % 'c', 900)]
during = [(450, []), (750, []), (1050, [])]
view('add', plain + empty + timers(*(steps + [(add_mask, 1200)])), [(0, hidden)] + during + [(1900, shown)])
view('remove', plain + named + timers(*(steps + [('document.getElementById("m").remove();', 1200)])),
     [(0, wide)] + during + [(1900, hidden)])
# The mask's content changed twice, drawn between: the drawing is made again in place.
view('radius', plain + circle + timers(('document.getElementById("r").setAttribute("r", "10");', 800),
     ('document.getElementById("r").setAttribute("r", "36");', 2000)), [(0, wide), (1400, narrow), (2600, wide)])
view('again', plain + named + timers(('window.k = document.getElementById("m"); k.remove();', 800),
     ('k.firstElementChild.setAttribute("r", "10"); document.getElementById("s").appendChild(k);', 2000)),
     [(0, wide), (1400, hidden), (2600, narrow)])
view('pseudo', scripted + '<style>.q::before{content:"";display:block;width:80px;height:80px;background:#06c;mask:url(#m)}</style><div class=q></div>'
     + empty + timers((add_mask, 800)), [(0, hidden), (1600, shown)])
# More sizes than the drawings a mask keeps: the boxes past them show nothing, not the whole box.
sizes = ''.join('<div style="position:absolute;left:0;top:%dpx;width:%dpx;height:1px;background:#06c;mask:url(#m)"></div>' % (i, 20 + i) for i in range(70))
view('many-empty', '<style>body{margin:0;background:#fff}</style><svg width=0 height=0><mask id=m></mask></svg>' + sizes, [(300, [(5, 5, white), (5, 69, white)])])
# More than half as many sizes as that, all changed twice: every box is drawn after each change.
sizes = ''.join('<div class=s style="position:absolute;left:0;top:%dpx;width:%dpx;height:2px"></div>' % (2 * i, 60 + i) for i in range(40))
resize = 'var all = document.querySelectorAll(".s"); for (var i = 0; i < all.length; i++) all[i].style.width = (%d + i) + "px";'
every = [(5, 2 * i + 1, blue) for i in range(40)]
view('resize', '<style>body{margin:0;background:#fff}.s{background:#06c;mask:url(#m)}</style><svg width=0 height=0><mask id=m maskContentUnits=objectBoundingBox>'
     '<rect width=1 height=1 fill=#fff /></mask></svg>' + sizes + timers((resize % 20, 800), (resize % 10, 2000)), [(300, every), (1400, every), (2600, every)])
# The content's style alone changes (an ancestor's class) inside a stacking context, on the view's threads.
styled = ('<style>body{margin:0;background:#fff}.b{width:80px;height:80px;background:#06c;mask:url(#m)}.a{fill:#fff}.k .a{fill:#000}</style>'
    '<div class=b></div><div id=w style="position:relative;z-index:0;top:0"><svg width=20 height=20><circle class=a cx=10 cy=10 r=5 />'
    '<mask id=m><circle class=a cx=40 cy=40 r=36 fill=#fff /></mask></svg></div>')
lines = ''.join('<div style="position:absolute;left:90px;top:%dpx;width:3px;height:1px;background:#0a0;z-index:%d"></div>' % (i, 1 + i % 5) for i in range(40))
kind = 'setTimeout(function () { document.getElementById("w").className = "k"; }, 800);'
masked = [(40, 40, blue), (4, 4, white)]
unmasked = [(40, 40, white), (4, 4, white)]
view('own-style', styled + '<script>' + kind + '</script>', [(400, masked), (1800, unmasked)])
view('own-runs', styled + lines + '<script>' + kind + '</script>', [(400, masked), (1800, unmasked)])
# A <text> of the mask is drawn again with a web font that comes after it was first drawn (with swap the text shows in
# the fallback until then): as one drawn with the font from the start (the text outside the page has it loaded at layout).
face = '<style>@font-face{font-family:late;font-display:swap;src:url(%s/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf)}</style>' % root
lettered = ('<style>body{margin:0;background:#fff}.b{width:80px;height:80px;background:#06c;mask:url(#m)}</style><div class=b></div>'
    '<svg width=0 height=0><mask id=m maskUnits=userSpaceOnUse x=0 y=0 width=80 height=80><text x=4 y=64 font-family=late font-size=56 fill=#fff>MW</text></mask></svg>')
view('font-early', face + lettered + '<div style="position:absolute;left:-500px;top:0;font-family:late">MW</div>', [(1000, [])])
view('font-late', face + lettered, [(0, []), (1800, [])])
view('frame-add', frame(empty, timers((add_mask, 800))), [(1600, frame_shown)])
view('frame-remove', frame(inside, timers(("document.getElementById('m').remove();", 800))), [(0, frame_shown), (1600, frame_hidden)])
PY

# Draws a page and checks its points (at a pixel ratio): $1 page, $2 render or
# render-gpu, $3 ratio, $4 width, $5 height.
check() {
	output="$work/$1-$2-$3.ppm"
	label="$1 $2 ratio $3"
	timeout 120 "$browser" --$2 --device-scale=$3 --output="$output" --width=$(($4 * $3)) --height=$(($5 * $3)) "$work/$1.html" > "$work/$1-$2-$3.log" 2>&1
	if [ $? -ne 0 ]; then
		if [ $2 = render-gpu ]; then echo "SKIP $label"; else echo "FAIL $label"; status=1; fi
		return
	fi
	points "$output" "$work/$1.txt" $3 $4 $5 "$label"
}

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
		check still $mode $ratio 600 400
	done
done
for page in add radius class remove frame frame-radius frame-add frame-remove; do
	for mode in render render-gpu; do
		check $page $mode 1 100 100
	done
done

# The pages of the view, drawn at their times.
lib=$(cd "$(dirname -- "$browser")/../lib" && pwd) || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. \
    tests/browser-mask-element-host-test.c userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view" > "$work/view-build.log" 2>&1 ||
	{ echo "$name: FAIL (view build)"; exit 1; }
for page in add remove radius again pseudo many-empty resize own-style own-runs font-early font-late frame-add frame-remove; do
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

# The late web font changed the mask's text, to what one with the font from the start draws.
if cmp -s "$work/view-font-late-1.ppm" "$work/view-font-early-0.ppm" && ! cmp -s "$work/view-font-late-0.ppm" "$work/view-font-late-1.ppm"; then
	echo "PASS late web font"
else
	echo "FAIL late web font"; status=1
fi

# mask: url(#id) names an element of the page: the page is asked for once.
mkdir -p "$work/served" || exit 1
printf '%s' '<!DOCTYPE html><style>div{width:40px;height:40px;background:#06c;mask:url(#m)}</style><div></div><svg width=0 height=0><mask id=m><circle cx=20 cy=20 r=18 fill=#fff /></mask></svg>' > "$work/served/page.html"
: > "$work/server.log"
/usr/bin/python3 -I -u -m http.server 0 --bind 127.0.0.1 --directory "$work/served" > "$work/server.out" 2> "$work/server.log" &
server=$!
port=
tries=0
while [ $tries -lt 50 ] && [ -z "$port" ]; do
	port=$(sed -n 's/^Serving HTTP on [^ ]* port \([0-9]*\).*/\1/p' "$work/server.out")
	tries=$((tries + 1))
	[ -n "$port" ] || sleep 0.1
done
if [ -n "$port" ]; then
	timeout 60 "$browser" --render --output="$work/served.ppm" --width=100 --height=100 "http://127.0.0.1:$port/page.html" > "$work/served.log" 2>&1
	result=$?
	asked=$(grep -c '"GET /page.html' "$work/server.log")
	if [ $result -eq 0 ] && [ "$asked" -eq 1 ]; then
		echo "PASS page asked for once"
	else
		echo "FAIL page asked for $asked times (browser $result)"; status=1
	fi
else
	echo "FAIL server"; status=1
fi
if [ "$server" -gt 0 ]; then
	kill "$server"
	wait "$server" 2>/dev/null
fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
