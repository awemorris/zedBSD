#!/bin/sh
# Checks CSS Scroll Snap (layout/snap.c, page/snap.c): where a scroll container
# comes to rest for a script's scrolls, the wheel, a finger, the keys and the
# events of it, and how the properties compute.  On the Linux host, no other
# site.  Last line: browser-scroll-snap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-snap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-snap}
[ -x "$browser" ] || { echo "browser-scroll-snap-host-test: FAIL (build)"; exit 1; }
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

# A column of videos: a scroller 600 px high whose cards are 560 px and 16 px
# apart (a step of 576), each a position that may not be passed.  ?from=N
# starts there, ?append adds three cards, ?events counts the scroll events,
# ?back=N puts the scroller back where it started in the frame after a scroll
# event, for 100 ms from the event number N on.
# A q key writes where the scroller is.
cat > "$work/pages/feed.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
html, body { margin: 0; height: 100%; overflow: hidden; }
#app { position: absolute; inset: 0; display: flex; }
#feed { width: 400px; height: 600px; margin-top: 20px; overflow-x: hidden; overflow-y: scroll;
	scroll-snap-type: y mandatory; scroll-padding-top: 0; scrollbar-width: none; }
.card { position: relative; height: 560px; margin-bottom: 16px; contain: size layout;
	scroll-snap-align: start; scroll-snap-stop: always; }
</style><body><div id="app"><div id="feed"><div id="in"></div></div></div><script>
var feed = document.getElementById('feed'), inn = document.getElementById('in');
var query = new URLSearchParams(location.search);
function card(i) {
	var d = document.createElement('div');
	d.className = 'card';
	d.id = 'c' + i;
	d.tabIndex = 0;
	d.textContent = 'card ' + i;
	return d;
}
for (var i = 0; i < 9; i++)
	inn.appendChild(card(i));
if (query.has('append')) {
	for (var i = 9; i < 12; i++)
		inn.appendChild(card(i));
}
if (query.has('from'))
	feed.scrollTo(0, +query.get('from'));
document.getElementById('c0').focus({preventScroll: true});
if (query.has('back')) {
	var turns = 0, until = 0, start = feed.scrollTop;
	feed.addEventListener('scroll', function () {
		turns++;
		if (turns === +query.get('back'))
			until = performance.now() + 100;
		if (performance.now() < until)
			requestAnimationFrame(function () { feed.scrollTop = start; });
	});
}
var seen = [], places = {};
if (query.has('events')) {
	feed.addEventListener('scroll', function () {
		seen.push('s');
		if (feed.scrollTop > 100 && feed.scrollTop < 576)
			places[feed.scrollTop] = true;
	});
	feed.addEventListener('scrollend', function () { seen.push('e'); });
}
addEventListener('keydown', function (e) {
	if (e.key !== 'q')
		return;
	if (query.has('events')) {
		var scrolls = seen.filter(function (k) { return k === 's'; }).length;
		var ends = seen.filter(function (k) { return k === 'e'; }).length;
		console.log('EV scrolls ' + (scrolls >= 1) + ' scrollend ' + ends + ' last ' + seen[seen.length - 1] +
		    ' between ' + (Object.keys(places).length >= 2));
	}
	console.log('AT ' + feed.scrollTop);
});
</script>
PAGE

# The column in a frame from another origin of the same server.
cat > "$work/pages/keys.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}iframe{border:0;width:500px;height:600px;display:block}</style>
<body><iframe id="f"></iframe><script>
document.getElementById('f').src = 'http://localhost:' + location.port + '/feed.html' + location.search;
</script>
PAGE

# The script's scrolls of the same column, each from the top.
cat > "$work/pages/script.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
html, body { margin: 0; height: 100%; overflow: hidden; }
#feed { width: 400px; height: 600px; overflow-y: scroll; scroll-snap-type: y mandatory; scrollbar-width: none; }
.card { height: 560px; margin-bottom: 16px; contain: size layout; scroll-snap-align: start; scroll-snap-stop: always; }
</style><body><div id="feed"></div><script>
var feed = document.getElementById('feed');
for (var i = 0; i < 9; i++) {
	var d = document.createElement('div');
	d.className = 'card';
	d.id = 'c' + i;
	d.tabIndex = 0;
	feed.appendChild(d);
}
function from0(name, move) {
	feed.scrollTo(0, 0);
	move();
	console.log('SC ' + name + ' ' + feed.scrollTop);
}
var c1 = document.getElementById('c1');
[100, 287, 289, 400].forEach(function (y) { from0('to ' + y, function () { feed.scrollTo(0, y); }); });
from0('top 400', function () { feed.scrollTop = 400; });
from0('into nearest', function () { c1.scrollIntoView({block: 'nearest'}); });
from0('into center', function () { c1.scrollIntoView({block: 'center'}); });
from0('into end', function () { c1.scrollIntoView({block: 'end'}); });
from0('focus', function () { c1.focus(); });
// A scroll by a distance goes on to the next position that way; an addition to the place is a scroll to a place.
from0('by 50', function () { feed.scrollBy(0, 50); });
from0('by 1300', function () { feed.scrollBy(0, 1300); });
feed.scrollTo(0, 576);
feed.scrollBy(0, -50);
console.log('SC by back ' + feed.scrollTop);
from0('added 100', function () { feed.scrollTop += 100; });
</script>
PAGE

# Smooth scrolls: they take their time and have one scrollend, a scroll made at once takes over, and a smooth
# reveal of nested scrollers ends where an instant one does.
cat > "$work/pages/motion.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
html, body { margin: 0; height: 100%; overflow: hidden; }
#feed, #plain { width: 400px; height: 600px; overflow-y: scroll; scrollbar-width: none; }
#feed { scroll-snap-type: y mandatory; }
.card { height: 560px; margin-bottom: 16px; scroll-snap-align: start; scroll-snap-stop: always; }
#plain { position: absolute; left: 400px; top: 0; }
#outer { position: absolute; left: 0; top: 0; width: 200px; height: 300px; overflow: auto; visibility: hidden; }
#inner { height: 200px; overflow: auto; }
</style><body><div id="feed"></div><div id="plain"><div style="height:3000px"></div></div>
<div id="outer"><div style="height:500px"></div><div id="inner"><div style="height:600px"></div>
<div id="target" style="height:50px"></div><div style="height:600px"></div></div><div style="height:500px"></div></div>
<script>
var feed = document.getElementById('feed'), plain = document.getElementById('plain');
var outer = document.getElementById('outer'), inner = document.getElementById('inner');
var target = document.getElementById('target');
for (var i = 0; i < 9; i++) {
	var d = document.createElement('div');
	d.className = 'card';
	d.id = 'c' + i;
	feed.appendChild(d);
}
function watch(box, to, done) {
	var places = {}, ends = 0, took = 0, start = performance.now();
	function step() {
		if (box.scrollTop > 0 && box.scrollTop !== to)
			places[box.scrollTop] = true;
	}
	function end() {
		ends++;
		took = performance.now() - start;
	}
	box.addEventListener('scroll', step);
	box.addEventListener('scrollend', end);
	setTimeout(function () {
		box.removeEventListener('scroll', step);
		box.removeEventListener('scrollend', end);
		done(Object.keys(places).length >= 2, ends, took);
	}, 900);
}
function into() {
	// A card's step, 576 pixels, takes sqrt(576) / 60 s = 400 ms.
	watch(feed, 576, function (between, ends, took) {
		console.log('MO into ' + between + ' ' + ends + ' ' + feed.scrollTop + ' ' + (took >= 380 && took < 800));
		plainly();
	});
	document.getElementById('c1').scrollIntoView({behavior: 'smooth', block: 'nearest'});
	console.log('MO at-start ' + feed.scrollTop);
}
function plainly() {
	watch(plain, 400, function (between, ends) {
		console.log('MO plain ' + between + ' ' + ends + ' ' + plain.scrollTop);
		taken();
	});
	plain.scrollTo({top: 400, behavior: 'smooth'});
}
function taken() {
	watch(plain, 2000, function (between, ends) {
		console.log('MO taken ' + ends + ' ' + plain.scrollTop);
		refused();
	});
	plain.scrollTo({top: 2000, behavior: 'smooth'});
	setTimeout(function () { plain.scrollTo(0, 0); }, 100);
}
function refused() {
	[function () { return plain.scrollTo({top: 0, behavior: 'fast'}); },
	    function () { return target.scrollIntoView({behavior: 'slow'}); },
	    function () { return plain.scrollBy({top: 0, behavior: 'instant'}); }].forEach(function (call, i) {
		call().then(function () { console.log('MO refused ' + i + ' no'); }, function (e) { console.log('MO refused ' + i + ' ' + e.constructor.name); });
	});
	nested();
}
function nested() {
	outer.scrollTop = 0;
	inner.scrollTop = 0;
	target.scrollIntoView({behavior: 'smooth'});
	setTimeout(function () {
		console.log('MO nested ' + inner.scrollTop + ' ' + outer.scrollTop);
		framed();
	}, 900);
}
// Puts both scrollers back at their top, and goes on once the events of that are past.
function rested(next) {
	feed.scrollTo(0, 0);
	plain.scrollTo(0, 0);
	setTimeout(next, 200);
}
// A page's one animation frame asked for just before a smooth scroll must not stop it.
function framed() {
	rested(function () {
		watch(feed, 576, function (between, ends) {
			console.log('MO framed ' + between + ' ' + ends + ' ' + feed.scrollTop);
			repeated();
		});
		requestAnimationFrame(function () {});
		document.getElementById('c1').scrollIntoView({behavior: 'smooth', block: 'nearest'});
	});
}
// The same smooth scroll asked for again every 30 ms goes on, and arrives.
function repeated() {
	rested(function () {
		var n = 0, again;
		watch(feed, 576, function (between, ends, took) {
			console.log('MO repeated ' + ends + ' ' + feed.scrollTop + ' ' + (took >= 380 && took < 800));
			listened();
		});
		again = setInterval(function () {
			if (++n === 30)
				clearInterval(again);
			document.getElementById('c1').scrollIntoView({behavior: 'smooth', block: 'nearest'});
		}, 30);
	});
}
// A smooth scroll a scroll listener starts takes its steps too.
function listened() {
	rested(function () {
		watch(feed, 576, function (between, ends) {
			console.log('MO listener ' + between + ' ' + ends + ' ' + feed.scrollTop);
			shrunk();
		});
		plain.addEventListener('scroll', function () {
			feed.scrollTo({top: 576, behavior: 'smooth'});
		}, {once: true});
		plain.scrollTo(0, 10);
	});
}
// Content that shrinks under a smooth scroll ends it at the new end, with one scrollend.
function shrunk() {
	rested(function () {
		watch(plain, 300, function (between, ends) {
			console.log('MO shrunk ' + ends + ' ' + plain.scrollTop);
		});
		plain.scrollTo({top: 2000, behavior: 'smooth'});
		setTimeout(function () { plain.firstElementChild.style.height = '900px'; }, 150);
	});
}
into();
</script>
PAGE

# Smooth scrolls of axes the person cannot move (overflow hidden): a script moves them, and no other axis is lost.
cat > "$work/pages/hidden.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}.s{width:300px;height:200px}.w{width:3000px;height:3000px}
.c{flex:none;width:300px;height:100px;scroll-snap-align:start}</style>
<div class="s" id="h" style="overflow:hidden"><div class="w"></div></div>
<div class="s" id="held" style="overflow:hidden"><div class="w"></div></div>
<div class="s" id="down" style="overflow-x:hidden;overflow-y:auto"><div class="w"></div></div>
<div class="s" id="across" style="overflow-x:auto;overflow-y:hidden"><div class="w"></div></div>
<div class="s" id="snap" style="overflow:hidden;scroll-snap-type:x mandatory;display:flex"><div class="c"></div><div class="c"></div><div class="c"></div></div>
<script>
var $ = function (i) { return document.getElementById(i); };
var cases = [
	['h', function () { $('h').scrollTo({left: 500, behavior: 'smooth'}); }],
	['held', function () { $('held').scrollLeft = 500; $('held').scrollTo({left: 900, behavior: 'smooth'}); }],
	['down', function () { $('down').scrollLeft = 100; $('down').scrollTo({top: 500, behavior: 'smooth'}); }],
	['across', function () { $('across').scrollBy({top: 300, behavior: 'smooth'}); }],
	['snap', function () { $('snap').scrollBy({left: 300, behavior: 'smooth'}); }]];
function next(i) {
	if (i === cases.length)
		return;
	cases[i][1]();
	setTimeout(function () {
		var e = $(cases[i][0]);
		console.log('SC ' + cases[i][0] + ' ' + e.scrollLeft + ',' + e.scrollTop);
		next(i + 1);
	}, 1200);
}
next(0);
</script>
PAGE

# A scroller that snaps down and hides its sideways overflow, which a script scrolled: the person's moves keep it.
cat > "$work/pages/side.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
#f{width:300px;height:400px;overflow-x:hidden;overflow-y:auto;scroll-snap-type:y mandatory}
.c{width:1000px;height:400px;scroll-snap-align:start}</style>
<div id="f"><div class="c"></div><div class="c"></div><div class="c"></div><div class="c"></div></div><script>
var f = document.getElementById('f');
f.scrollLeft = 50;
addEventListener('keyup', function (e) {
	if (e.key === 'q')
		console.log('AT ' + f.scrollLeft + ',' + f.scrollTop);
});
</script>
PAGE

# A field inside a scroller, in a frame from another origin: an arrow is the field's and does not scroll the box around it.
cat > "$work/pages/field.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;overflow:hidden}
#f{width:300px;height:300px;overflow:auto}#i{height:1000px}</style>
<div id="f"><div id="i"><input id="t" value="x"></div></div><script>
document.getElementById('t').focus();
addEventListener('keydown', function (e) {
	if (e.key === 'q')
		console.log('AT ' + document.getElementById('f').scrollTop);
});
</script>
PAGE
cat > "$work/pages/field-frame.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}iframe{border:0;width:500px;height:600px;display:block}</style>
<body><iframe id="f"></iframe><script>
document.getElementById('f').src = 'http://localhost:' + location.port + '/field.html';
</script>
PAGE

# A scroller 300 px square, given a new style and content for each case.
cat > "$work/pages/cases.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
#feed{width:300px;height:300px;overflow:auto;scrollbar-width:none;position:relative}
#in{position:relative} .a{box-sizing:border-box}</style><body><div id="feed"><div id="in"></div></div><script>
var feed = document.getElementById('feed'), inn = document.getElementById('in');
function make(css, html, innerCss) {
	feed.style.cssText = css;
	inn.style.cssText = innerCss || '';
	inn.innerHTML = html;
	feed.scrollTo(0, 0);
	void feed.scrollHeight;
}
function rows(n, h, css) {
	var s = '';
	for (var i = 0; i < n; i++)
		s += '<div class=a id=r' + i + ' style="height:' + h + 'px;' + (css || '') + '">' + i + '</div>';
	return s;
}
function at(y, x) {
	feed.scrollTo(x || 0, y);
	return feed.scrollLeft + ',' + feed.scrollTop;
}
function each(name, list, x) {
	console.log('CASE ' + name + ' ' + list.map(function (v) {
		return x ? v + '>' + at(0, v) : v + '>' + at(v);
	}).join(' '));
}

// The computed values, and the values that are not one.
make('scroll-snap-type:y proximity', '<div style="scroll-snap-align:start start"></div><div style="scroll-snap-align:start end"></div>');
console.log('CS type ' + getComputedStyle(feed).scrollSnapType);
console.log('CS align ' + getComputedStyle(inn.children[0]).scrollSnapAlign + '/' + getComputedStyle(inn.children[1]).scrollSnapAlign);
console.log('CS stop ' + getComputedStyle(inn.children[0]).scrollSnapStop);
console.log('CS supports ' + [
	['scroll-snap-type', 'y mandatory'], ['scroll-snap-type', 'mandatory'], ['scroll-snap-type', 'mandatory y'],
	['scroll-snap-type', 'none mandatory'], ['scroll-snap-type', 'x y'], ['scroll-snap-align', 'start start start']
].map(function (p) { return CSS.supports(p[0], p[1]); }).join(' '));

// Short areas 500 px apart, so no area is larger than the port and only the distance counts.
make('scroll-snap-type:y proximity', '<div style="height:20px;scroll-snap-align:start"></div><div style="height:480px"></div>'.repeat(20));
each('proximity', [100, 101, 399, 400]);
make('scroll-snap-type:y mandatory', rows(5, 700, 'scroll-snap-align:start'));
each('tall', [0, 390, 400, 410, 560]);
make('scroll-snap-type:y mandatory', rows(30, 100));
each('no-areas', [140]);
make('scroll-snap-type:y mandatory', rows(3, 100, 'scroll-snap-align:start') + '<div style="height:900px"></div>');
each('far', [900]);
make('scroll-snap-type:y mandatory', rows(10, 200, 'scroll-snap-align:start'));
each('tie', [100, 300]);
make('scroll-snap-type:y mandatory;scroll-padding:20px 0 30px', rows(20, 100, 'scroll-snap-align:start;scroll-margin:5px 0 7px'));
each('padding-margin', [120, 160, 230]);
make('scroll-snap-type:y mandatory', rows(10, 100, 'scroll-snap-align:start'));
document.getElementById('r2').style.transform = 'translateY(20px)';
each('translate', [215]);
var nested = function (overflow) {
	return '<div style="height:100px;scroll-snap-align:start"></div><div style="height:200px;overflow:' + overflow +
	    '"><div style="height:50px;scroll-snap-align:start"></div></div><div style="height:900px"></div>';
};
make('scroll-snap-type:y mandatory', nested('hidden'));
each('nested-hidden', [90]);
make('scroll-snap-type:y mandatory', nested('clip'));
each('nested-clip', [90]);
make('scroll-snap-type:y mandatory', '<div style="height:2000px"></div>' +
    '<div style="position:absolute;top:333px;height:20px;width:9px;scroll-snap-align:start"></div>');
each('absolute', [100, 900]);
make('scroll-snap-type:x mandatory;direction:rtl', '<div style="display:flex">' +
    '<div style="scroll-snap-align:start;flex:none;width:200px;height:50px">x</div>'.repeat(8) + '</div>');
each('rtl', [-90, -110], true);
make('scroll-snap-type:block mandatory;writing-mode:vertical-rl', '<div>' +
    '<div style="scroll-snap-align:start;width:200px;height:50px">x</div>'.repeat(8) + '</div>');
each('vertical', [-90, -110], true);
</script>
PAGE

# A list that adds items as it is scrolled near its end: nothing in it may not be passed, so a run of the wheel goes
# on over the end it had when it started.
cat > "$work/pages/lazy.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0;height:100%;overflow:hidden}
#feed{width:400px;height:300px;overflow:auto;scrollbar-width:none;scroll-snap-type:y proximity}</style>
<body><div id="feed" tabindex="0"></div><script>
var feed = document.getElementById('feed');
function add(n) {
	for (var i = 0; i < n; i++) {
		var d = document.createElement('div');
		d.style.cssText = 'height:100px;scroll-snap-align:start';
		feed.appendChild(d);
	}
}
add(8);
feed.addEventListener('scroll', function () {
	if (feed.scrollTop + feed.clientHeight > feed.scrollHeight - 20 && feed.scrollHeight < 20000)
		add(20);
});
addEventListener('keydown', function (e) {
	if (e.key === 'q')
		console.log('AT ' + feed.scrollTop);
});
</script>
PAGE

# A proximity list with one position, at its top.
cat > "$work/pages/glide.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0;height:100%;overflow:hidden}
#feed{width:400px;height:300px;overflow:auto;scrollbar-width:none;scroll-snap-type:y proximity}</style>
<body><div id="feed"><div style="height:100px;scroll-snap-align:start"></div><div style="height:3000px"></div></div><script>
addEventListener('keydown', function (e) {
	if (e.key === 'q')
		console.log('AT ' + Math.round(document.getElementById('feed').scrollTop));
});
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
[ -n "$port" ] || { echo "browser-scroll-snap-host-test: FAIL (server)"; exit 1; }
base="http://127.0.0.1:$port"
: > "$work/got"
: > "$work/expected"

# Runs one page with the options given and keeps its lines, each after the name of the case.
run() {
	name=$1
	page=$2
	shift 2
	timeout 60 "$browser" --run --width=800 --height=600 "$@" "$base/$page" > "$work/$name.out" 2>&1
	grep -o '\(AT\|EV\|SC\|CS\|MO\|CASE\) .*' "$work/$name.out" | sed "s/^/$name: /" >> "$work/got"
}

# The lines a case must print (the name of the case before each).
expect() {
	name=$1
	shift
	for line in "$@"; do
		echo "$name: $line" >> "$work/expected"
	done
}

run script script.html
expect script "SC to 100 0" "SC to 287 0" "SC to 289 576" "SC to 400 576" "SC top 400 576" \
    "SC into nearest 576" "SC into center 576" "SC into end 576" "SC focus 576" \
    "SC by 50 576" "SC by 1300 576" "SC by back 0" "SC added 100 0"

run motion motion.html --settle-ms=9000
expect motion "MO at-start 0" "MO into true 1 576 true" "MO plain true 1 400" "MO taken 1 0" \
    "MO refused 0 TypeError" "MO refused 1 TypeError" "MO refused 2 no" "MO nested 600 500" "MO framed true 1 576" \
    "MO repeated 1 576 true" "MO listener true 1 576" "MO shrunk 1 300"

run hidden hidden.html --settle-ms=9000
expect hidden "SC h 500,0" "SC held 900,0" "SC down 100,500" "SC across 0,300" "SC snap 300,0"

run side-drag side.html --drag=150,200,200 --key=q
expect side-drag "AT 50,400"
run side-wheel side.html --wheel=150,200,120 --key=q
expect side-wheel "AT 50,400"
run side-fling side.html --fling=150,200,1000,60 --key=q
expect side-fling "AT 50,400"

run cases cases.html
expect cases "CS type y" "CS align start/start end" "CS stop normal" \
    "CS supports true false false false false false" \
    "CASE proximity 100>0,0 101>0,101 399>0,399 400>0,500" \
    "CASE tall 0>0,0 390>0,390 400>0,400 410>0,400 560>0,700" \
    "CASE no-areas 140>0,140" \
    "CASE far 900>0,200" \
    "CASE tie 100>0,0 300>0,200" \
    "CASE padding-margin 120>0,75 160>0,175 230>0,275" \
    "CASE translate 215>0,220" \
    "CASE nested-hidden 90>0,0" \
    "CASE nested-clip 90>0,100" \
    "CASE absolute 100>0,333 900>0,333" \
    "CASE rtl -90>0,0 -110>-200,0" \
    "CASE vertical -90>0,0 -110>-200,0"

# The wheel: a notch goes on to the next card, a small turn goes back, and a run of turns passes one card only.
run wheel40 feed.html --wheel=200,300,40 --key=q
expect wheel40 "AT 0"
run wheel100 feed.html --wheel=200,300,100 --key=q
expect wheel100 "AT 576"
run wheel800 feed.html --wheel=200,300,100,100,100,100,100,100,100,100 --key=q
expect wheel800 "AT 576"
run wheel-twice feed.html --wheel=200,300,100 --wheel=200,300,100 --key=q
expect wheel-twice "AT 1152"
run wheel-back "feed.html?from=576" --wheel=200,300,-100 --key=q
expect wheel-back "AT 0"

# A page that puts the scroller back in answer to the scroll (before it settles, or while it does) does not undo the turn.
run wheel-put-back "feed.html?back=1" --wheel=200,300,150 --key=q
expect wheel-put-back "AT 576"
run wheel-put-back-small "feed.html?back=1" --wheel=200,300,40 --key=q
expect wheel-put-back-small "AT 0"
run wheel-put-back-late "feed.html?back=2" --wheel=200,300,150 --key=q
expect wheel-put-back-late "AT 576"
run wheel-put-back-threads "feed.html?back=1" --threads --wheel=200,300,150 --key=q
expect wheel-put-back-threads "AT 576"

# A notch of the wheel is as far at any scale of the screen, and goes on to the next card at a large one too.
run wheel-scale feed.html --device-scale=3 --wheel=200,300,100 --key=q
expect wheel-scale "AT 576"

# Twenty-six notches over a list that grows as they arrive: 2600, past the end the list had at first (500).
notches=100
for i in 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26; do
	notches="$notches,100"
done
run lazy lazy.html --wheel=100,100,$notches --key=q
expect lazy "AT 2600"

# A finger: a short drag goes back, a long one goes on one card.
run drag20 feed.html --drag=200,300,20 --key=q
expect drag20 "AT 0"
run drag200 feed.html --drag=200,300,200 --key=q
expect drag200 "AT 576"
run drag1500 feed.html --drag=200,300,500,500,500 --key=q
expect drag1500 "AT 576"

# A finger that lets go: the column goes to where a glide at its speed would come to rest, and there to a card
# (the nearest one for a finger that rested); no card is passed, however hard the flick.
run fling-rest200 feed.html --fling=200,300,0,200 --key=q
expect fling-rest200 "AT 0"
run fling-rest320 feed.html --fling=200,300,0,320 --key=q
expect fling-rest320 "AT 576"
run fling-flick feed.html --fling=200,300,1000,60 --key=q
expect fling-flick "AT 576"
run fling-hard feed.html --fling=200,300,6000,60 --key=q
expect fling-hard "AT 576"
run fling-back "feed.html?from=576" --fling=200,300,-1000,-60 --key=q
expect fling-back "AT 0"
run fling-scale feed.html --device-scale=3 --fling=600,900,3000,180 --key=q
expect fling-scale "AT 576"
run fling-events "feed.html?events" --fling=200,300,1000,60 --key=q
expect fling-events "EV scrolls true scrollend 1 last e between true" "AT 576"

# Where a proximity container has no position near the end of the glide, it goes where the glide would: from 60
# at 1000 px/s, 0.4995 (1000 - 10) = 494.5 further.
run fling-glide glide.html --fling=100,100,1000,60 --key=q
expect fling-glide "AT 555"

# The same from a view whose input runs on the page's own threads.
run threads-wheel feed.html --threads --wheel=200,300,100,100,100 --key=q
expect threads-wheel "AT 576"
run threads-drag feed.html --threads --drag=200,300,200 --key=q
expect threads-drag "AT 576"
run threads-drag20 feed.html --threads --drag=200,300,20 --key=q
expect threads-drag20 "AT 0"
run threads-fling feed.html --threads --fling=200,300,1000,60 --key=q
expect threads-fling "AT 576"
run threads-fling-rest feed.html --threads --fling=200,300,0,20 --key=q
expect threads-fling-rest "AT 0"

# The keys: an arrow or a page key goes to the next card, End and Home past every one.  The column is in a
# frame of another origin.
run down keys.html --threads --click=200,300 --key=ArrowDown,q
expect down "AT 576"
run pagedown keys.html --threads --click=200,300 --key=PageDown,q
expect pagedown "AT 576"
run space keys.html --threads --click=200,300 --key=Space,q
expect space "AT 576"
run up "keys.html?from=1152" --threads --click=200,300 --key=ArrowUp,q
expect up "AT 576"
run ends keys.html --threads --click=200,300 --key=End,q,Home,q
expect ends "AT 4584" "AT 0"

# A held key repeats while the column moves: it goes on to the next card and from there to the one after.
run held keys.html --threads --click=200,300 --key=hold+ArrowDown,q
expect held "AT 1152"

# The keys of the document itself reach a box around the focus before the page.
run own-down feed.html --key=ArrowDown,q
expect own-down "AT 576"
run own-pagedown feed.html --threads --key=PageDown,q
expect own-pagedown "AT 576"
run own-ends feed.html --threads --key=End,q,Home,q
expect own-ends "AT 4584" "AT 0"

# An arrow in a field does not scroll the box around it, in a frame too (the wheel moves the box 40 px first).
run field field-frame.html --threads --click=10,10 --wheel=10,10,40 --key=ArrowDown,q
expect field "AT 40"

# The events of one wheel: scroll, the frames of the way to the position, and one scrollend at the end.
run events "feed.html?events" --wheel=200,300,100 --key=q
expect events "EV scrolls true scrollend 1 last e between true" "AT 576"

# Cards added later are positions too.
run append "feed.html?append&from=4608" --wheel=200,300,100 --wheel=200,300,100 --key=q
expect append "AT 5760"

if diff "$work/expected" "$work/got"; then
	echo "browser-scroll-snap-host-test: PASS"
	exit 0
fi
echo "browser-scroll-snap-host-test: FAIL"
exit 1
