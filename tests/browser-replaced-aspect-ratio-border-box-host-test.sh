#!/bin/sh
# Checks replaced element aspect-ratio with box-sizing: border-box under
# min-width, max-width, min-height, and max-height constraints across
# img, canvas, video, and svg elements, plus aspect-ratio: auto R.
# Last line: browser-replaced-aspect-ratio-border-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-replaced-aspect-ratio-border-box-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-replaced-aspect-ratio-border-box-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-replaced-aspect-ratio-border-box.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Replaced aspect-ratio border-box limits</title>
<style>
body { margin: 0; }
.r {
	display: block;
	box-sizing: border-box;
	padding: 10px 20px;
	border: 5px solid #333;
	aspect-ratio: 2 / 1;
}
.ra {
	display: block;
	box-sizing: border-box;
	padding: 10px 20px;
	border: 5px solid #333;
	aspect-ratio: auto 2 / 1;
}
.maxw { width: auto; height: auto; max-width: 150px; }
.w-maxw { width: 200px; height: auto; max-width: 150px; }
.h-maxh { width: auto; height: 200px; max-height: 100px; }
.w-minw { width: 100px; height: auto; min-width: 150px; }
.h-minh { width: auto; height: 60px; min-height: 100px; }
.auto-minh { width: auto; height: auto; min-height: 100px; }
.conflict { width: auto; height: auto; min-width: 160px; max-height: 70px; }
</style>
<body>
<div id="root"></div>
<script>
var imgSrc = "data:image/svg+xml;utf8," + encodeURIComponent(
	'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><rect width="200" height="100" fill="#080"/></svg>'
);
var smallImgSrc = "data:image/svg+xml;utf8," + encodeURIComponent(
	'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><rect width="40" height="20" fill="#080"/></svg>'
);
var root = document.getElementById("root");
var checks = [];
function add(label, el, wantW, wantH) {
	root.appendChild(el);
	checks.push({ label: label, el: el, wantW: wantW, wantH: wantH });
}
function make(kind, cls, small) {
	var el;
	if (kind === "img") {
		el = document.createElement("img");
		el.src = small ? smallImgSrc : imgSrc;
		el.className = cls;
		return el;
	}
	if (kind === "canvas") {
		el = document.createElement("canvas");
		el.width = small ? 40 : 200;
		el.height = small ? 20 : 100;
		el.className = cls;
		return el;
	}
	if (kind === "video") {
		el = document.createElement("video");
		el.width = small ? 40 : 200;
		el.height = small ? 20 : 100;
		el.className = cls;
		return el;
	}
	el = document.createElementNS("http://www.w3.org/2000/svg", "svg");
	el.setAttribute("viewBox", small ? "0 0 40 20" : "0 0 200 100");
	el.setAttribute("class", cls);
	return el;
}

var kinds = ["img", "canvas", "video", "svg-vb"];
for (var i = 0; i < kinds.length; i++) {
	var k = kinds[i];
	add(k + "-maxw", make(k, "r maxw", false), 150, 75);
	add(k + "-w-maxw", make(k, "r w-maxw", false), 150, 75);
	add(k + "-h-maxh", make(k, "r h-maxh", false), 200, 100);
	add(k + "-w-minw", make(k, "r w-minw", false), 150, 75);
	add(k + "-h-minh", make(k, "r h-minh", false), 200, 100);
	add(k + "-conflict", make(k, "r conflict", false), 160, 70);
}
add("img-auto-minh", make("img", "r auto-minh", true), 200, 100);
add("canvas-auto-minh", make("canvas", "r auto-minh", true), 200, 100);
/* aspect-ratio: auto 2/1 on img with intrinsic 2:1 uses content-box ratio: max-w 150 -> content 100x50 -> border-box 150x80. */
add("img-auto-ar-maxw", make("img", "ra maxw", false), 150, 80);

window.addEventListener("load", function() {
	setTimeout(function() {
		var failed = 0;
		for (var i = 0; i < checks.length; i++) {
			var c = checks[i];
			var r = c.el.getBoundingClientRect();
			var ok = Math.abs(r.width - c.wantW) <= 0.5 && Math.abs(r.height - c.wantH) <= 0.5;
			if (ok) {
				console.log("PASS " + c.label + " " + r.width.toFixed(1) + "x" + r.height.toFixed(1));
			} else {
				console.log("FAIL " + c.label + " got=" + r.width.toFixed(1) + "x" + r.height.toFixed(1) + " want=" + c.wantW + "x" + c.wantH);
				failed = 1;
			}
		}
		console.log(failed ? "ALL_FAIL" : "ALL_PASS");
	}, 100);
});
</script>
</body>
HTML

"$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2>&1
rc=$?
cat "$work/out.txt"
if [ "$rc" -eq 0 ] && grep -qx 'ALL_PASS' "$work/out.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
