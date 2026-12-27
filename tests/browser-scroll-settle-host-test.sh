#!/bin/sh
# Checks that a scroll position past the end of what a box scrolls over (the box
# grew, or its content shrank) comes back into the range when the page is laid
# out (layout/scroll.c, page/geometry.c, page/frame-load.c), for elements, the
# page and a frame, with one scroll and one scrollend event, that a place a
# layout did not look at or whose content it skipped is kept, and that the
# events of a very large box stop, and how tall a page with boxes out of the
# flow is, as a script reads it and as the wheel scrolls it.  On the Linux
# host, no other site.
# Last line: browser-scroll-settle-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-settle-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-settle}
[ -x "$browser" ] || { echo "browser-scroll-settle-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The elements: each case scrolls its box to a place, changes it, and reads.
cat > "$work/pages/elements.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
.s{width:100px;height:100px;overflow:auto;position:relative;scrollbar-width:none}
.c{width:400px;height:900px}
</style><body><div id="host"></div><script>
var host = document.getElementById('host'), cases = [], count = {};
function make(name, css, inner) {
	var s = document.createElement('div');
	s.className = 's';
	s.setAttribute('style', css || '');
	s.innerHTML = inner || '<div class=c></div>';
	host.appendChild(s);
	s.c = s.firstElementChild;
	s.n = name;
	return s;
}
function at(s) { return s.scrollLeft + ',' + s.scrollTop; }
function go(name, css, inner, x, y, change) { cases.push([make(name, css, inner), x, y, change]); }
go('noread', '', '', 300, 800, function (s) { s.c.style.height = '300px'; s.c.style.height = '900px'; return at(s); });
go('none', '', '', 300, 800, function (s) { s.style.display = 'none'; s.style.display = ''; return at(s); });
go('grow', '', '', 300, 800, function (s) { s.style.width = s.style.height = '200px'; return at(s) + ' height ' + s.scrollHeight; });
go('shrink', '', '', 300, 800, function (s) { s.c.style.width = '150px'; s.c.style.height = '300px'; return at(s); });
go('rtl', 'direction:rtl', '', -300, 800, function (s) { s.style.width = s.style.height = '200px'; return at(s); });
go('column-reverse', 'display:flex;flex-direction:column-reverse', '<div class=c style="flex:none"></div>', 100, -800,
    function (s) { s.style.height = '200px'; return at(s); });
go('nested', '', '<div class=s style="width:150px;height:900px"><div class=c style="height:2000px"></div></div>', 0, 800, function (s) {
	s.c.scrollTop = 1100;
	s.c.style.height = '1200px';
	var first = at(s.c);
	s.c.style.height = '300px';
	return first + ' then ' + at(s.c) + ' in ' + at(s);
});

// A child moved off its place in the flow leaves the room it takes there to scroll over (only in a box that scrolls).
function sized(s) { var place = at(s); return place + ' of ' + s.scrollWidth + 'x' + s.scrollHeight; }
go('translated', '', '', 300, 800, function (s) { s.c.style.transform = 'translate(-250px,-600px)'; return sized(s); });
go('relative', '', '', 300, 800, function (s) { s.c.style.cssText = 'position:relative;left:-250px;top:-600px'; return sized(s); });
go('sticky', '', '<div class=c></div><div style="position:sticky;bottom:0;height:50px"></div>', 0, 0, sized);
go('visible', 'overflow:visible', '<div class=c style="position:relative;left:-250px;top:-600px"></div>', 0, 0, sized);

// What counts around the content: a grandchild's margin does not, the padding goes round the flow and not round a box placed
// out of it, and a box cut off at the start or of no size counts on neither axis.
go('grandchild', '', '<div><div class=c style="margin:0 9px 21px 0"></div></div>', 0, 0, sized);
go('placed', 'padding:7px 11px 13px 17px', '<div style="position:absolute;left:0;top:0;width:400px;height:900px"></div>', 0, 0, sized);
go('off-left', 'padding:7px 11px 13px 17px', '<div style="position:absolute;left:-9999px;top:5000px;width:10px;height:10px"></div>', 0, 0, sized);
go('no-size', '', '<div style="position:absolute;left:400px;top:900px;width:0;height:10px"></div>' +
    '<div style="position:relative;left:300px;top:500px;width:10px;height:0"></div>', 0, 0, sized);

// A box of no width whose rows are all placed is as tall as it says while it holds one, and nothing when it is empty.
go('rows', '', '<div style="position:absolute;left:0;top:0;height:4000px">' +
    '<div style="position:absolute;left:0;top:0;width:50px;height:20px"></div></div>', 0, 0, sized);
go('no-rows', '', '<div style="position:absolute;left:0;top:0;height:4000px"></div>', 0, 0, sized);

// A box out of the flow counts as a child of its containing block: a clip between them does not cut it, and one the
// scroller holds is cut at the start sides on its own.
go('dropdown', '', '<div style="overflow:hidden;height:20px">' +
    '<div style="position:absolute;top:50px;width:60px;height:300px"></div></div>', 0, 0, sized);
go('menu', '', '<div style="position:relative;height:20px"><div style="height:20px;overflow:hidden">' +
    '<div style="position:absolute;top:100%;width:60px;height:300px"></div></div></div>', 0, 0, sized);
go('hidden-off-left', '', '<div style="height:20px;overflow:hidden"><div style="height:2000px"></div>' +
    '<div style="position:absolute;left:-9999px;width:50px;height:20px"></div></div>', 0, 0, sized);
go('open-off-left', '', '<div style="height:20px"><div style="height:20px"></div>' +
    '<div style="position:absolute;left:-9999px;top:2000px;width:50px;height:20px"></div></div>', 0, 0, sized);

// A textarea scrolls the lines of its value, which are no boxes: its place is taken back to the end of them as it grows.
var area = document.createElement('textarea');
area.style.cssText = 'width:100px;height:60px;border:0;padding:0;line-height:20px;font-size:16px;resize:none';
area.value = 'a\n'.repeat(29) + 'a';
host.appendChild(area);

// A box grown with nothing read: its events tell the place was taken back.
var told = make('events', '', ''), scrolls = 0, ends = 0;
told.addEventListener('scroll', function () { scrolls++; });
told.addEventListener('scrollend', function () { ends++; });

cases.forEach(function (a) { a[0].scrollLeft = a[1]; a[0].scrollTop = a[2]; });
told.scrollLeft = 300;
told.scrollTop = 800;
area.scrollTop = 500;
setTimeout(function () {
	scrolls = ends = 0;
	cases.forEach(function (a) { console.log('EL ' + a[0].n + ' ' + a[3](a[0])); });
	area.style.height = '200px';
	console.log('EL textarea ' + area.scrollTop);
	told.style.width = told.style.height = '200px';
	setTimeout(function () {
		console.log('EL events ' + at(told) + ' scroll ' + scrolls + ' scrollend ' + ends);
	}, 600);
}, 500);
</script>
PAGE

# The page's own scroll, read after the document shrank: the end of what it scrolls over now.
cat > "$work/pages/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0}</style>
<body><div id="c" style="width:4000px;height:5000px"></div><script>
var c = document.getElementById('c'), events = 0;
addEventListener('scroll', function () { events++; });
function range(e) { return (e.scrollWidth - e.clientWidth) + ',' + (e.scrollHeight - e.clientHeight); }
scrollTo(3000, 4000);
setTimeout(function () {
	events = 0;
	c.style.width = '2000px';
	c.style.height = '3000px';
	var at = scrollX + ',' + scrollY;
	var end = range(document.documentElement);
	setTimeout(function () {
		console.log('PAGE ' + (at === end ? 'at the end' : at + ' not ' + end) + ' scroll ' + events);
	}, 500);
}, 500);
</script>
PAGE

# A box of the initial containing block wholly left of the page makes it no taller; one partly in view does.
cat > "$work/pages/offpage.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0}div{position:absolute;top:5000px;width:50px;height:20px}</style>
<body><div style="left:-9999px"></div><script>
var root = document.documentElement;
setTimeout(function () {
	var first = root.scrollHeight, seen = document.createElement('div');
	seen.style.left = '-10px';
	document.body.appendChild(seen);
	console.log('OFFPAGE ' + first + ' then ' + root.scrollHeight);
}, 300);
</script>
PAGE

# A box wholly above the page and far to its right: the root's own box keeps its width scrolled over when the root is
# its containing block, and nothing of it is when the initial containing block is.
cat > "$work/pages/rooted.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body,p{margin:0}html{position:relative;scrollbar-width:none}</style>
<body><p>x</p><div style="position:absolute;left:5000px;top:-100px;width:50px;height:20px"></div><script>
var root = document.documentElement;
function size() { return root.scrollWidth + 'x' + root.scrollHeight; }
setTimeout(function () {
	var held = size();
	root.style.position = 'static';
	console.log('ROOTED ' + held + ' then ' + size());
}, 300);
</script>
PAGE

# A drawer off the page's left, opened and shut by its transform: the page is tall only while some of it can be seen.
cat > "$work/pages/drawer.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body,p{margin:0}html{scrollbar-width:none}</style>
<body><p>x</p><div id="a" style="position:absolute;left:0;top:0;width:300px;height:4000px;transform:translateX(-300px)">r</div>
<script>
var root = document.documentElement, told = [];
function frames(f) { requestAnimationFrame(function () { requestAnimationFrame(f); }); }
function move(x) { a.style.transform = 'translateX(' + x + 'px)'; }
setTimeout(function () {
	told.push('shut ' + root.scrollHeight);
	move(-100);
	frames(function () {
		told.push('open ' + root.scrollHeight);
		move(-300);
		frames(function () {
			told.push('shut ' + root.scrollHeight);
			console.log('DRAWER ' + told.join(' '));
		});
	});
}, 300);
</script>
PAGE

# Boxes placed at the page's own level that are seen only by what is inside them: a list whose rows are all placed, and a
# column left of the page with a wider row.  The wheel scrolls down them; a script's scrollHeight does not tell that.
wheeled() {
	{
		printf '%s\n' '<!DOCTYPE html><meta charset="utf-8"><style>html,body,p{margin:0}html{scrollbar-width:none}</style><body><p>x</p>'
		printf '%s\n' "$2"
		printf '%s\n' "<script>addEventListener('keydown', function () { console.log('WHEEL $1 ' + Math.round(scrollY)); });</script>"
	} > "$work/pages/wheel-$1.html"
}
wheeled list '<div style="position:absolute;left:0;top:0;height:4000px"><div style="position:absolute;top:0;left:0;width:200px;height:20px">r</div></div>'
wheeled spill '<div style="position:absolute;left:-100px;top:0;width:100px;height:4000px"><div style="width:400px;height:20px">r</div></div>'
# A drawer whose panel slides into view inside a box that stays off the page's left: only a transform changes.
wheeled panel '<style>#a{transform:translateX(0)}#a.o{transform:translateX(300px);transition:transform .2s}</style>
<div style="position:absolute;left:-300px;top:0;width:300px"><div id="a"><div style="width:300px;height:4000px">r</div></div></div>
<script>setTimeout(function () { a.className = "o"; }, 300);</script>'

# A frame of the same site: its document's scroll and an element's, read after the frame grew and they shrank.
cat > "$work/pages/frame.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><body><iframe id="f" style="width:100px;height:100px;border:0"
 srcdoc="<style>html,body{margin:0}.s{position:absolute;left:0;top:0;width:100px;height:100px;overflow:auto;scrollbar-width:none}</style><div class=s id=s><div style='width:400px;height:900px'></div></div><div style='width:400px;height:900px'></div>"></iframe>
<script>
var f = document.getElementById('f');
setTimeout(function () {
	var w = f.contentWindow, s = w.document.getElementById('s'), events = 0;
	w.scrollTo(300, 800);
	s.scrollLeft = 300;
	s.scrollTop = 800;
	s.addEventListener('scroll', function () { events++; });
	setTimeout(function () {
		events = 0;
		f.style.width = f.style.height = '200px';
		s.style.width = s.style.height = '200px';
		var at = w.scrollX + ',' + w.scrollY, root = w.document.documentElement;
		var end = (root.scrollWidth - root.clientWidth) + ',' + (root.scrollHeight - root.clientHeight);
		var box = s.scrollLeft + ',' + s.scrollTop;
		setTimeout(function () {
			console.log('FRAME ' + (at === end ? 'at the end' : at + ' not ' + end) + ' element ' + box + ' scroll ' + events);
		}, 600);
	}, 500);
}, 500);
</script>
PAGE

# A scroller whose content is skipped for a while (far from the view, or hidden) keeps its place.
cat > "$work/pages/skipped.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
.s{width:100px;height:100px;overflow:auto;scrollbar-width:none}
.c{width:400px;height:900px}
</style><body><div class="s" id="far" style="content-visibility:auto"><div class=c></div></div>
<div class="s" id="hid"><div class=c></div></div><div style="height:20000px"></div><script>
var far = document.getElementById('far'), hid = document.getElementById('hid');
function at(s) { return s.scrollLeft + ',' + s.scrollTop; }
setTimeout(function () {
	far.scrollTo(300, 800);
	hid.scrollTo(300, 800);
	setTimeout(function () {
		scrollTo(0, 15000);
		hid.style.contentVisibility = 'hidden';
		setTimeout(function () {
			scrollTo(0, 0);
			hid.style.contentVisibility = '';
			setTimeout(function () {
				console.log('SKIP far ' + at(far) + ' hidden ' + at(hid));
			}, 500);
		}, 500);
	}, 300);
}, 300);
</script>
PAGE

# Very large boxes whose handlers go back to the end: the place written back and the script's end settle.
cat > "$work/pages/large.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
.s{width:73.7px;height:81.3px;overflow:auto;scrollbar-width:none}
</style><body><div id="host"></div><script>
var host = document.getElementById('host'), boxes = [];
[400000.3, 412345.7, 523456.1, 1234567.9, 2345678.3, 3456789.7, 4567890.1, 5678901.9].forEach(function (size) {
	var s = document.createElement('div'), c = document.createElement('div'), b = {s: s, n: 0};
	s.className = 's';
	c.style.width = c.style.height = size + 'px';
	s.appendChild(c);
	host.appendChild(s);
	s.addEventListener('scroll', function () { b.n++; s.scrollTop = 1e9; s.scrollLeft = 1e9; });
	boxes.push(b);
});
setTimeout(function () {
	boxes.forEach(function (b) { b.s.scrollTop = 1e9; b.s.scrollLeft = 1e9; });
	setTimeout(function () {
		var seen = boxes.map(function (b) { return b.n; });
		setTimeout(function () {
			var still = boxes.filter(function (b, i) { return b.n !== seen[i]; }).length;
			console.log('LARGE still firing ' + still);
		}, 500);
	}, 1000);
}, 300);
</script>
PAGE

# A box in a frame grown with nothing read: the painting of the frame takes its place back and tells it.
cat > "$work/pages/paint.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><body><iframe id="f" style="width:200px;height:200px;border:0"
 srcdoc="<style>html,body{margin:0}.s{width:100px;height:100px;overflow:auto;scrollbar-width:none}</style><div class=s id=s><div style='width:400px;height:900px'></div></div>"></iframe>
<script>
var f = document.getElementById('f');
setTimeout(function () {
	var s = f.contentWindow.document.getElementById('s'), scrolls = 0, ends = 0;
	s.scrollLeft = 300;
	s.scrollTop = 800;
	setTimeout(function () {
		s.addEventListener('scroll', function () { scrolls++; });
		s.addEventListener('scrollend', function () { ends++; });
		s.style.width = s.style.height = '200px';
		setTimeout(function () {
			var told = 'scroll ' + scrolls + ' scrollend ' + ends;
			console.log('PAINT ' + told + ' at ' + s.scrollLeft + ',' + s.scrollTop);
		}, 800);
	}, 500);
}, 500);
</script>
PAGE

# The server, on a port of the system's choice (a port a run before left is taken away first).
: > "$work/port"
/usr/bin/python3 -I - "$work/pages" > "$work/port" 2> "$work/server.log" <<'PY' &
import functools, http.server, sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
print(server.server_address[1], flush=True)
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "browser-scroll-settle-host-test: FAIL (server)"; exit 1; }

# The lines each page must print.
cat > "$work/expected" <<'LINES'
EL noread 300,800
EL none 300,800
EL grow 200,700 height 900
EL shrink 50,200
EL rtl -200,700
EL column-reverse 100,-700
EL nested 0,800 then 0,800 in 0,200
EL translated 300,800 of 400x900
EL relative 300,800 of 400x900
EL sticky 0,0 of 400x950
EL visible 0,0 of 150x300
EL grandchild 0,0 of 400x921
EL placed 0,0 of 400x900
EL off-left 0,0 of 128x120
EL no-size 0,0 of 100x100
EL rows 0,0 of 100x4000
EL no-rows 0,0 of 100x100
EL dropdown 0,0 of 100x350
EL menu 0,0 of 100x320
EL hidden-off-left 0,0 of 100x100
EL open-off-left 0,0 of 100x100
EL textarea 400
EL events 200,700 scroll 1 scrollend 1
PAGE at the end scroll 1
OFFPAGE 600 then 5020
ROOTED 5050x600 then 800x600
DRAWER shut 600 open 4000 shut 600
FRAME at the end element 200,700 scroll 1
SKIP far 300,800 hidden 300,800
LARGE still firing 0
PAINT scroll 1 scrollend 1 at 200,700
WHEEL list 1500
WHEEL spill 1500
WHEEL panel 1500
LINES

# Each page, run by the browser, and its lines in the order printed.
: > "$work/got"
for page in elements page offpage rooted drawer frame skipped large paint; do
	timeout 60 "$browser" --run --threads --settle-ms=4000 --width=800 --height=600 "http://127.0.0.1:$port/$page.html" > "$work/$page.out" 2>&1
	grep -o '\(EL\|PAGE\|OFFPAGE\|ROOTED\|DRAWER\|FRAME\|SKIP\|LARGE\|PAINT\) .*' "$work/$page.out" >> "$work/got"
done

# Three notches of the wheel, then a key that has the page tell where it is.
for page in wheel-list wheel-spill wheel-panel; do
	timeout 60 "$browser" --run --threads --settle-ms=1500 --width=800 --height=600 --wheel=100,100,500,500,500 --key=q "http://127.0.0.1:$port/$page.html" > "$work/$page.out" 2>&1
	grep -o 'WHEEL .*' "$work/$page.out" | tail -n 1 >> "$work/got"
done

if diff "$work/expected" "$work/got"; then
	echo "browser-scroll-settle-host-test: PASS"
	exit 0
fi
echo "browser-scroll-settle-host-test: FAIL"
exit 1
