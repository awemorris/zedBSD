#!/bin/sh
# Verifies that an HTML <iframe> loading an SVG document is not painted twice
# when the same SVG URL is also in the page image cache (via <img> or CSS
# background), while CSS content: url() on an <iframe> is preserved
# (HTML Standard section 4.8.5).
# Last line: browser-iframe-svg-single-draw-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-svg-single-draw-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-svg-single-draw-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-iframe-svg-single-draw.XXXXXX") || exit 1
fi

cat > "$work/pic.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="40" viewBox="0 0 60 40">
  <rect width="60" height="40" fill="#0000ff"/>
  <circle cx="25" cy="20" r="10" fill="#ffa500"/>
</svg>
SVG

cat > "$work/with_img.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
iframe { display: block; width: 120px; height: 120px; border: 0; }
img { display: block; width: 60px; height: 40px; }
</style>
<body>
<img src="pic.svg">
<iframe src="pic.svg"></iframe>
</body>
HTML

cat > "$work/with_bg.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
.bg { width: 60px; height: 40px; background: url("pic.svg") no-repeat; }
iframe { display: block; width: 120px; height: 120px; border: 0; }
</style>
<body>
<div class="bg"></div>
<iframe src="pic.svg"></iframe>
</body>
HTML

cat > "$work/alone.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
iframe { display: block; width: 120px; height: 120px; border: 0; }
</style>
<body>
<iframe src="pic.svg"></iframe>
</body>
HTML

cat > "$work/content_url.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
iframe { display: block; width: 120px; height: 120px; border: 0; content: url("pic.svg"); }
div { width: 60px; height: 40px; content: url("pic.svg"); }
</style>
<body>
<iframe src="about:blank"></iframe>
<div></div>
</body>
HTML

failed=0
check_mode() {
	mode_label=$1
	shift
	for tc in with_img with_bg alone content_url; do
		timeout 60 "$browser" "$@" --dump=paint --settle-ms=500 --width=200 --height=220 "$work/$tc.html" > "$work/${tc}_${mode_label}.paint" 2>&1
	done

	# with_img: img draws 60x40 at y=0, iframe draws only 60x40 inside clip at y=40 (no 120x120 stretched draw).
	if grep -q 'image 0\.00 40\.00 120\.00 120\.00' "$work/with_img_${mode_label}.paint"; then
		echo "FAIL ${mode_label}/with_img: iframe drew stretched 120x120 image before clip"
		failed=1
	elif grep -q 'image 0\.00 40\.00 60\.00 40\.00' "$work/with_img_${mode_label}.paint"; then
		echo "PASS ${mode_label}/with_img"
	else
		echo "FAIL ${mode_label}/with_img: expected single 60x40 image inside iframe"
		failed=1
	fi

	# with_bg: background draws at y=0, iframe draws only 60x40 inside clip at y=40 (no 120x120 stretched draw).
	if grep -q 'image 0\.00 40\.00 120\.00 120\.00' "$work/with_bg_${mode_label}.paint"; then
		echo "FAIL ${mode_label}/with_bg: iframe drew stretched 120x120 image before clip"
		failed=1
	elif grep -q 'image 0\.00 40\.00 60\.00 40\.00' "$work/with_bg_${mode_label}.paint"; then
		echo "PASS ${mode_label}/with_bg"
	else
		echo "FAIL ${mode_label}/with_bg: expected single 60x40 image inside iframe"
		failed=1
	fi

	# alone: iframe draws only 60x40 inside clip at y=0.
	if grep -q 'image 0\.00 0\.00 120\.00 120\.00' "$work/alone_${mode_label}.paint"; then
		echo "FAIL ${mode_label}/alone: iframe drew stretched 120x120 image"
		failed=1
	elif grep -q 'image 0\.00 0\.00 60\.00 40\.00' "$work/alone_${mode_label}.paint"; then
		echo "PASS ${mode_label}/alone"
	else
		echo "FAIL ${mode_label}/alone: expected single 60x40 image inside iframe"
		failed=1
	fi

	# content_url: iframe with content: url() behaves identically to pre-fix (only clip/unclip, no image at y=0),
	# and a regular element with content: url() still paints its image at y=120.
	if grep -q 'image 0\.00 0\.00 ' "$work/content_url_${mode_label}.paint"; then
		echo "FAIL ${mode_label}/content_url: unexpected image drawn on iframe"
		failed=1
	elif grep -q 'clip 0\.00 0\.00 120\.00 120\.00' "$work/content_url_${mode_label}.paint" &&
	     grep -q 'image 0\.00 120\.00 60\.00 40\.00' "$work/content_url_${mode_label}.paint"; then
		echo "PASS ${mode_label}/content_url"
	else
		echo "FAIL ${mode_label}/content_url: unexpected paint output"
		failed=1
	fi
}

check_mode single
check_mode threads --threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
