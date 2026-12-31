#!/bin/sh
# Checks that the text of an element without a box (display: contents, or a
# slot) takes a new color when it follows a block inside an inline element: that
# text is in the part of the inline box past the block.  The browser compares
# what it paints with a layout made whole (BROWSER_LAYOUT_CACHE=verify).
# Last line: browser-contents-color-after-block-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-contents-color-after-block-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-contents-color-after-block-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
failures=0

# check NAME HTML: the element x of the page takes a color after the page was laid out.
check() {
	printf '%s\n' "<!DOCTYPE html><body>$2<p>tail<script>
document.body.offsetHeight;
document.getElementById('x').style.color = 'red';
document.body.offsetHeight;
console.log('done');
</script>" > "$work/$1.html"
	BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --settle-ms=50 "$work/$1.html" > "$work/$1.log" 2>&1
	if grep -q '^done' "$work/$1.log" && grep -q '^layout-cache: mode=verify.* mismatches=0 restyles' "$work/$1.log"; then
		echo "ok: $1"
	else
		echo "FAIL: $1"
		failures=$((failures + 1))
	fi
}
check contents '<div><span>b <div>c</div><span id=x style=display:contents>text</span></span></div>'
check slot '<div><span>b <div>c</div><slot id=x>text</slot> after</span></div>'
check nested '<div><i>a <b>b <div>c</div><slot><slot id=x>text</slot></slot></b></i></div>'
check before '<div><span><slot id=x>text</slot><div>c</div>after</span></div>'
check inline '<div><span>b <div>c</div><b id=x>text</b></span></div>'
if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
