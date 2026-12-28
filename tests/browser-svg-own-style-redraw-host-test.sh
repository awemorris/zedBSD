#!/bin/sh
# Checks when an inline svg's picture is drawn again on the Linux host as a
# script changes the svg's own class and style attribute: not for what moves
# or fades its box alone (the pixels drawn are counted by --stats), and drawn
# again for what the picture is made of, so that each change ends in the same
# pixels as a page that starts in it.
# Last line: browser-svg-own-style-redraw-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-own-style-redraw-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-own-style-redraw.XXXXXX")}
name=browser-svg-own-style-redraw-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

/usr/bin/python3 - "$work" <<'PY'
import sys

work = sys.argv[1]

# Changes of the box alone, twenty of them: the picture's rectangle is filled once.
page = ('<!DOCTYPE html><style>.on { transform: translate(9px, 0); opacity: .9 } svg { position: absolute }</style>'
    '<svg id="s" width="100" height="100"><rect width="80" height="50" fill="#080"/></svg>'
    '<script>var n = 0, s = document.getElementById("s"); setInterval(function () { if (n < 20) { n++; %s } }, 50)</script>')
moves = {
    'transform': 's.style.transform = "translate(" + n + "px, 0)";',
    'opacity': 's.style.opacity = 1 - n / 50;',
    'left': 's.style.left = n + "px";',
    'class': 's.setAttribute("class", n % 2 ? "on" : "");',
}
for name, change in moves.items():
    open(f'{work}/move-{name}.html', 'w').write(page % change)

# Changes the picture is drawn of, and some of the box: from the start, and by a script.
page = ('<!DOCTYPE html><style>.fill { fill: #c00 } .stroke { stroke: #00c; stroke-width: 9px } .fade { opacity: .4 }'
    '.turn { transform: translate(30px, 20px) rotate(10deg) } .clip { clip-path: circle(80px at 150px 150px) }'
    '.font { font-size: 40px; color: #0a0 } .inner rect { fill: #08c } .hidden { visibility: hidden }'
    '.gray { filter: grayscale(1) } .rule { fill-rule: evenodd; fill-opacity: .3 } .url { clip-path: url(#c) }</style>'
    '<body style="margin: 20px"><svg id="s" width="300" height="300" %s><clipPath id="c"><rect width="150" height="90"/></clipPath>'
    '<rect x="20" y="20" width="90" height="90"/><path d="M120 20h100v100h-100zM140 40h50v50h-50z" stroke="currentColor"/>'
    '<text x="20" y="200">Text</text><rect x="1em" y="220" width="2em" height="400" opacity=".5"/></svg>%s')
changes = [('class', name) for name in ('fill', 'stroke', 'fade', 'turn', 'clip', 'font', 'inner', 'hidden', 'gray', 'rule', 'url')]
changes += [('style', text) for text in (
    'fill: #c00', 'stroke:#00c;stroke-width:7px', 'opacity:.3', 'transform: scale(1.4) translate(20px, 30px)', 'overflow: visible',
    'fill-opacity:.4;left:10px;position:relative', 'font-size: 30px; opacity: .9', 'clip-path: url(#c); transform: none',
    '--q: 1; color: #0c0', 'visibility: hidden; opacity: 1', 'filter: blur(3px)', 'margin: 20px; width: 200px; height: 200px',
    'opacity: 1; /* a; b */ fill: #c00', 'stroke-dasharray: 9 4; stroke: red')]
for index, (attribute, value) in enumerate(changes):
    script = f'<script>setTimeout(function () {{ document.getElementById("s").setAttribute("{attribute}", "{value}"); }}, 300)</script>'
    open(f'{work}/state-{index}-start.html', 'w').write(page % (f'{attribute}="{value}"', ''))
    open(f'{work}/state-{index}-change.html', 'w').write(page % ('', script))
PY

# The box moved: 80 by 50 pixels (counted with one past the edge of a row) filled, once.
for page in transform opacity left class; do
	drawn=$(timeout 60 "$browser" --render --threads --stats --settle-ms=2000 --width=300 --height=200 --output="$work/move.ppm" "$work/move-$page.html" 2>&1 |
	    sed -n 's/^ZBROWSER STATS drawn .* svg\.raster\.pixels=\([0-9]*\) .*/\1/p' | tail -n 1)
	if [ "$drawn" != 4050 ]; then
		echo "$name: $page: ${drawn:-no} pixels filled, expected 4050"
		status=1
	fi
done

# The state a script reaches looks as the one a page starts in.
index=0
while [ -f "$work/state-$index-start.html" ]; do
	for page in start change; do
		timeout 60 "$browser" --render --threads --settle-ms=1000 --width=600 --height=700 --output="$work/$page.ppm" "$work/state-$index-$page.html" >/dev/null 2>&1 ||
			{ echo "$name: state $index: render failed"; status=1; }
	done
	if ! cmp -s "$work/start.ppm" "$work/change.ppm"; then
		echo "$name: state $index: the change is not drawn"
		status=1
	fi
	index=$((index + 1))
done
[ "$index" -eq 25 ] || { echo "$name: $index states, expected 25"; status=1; }

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
