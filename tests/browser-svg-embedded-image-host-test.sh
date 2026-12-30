#!/bin/sh
# Checks that an SVG drawn as an image draws the raster pictures it holds in data: URLs.
# Last line: browser-svg-embedded-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-embedded-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-svg-embedded-image.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-svg-embedded-image-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<div id="css" style="width: 40px; height: 40px"></div>
<script>
var png = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAgAAAAICAIAAABLbSncAAAAE0lEQVR4nGNkaGDACpiwCw9WCQBqCACQJ5at+QAAAABJRU5ErkJggg==";
function svg(body) { return "data:image/svg+xml," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="40" height="40"><defs><clipPath id="c"><rect width="20" height="40"/></clipPath></defs>' + body + '</svg>'); }
function draw(name, body, checks) {
	return new Promise(function (done) {
		var image = new Image();
		image.onerror = function () { console.log("FAIL " + name + ": error"); done(); };
		image.onload = function () {
			var canvas = document.createElement("canvas"), context, index, pixel, got;
			canvas.width = canvas.height = 40;
			context = canvas.getContext("2d");
			context.drawImage(image, 0, 0);
			for (index = 0; index < checks.length; index++) {
				pixel = context.getImageData(checks[index][0], checks[index][1], 1, 1).data;
				got = [pixel[0], pixel[1], pixel[2], pixel[3]].join();
				console.log((got === checks[index][2] ? "PASS " : "FAIL ") + name + " " + checks[index][0] + "," + checks[index][1] + ": " + got);
			}
			done();
		};
		image.src = svg(body);
	});
}
var green = "0,128,0,255", none = "0,0,0,0";
draw("href", '<image width="30" height="30" href="' + png + '"/>', [[5, 5, green], [35, 35, none]]).then(function () {
	return draw("xlink:href with a clip", '<g clip-path="url(#c)"><image width="40" height="40" xlink:href="' + png + '"/></g>', [[5, 20, green], [30, 20, none]]);
}).then(function () {
	return draw("its own size", '<image x="4" y="4" href="' + png + '"/>', [[8, 8, green], [16, 16, none]]);
}).then(function () {
	return draw("two uses of one", '<image id="i" width="10" height="10" href="' + png + '"/><use href="#i" x="20"/>', [[5, 5, green], [25, 5, green], [15, 5, none]]);
}).then(function () {
	return draw("one that is no picture", '<image width="40" height="40" href="data:image/png;base64,AAAA"/><rect width="10" height="10" fill="#008000"/>', [[5, 5, green], [20, 20, none]]);
}).then(function () { console.log("done"); });
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --settle-ms=2000 --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
