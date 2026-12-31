#!/bin/sh
# Checks that min(), max(), clamp() and round() with a percentage are kept in the computed scroll-padding, stroke-width,
# stroke-dashoffset, stroke-dasharray and the lengths that place an SVG shape, and measured where they are used: by the
# scrolling, by the shapes' boxes and outlines, and by the drawing (of a clip-path's circle too).  Also that
# mask-position takes no three parts, which -webkit-mask-position and the mask shorthand take, and that the width of a
# border, an outline, a column rule and a text's stroke is no percentage.
# Last line: browser-css-percent-min-max-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-percent-min-max-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-percent-min-max-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; font-size: 10px; }
#s { width: 400px; height: 200px; overflow: hidden; position: relative; }
#far { position: absolute; left: 500px; top: 500px; width: 1500px; height: 1500px; }
#sheet { -webkit-mask-position: left 5px top; mask-position: top 10px left; }
@keyframes wide { from { stroke-width: min(10%, 60px); x: min(10%, 60px); } to { stroke-width: 0; x: 0px; } }
#moved { animation: wide 1000s -500s linear paused; }
</style>
<div id=s><div id=far></div></div><div id=sheet></div>
<svg id=v width=400 height=300 style="display:block">
<rect id=r width=50 height=50></rect><circle id=c r=5></circle><ellipse id=e></ellipse><path id=p d="M0 0H100"></path>
<rect id=named x="min(10%, 60px)" width=50 height=50></rect><rect id=moved width=50 height=50></rect>
<g style="stroke-width: min(10%, 60px)"><path id=heir d="M0 0H100"></path></g>
</svg>
<script>
var failed = 0;
function el(id) { return document.getElementById(id); }
function check(label, got, want) {
	if (String(got) !== want) {
		console.log('FAIL ' + label + ': ' + got + ', not ' + want);
		failed = 1;
	}
}
function computed(id, property, value, want) {
	el(id).style.setProperty(property, value);
	check(property + ' ' + value, getComputedStyle(el(id)).getPropertyValue(property), want);
	el(id).style.cssText = '';
}
function box(id, css, want) {
	el(id).style.cssText = css;
	var b = el(id).getBBox();
	check(id + ' ' + css, [b.x, b.y, b.width, b.height].map(function (n) { return Math.round(n * 10) / 10; }), want);
	el(id).style.cssText = '';
}
function inside(id, css, points, want) {
	el(id).style.cssText = css;
	check(id + ' ' + css, points.map(function (at) {
		var point = el('v').createSVGPoint();
		point.x = at[0];
		point.y = at[1];
		return el(id).isPointInStroke(point) ? 1 : 0;
	}).join(''), want);
	el(id).style.cssText = '';
}
function scrolled(css, want) {
	el('s').style.cssText = css;
	el('far').scrollIntoView({ block: 'start', inline: 'start' });
	check(css, el('s').scrollLeft + ' ' + el('s').scrollTop, want);
	el('s').scrollTo(0, 0);
	el('s').style.cssText = '';
}
function refused(property, value) {
	el('s').style.setProperty(property, value);
	check(property + ' ' + value, el('s').style.getPropertyValue(property), '');
	el('s').style.cssText = '';
}

/* The computed values keep the calculation. */
['min(10%, 60px)', 'max(10%, 60px)', 'clamp(1px, 10%, 60px)', 'round(10%, 3px)', 'calc(1px + min(10%, 60px))', 'min(10%, -5px)'].forEach(function (value) {
	computed('s', 'scroll-padding-top', value, value);
	computed('s', 'scroll-padding-left', value, value);
	['stroke-width', 'stroke-dashoffset', 'stroke-dasharray', 'x', 'y'].forEach(function (property) {
		computed('r', property, value, value);
	});
	['cx', 'cy', 'r'].forEach(function (property) { computed('c', property, value, value); });
	['rx', 'ry'].forEach(function (property) { computed('e', property, value, value); });
});
computed('r', 'stroke-dasharray', 'min(10%, 60px), 5px, max(1%, 2px)', 'min(10%, 60px), 5px, max(1%, 2px)');
computed('r', 'stroke-width', 'min(10px, 60px)', '10px');

/* What a shape's lengths come to: 400 by 300, whose diagonal is 353.55. */
box('r', 'x: min(10%, 60px); y: min(10%, 60px)', '40,30,50,50');
box('r', 'x: max(10%, 60px); y: max(10%, 60px)', '60,60,50,50');
box('r', 'x: min(10%, 60px); zoom: 2', '40,0,50,50');
box('r', 'x: min(10%, -5px)', '-5,0,50,50');
box('c', 'r: min(10%, 60px)', '-35.4,-35.4,70.7,70.7');
box('c', 'r: min(10%, -5px)', '0,0,0,0');
box('e', 'rx: min(10%, 60px); ry: min(10%, 60px)', '-40,-30,80,60');
box('named', '', '40,0,50,50');
box('moved', '', '20,0,50,50');

/* The outline of a stroke. */
var down = [[50, 15], [50, 17], [50, 18], [50, 25]];
inside('p', 'stroke-width: min(10%, 60px)', down, '1100');
inside('p', 'stroke-width: calc(10% - 1px)', down, '1100');
inside('p', 'stroke-width: calc(10% + 2px)', down, '1110');
inside('heir', '', down, '1100');
var along = [[5, 0], [17, 0], [19, 0], [30, 0], [37, 0], [50, 0]];
inside('p', 'stroke-width: 4px; stroke-dasharray: min(5%, 60px)', along, '110011');
inside('p', 'stroke-width: 4px; stroke-dasharray: 20px; stroke-dashoffset: min(5%, 60px)', along, '000110');

/* The scrolling. */
scrolled('scroll-padding: min(10%, 60px)', '460 480');
scrolled('scroll-padding: max(10%, 60px)', '440 440');
scrolled('scroll-padding: min(10%, -5px)', '500 500');

/* The values that are none. */
['top 10px left', 'left 10px top', 'right 3% center', 'center top 5px', '0 0, left 10px center'].forEach(function (value) {
	refused('mask-position', value);
});
['mask-position', '-webkit-mask-position'].forEach(function (property) {
	computed('s', property, 'left 10px top 5px', '10px 5px');
	computed('s', property, 'top left', '0% 0%');
});
check('-webkit-mask-position in a sheet', getComputedStyle(el('sheet')).maskPosition, '5px 0%');
computed('s', 'background-position', 'left 10px top', '10px 0%');
el('s').style.setProperty('mask', 'left 10px top');
check('mask', getComputedStyle(el('s')).maskPosition, '10px 0%');
['border-top-width', 'border-width', 'outline-width', 'column-rule-width', '-webkit-text-stroke-width', '-webkit-text-stroke'].forEach(function (property) {
	['10%', 'calc(10%)', 'min(10%, 5px)'].forEach(function (value) { refused(property, value); });
});
refused('border', '10% solid');
refused('outline', '10% solid');
computed('s', '-webkit-text-stroke-width', '2px', '2px');
console.log('VALUES ' + (failed ? 'bad' : 'ok'));
</script>
HTML

/usr/bin/python3 -I - "$browser" "$work" "$name" <<'PY'
import os
import subprocess
import sys

browser, work, name = sys.argv[1:]
failures = 0

out = subprocess.run([browser, "--run", "--settle-ms=300", "--width=800", "--height=600", os.path.join(work, "values.html")],
                     timeout=60, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True).stdout
print("\n".join(line for line in out.splitlines() if line.startswith(("FAIL", "VALUES"))))
failures += "VALUES ok" not in out.splitlines()

# What is drawn is what the same lengths in pixels or as percentages alone draw (400 by 300: 10% is 40, 30 and 35.355).
rows = [
    ("a rectangle", '<rect style="x: min(10%, 60px); y: max(10%, 5px)" width="50" height="50"/>', '<rect x="40" y="30" width="50" height="50"/>'),
    ("a circle", '<circle style="cx: 50%; cy: 50%; r: clamp(1px, 10%, 60px)"/>', '<circle cx="200" cy="150" r="10%"/>'),
    ("a stroke", '<path d="M50 50H350V250" fill="none" stroke="#00f" style="stroke-width: min(10%, 60px)"/>',
     '<path d="M50 50H350V250" fill="none" stroke="#00f" stroke-width="35.355"/>'),
    ("a stroke of a percentage and pixels", '<path d="M50 50H350V250" fill="none" stroke="#00f" style="stroke-width: calc(10% + 5px)"/>',
     '<path d="M50 50H350V250" fill="none" stroke="#00f" stroke-width="40.355"/>'),
    ("dashes", '<path d="M0 50H400" stroke="#00f" stroke-width="20" style="stroke-dasharray: min(10%, 60px) 10px; stroke-dashoffset: min(5%, 60px)"/>',
     '<path d="M0 50H400" stroke="#00f" stroke-width="20" stroke-dasharray="10% 10" stroke-dashoffset="5%"/>'),
    ("a clip", '<rect width="200" height="200" style="clip-path: circle(min(40%, 60px) at max(10%, 100px) min(50%, 500px))"/>',
     '<rect width="200" height="200" style="clip-path: circle(60px at 100px 100px)"/>'),
]
for what, one, other in rows:
    for zoom in ("1", "2"):
        pictures = []
        for which, body in (("a", one), ("b", other)):
            page = os.path.join(work, "draw-%s.html" % which)
            shot = os.path.join(work, "draw-%s.ppm" % which)
            with open(page, "w") as handle:
                handle.write('<!DOCTYPE html><body style="margin:0"><svg width="400" height="300" style="display:block;zoom:%s">%s</svg>' % (zoom, body))
            subprocess.run([browser, "--render", "--settle-ms=100", "--width=800", "--height=600", "--output=" + shot, page],
                           check=True, timeout=60, stdout=subprocess.DEVNULL)
            pictures.append(open(shot, "rb").read())
        blank = len(set(pictures[0][20:])) < 2
        good = pictures[0] == pictures[1] and not blank
        print("%s: %s at a zoom of %s" % ("ok" if good else "FAIL", what, zoom))
        failures += not good
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL"))
sys.exit(failures != 0)
PY
