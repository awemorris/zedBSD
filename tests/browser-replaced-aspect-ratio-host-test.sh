#!/bin/sh
# Checks the size of a replaced box whose style gives it an aspect-ratio: the
# natural width stays and the height follows it, and a frame or a video without
# a picture, which has only a default size, is as wide as its room.  And that a
# limit a calculation makes negative is a limit of nothing.
# Last line: browser-replaced-aspect-ratio-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-replaced-aspect-ratio-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-replaced-aspect-ratio-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each kind of box, with each style, in a block, an inline-block, a flex row and a grid.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>ratio</title>
<style>body{margin:0;font:16px/20px monospace}.t{width:300px}iframe{border:0}canvas,iframe,video{vertical-align:top}</style>
<body><script>
const kinds = { canvas: '<canvas width=40 height=30', iframe: '<iframe', video: '<video' };
const ends = { canvas: '</canvas>', iframe: '</iframe>', video: '</video>' };
const boxes = ['block', 'inline-block', 'flex;align-items:start', 'grid;place-items:start'];
const styles = ['', 'aspect-ratio:2', 'aspect-ratio:auto 2', 'aspect-ratio:2;padding:5px;box-sizing:border-box', 'aspect-ratio:2;max-height:20px', 'aspect-ratio:2;min-height:60px', 'aspect-ratio:2;height:20px', 'aspect-ratio:2;contain:size', 'max-width:calc(50% - 400px)', 'max-height:calc(10px - 20px)'];
for (const kind in kinds) for (const box of boxes) {
	const t = document.createElement('div');
	t.className = 't';
	document.body.appendChild(t);
	console.log('RATIO ' + kind + ' ' + box + ' ' + styles.map(style => {
		t.innerHTML = '<div style="display:' + box + '">' + kinds[kind] + ' style="' + style + '">' + ends[kind] + '</div>';
		const r = t.firstChild.firstChild.getBoundingClientRect();
		return +r.width.toFixed(1) + 'x' + +r.height.toFixed(1);
	}).join(' '));
	t.remove();
}
</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/page.html" 2>&1 |
	    grep -o 'RATIO .*' | sed "s/^/$verify /" >> "$work/actual"
done

# What each gives, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
RATIO canvas block 40x30 40x20 40x30 50x25 40x20 120x60 40x20 0x0 0x0 0x0
RATIO canvas inline-block 40x30 40x20 40x30 50x25 40x20 120x60 40x20 0x0 0x0 0x0
RATIO canvas flex;align-items:start 40x30 40x20 40x30 50x25 40x20 120x60 40x20 0x0 0x0 0x0
RATIO canvas grid;place-items:start 40x30 40x20 40x30 50x25 40x20 120x60 40x20 0x0 0x0 0x0
RATIO iframe block 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
RATIO iframe inline-block 300x150 0x0 0x0 20x10 0x0 120x60 40x20 0x0 0x150 300x0
RATIO iframe flex;align-items:start 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
RATIO iframe grid;place-items:start 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
RATIO video block 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
RATIO video inline-block 300x150 0x0 0x0 20x10 0x0 120x60 40x20 0x0 0x150 300x0
RATIO video flex;align-items:start 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
RATIO video grid;place-items:start 300x150 300x150 300x150 300x150 40x20 300x150 40x20 0x0 0x150 300x0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
