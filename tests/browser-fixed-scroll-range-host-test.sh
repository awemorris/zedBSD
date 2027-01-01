#!/bin/sh
# Checks that the height a document scrolls over does not count what its scroll brings no more of into view: a box out of
# the flow inside one fixed to the viewport, which moves with the scroll and would make the document taller each time it
# is scrolled, and one cut by the box that holds it.  Nor does a box that scrolls with the page follow an anchor fixed to
# the viewport: one placed by the page's own containing block stays where the anchor was without the scroll, and one
# inside another containing block does not find it.  Each case is laid out in an iframe and as the page itself, scrolled
# far past its end four times.  The values expected are Chromium's.
# Last line: browser-fixed-scroll-range-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fixed-scroll-range-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fixed-scroll-range}
name=browser-fixed-scroll-range-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Prints the height before any scroll, then the place and the height after each of five scrolls, and the top of #q.
measure='function measure(name, view) {
	var page = view.document.scrollingElement, line = name + " " + page.scrollHeight;
	[50, 9999, 9999, 9999, 9999].forEach(function (y) {
		view.scrollTo(0, y);
		line += " " + Math.round(view.scrollY) + "/" + page.scrollHeight;
	});
	console.log(line + " q " + Math.round(view.document.getElementById("q").getBoundingClientRect().top));
}'

# One case: its name, its styles, its body, and what is expected (in a view 300px wide and 370px high).
failed=0
: > "$work/expected"
frames=
check() {
	printf '<!DOCTYPE html><meta charset="utf-8"><title>%s</title><style>body { margin: 0 } %s</style><body>%s<script>%s\nonload = function () { measure("%s", window); };</script>\n' \
	    "$1" "$2" "$3" "$measure" "$1" > "$work/$1.html"
	timeout 60 "$browser" --run --settle-ms=300 --width=300 --height=370 "$work/$1.html" > "$work/$1.out" 2>&1 || { echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$1 $4" > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
	frames="$frames$1 "
	cat "$work/$1.expected" >> "$work/expected"
}
tall='<div id="q" style="position: absolute; top: 0; width: 9px; height: 600px"></div>'
pin='position: fixed; top: 10px; width: 50px; height: 30px'
anchored='<div id="q" style="position: absolute; position-anchor: --a; top: anchor(bottom); left: 0; width: 9px; height: 455px"></div>'
none='370 0/370 0/370 0/370 0/370 0/370'

# In a box fixed to the viewport: an absolute box, one in another, one in a relative box, one in a popover.
check fixed '' "<div style='$pin'>$tall</div>" "$none q 10"
check fixed_deep '' "<div style='$pin'><div style='position: absolute; top: 5px'>$tall</div></div>" "$none q 15"
check fixed_relative '' "<div style='$pin'><div style='position: relative'>$tall</div></div>" "$none q 10"
check fixed_long '#g { height: 900px }' "<div style='$pin'>$tall</div><div id='g'></div>" '900 50/900 530/900 530/900 530/900 530/900 q 10'
# A fixed box a transform holds scrolls with the page, and so does what is in it.
check held '' "<div style='transform: translateY(0)'><div style='$pin'>$tall</div></div>" '610 50/610 240/610 240/610 240/610 240/610 q -230'

# Cut by the box that holds it, or by one further out; not by one its containing block is outside of, nor by the body
# whose overflow the viewport takes.
check cut '' "<div style='overflow: hidden; position: relative; height: 50px'>$tall</div>" "$none q 0"
check cut_outer '' "<div style='overflow: hidden; height: 50px'><div style='position: relative'>$tall</div></div>" "$none q 0"
check cut_long '' "<div style='overflow: hidden; position: relative; height: 450px'>$tall</div>" '450 50/450 80/450 80/450 80/450 80/450 q -80'
check cut_contain '' "<div style='contain: paint; position: relative; height: 50px'>$tall</div>" "$none q 0"
check scroller '' "<div style='overflow: auto; position: relative; height: 50px'>$tall</div>" "$none q 0"
whole='600 50/600 230/600 230/600 230/600 230/600 q -230'
check escapes '' "<div style='overflow: hidden; height: 50px'>$tall</div>" "$whole"
check clip_x '' "<div style='overflow-x: clip; position: relative; height: 50px'>$tall</div>" "$whole"
check viewport 'html, body { height: 100% } body { overflow: hidden }' "<div style='position: relative'>$tall</div>" "$whole"

# Placed by an anchor fixed to the viewport.
check anchor '' "<div style='$pin; anchor-name: --a'></div>$anchored" '495 50/495 125/495 125/495 125/495 125/495 q -85'
check anchor_relative '' "<div style='position: relative'><div style='$pin; anchor-name: --a'></div>$anchored</div>" '455 50/455 85/455 85/455 85/455 85/455 q -85'

# The same cases in iframes of one page.
{
	printf '<!DOCTYPE html><meta charset="utf-8"><title>frames</title><body><script>%s\nvar names = "%s".trim().split(" ");\n' "$measure" "$frames"
	cat <<'HTML'
(async function () {
	for (var name of names) {
		var frame = document.createElement('iframe');
		frame.style.cssText = 'width: 300px; height: 370px; border: 0; display: block';
		frame.src = name + '.html?framed';
		await new Promise(function (done) { frame.onload = done; document.body.appendChild(frame); });
		frame.contentWindow.scrollTo(0, 0);
		measure('frame ' + name, frame.contentWindow);
		frame.remove();
	}
})();
</script>
HTML
} > "$work/frames.html"
timeout 120 "$browser" --run --settle-ms=5000 --width=700 --height=700 "$work/frames.html" > "$work/frames.all" 2>&1 || { echo "FAIL frames (exit)"; failed=1; }
sed -n 's/^frame //p' "$work/frames.all" > "$work/frames.out"
if diff "$work/expected" "$work/frames.out"; then echo "PASS frames"; else echo "FAIL frames"; failed=1; fi

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
