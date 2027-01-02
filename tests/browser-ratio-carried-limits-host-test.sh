#!/bin/sh
# Checks that the limits of a box's automatic height limit its automatic width
# through its aspect-ratio: a block that fills its room (one in
# percentages too), and an item in the
# width of a grid's columns, which a maximum does not make narrower than its
# content can be.
# Last line: browser-ratio-carried-limits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ratio-carried-limits-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-ratio-carried-limits-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each box: a block in a block, an item with the column of its grid, and one with the float around its grid.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>carried</title>
<style>body{margin:0;font:20px/20px monospace}.t{width:300px;height:200px}</style>
<body><script>
const styles = ['max-height:60px', 'min-height:200px', 'max-height:40px;padding:10px', 'max-height:40px;padding:10px;box-sizing:border-box', 'max-height:30%', 'max-height:60px;min-width:150px', 'max-height:60px;max-width:80px', 'min-height:60px;max-height:20px', 'max-height:10px', 'max-height:10px;overflow:hidden', 'max-height:10px;min-width:0', 'max-height:60px;width:100px', 'max-height:60px;height:50px', 'max-height:60px;writing-mode:vertical-rl'];
const column = '<div style="display:grid;grid-template-columns:COLUMN;justify-content:start"><div style="STYLE;aspect-ratio:2"><i style="display:inline-block;width:45px;height:5px"></i> <i style="display:inline-block;width:45px;height:5px"></i></div><div></div></div>';
const kinds = { block: '<div style="STYLE;aspect-ratio:2"></div>', words: '<div style="STYLE;aspect-ratio:2"><i style="display:inline-block;width:45px;height:5px"></i></div>', least: column.replace('COLUMN', 'min-content auto'), most: column.replace('COLUMN', 'max-content auto'), auto: column.replace('COLUMN', 'auto auto'), shrunk: '<div style="float:left;height:120px">' + column.replace('COLUMN', 'auto') + '</div>' };
for (const kind in kinds) {
	const t = document.createElement('div');
	t.className = 't';
	document.body.appendChild(t);
	console.log('CARRIED ' + kind + ' ' + styles.filter(style => kind === 'block' || !style.includes('%')).map(style => {
		t.innerHTML = kinds[kind].replace('STYLE', style);
		const e = t.querySelector('[style*=aspect]'), r = e.getBoundingClientRect();
		return (e.parentNode === t ? '' : Math.round(t.firstChild.firstElementChild === e ? parseFloat(getComputedStyle(t.firstChild).gridTemplateColumns) : t.firstChild.getBoundingClientRect().width) + ':') + +r.width.toFixed(1) + 'x' + +r.height.toFixed(1);
	}).join(' '));
	t.remove();
}
</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/page.html" 2>&1 |
	    grep -o 'CARRIED .*' | sed "s/^/$verify /" >> "$work/actual"
done

# What each gives, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
CARRIED block 120x60 400x200 100x60 80x40 120x60 150x60 80x40 120x60 20x10 20x10 20x10 100x50 100x50 0x0
CARRIED words 120x60 400x200 100x60 80x40 150x60 80x40 120x60 20x10 20x10 20x10 100x50 100x50 45x5
CARRIED least 80:80x40 400:400x200 100:100x60 80:80x40 150:150x60 80:80x40 120:120x60 45:20x10 20:20x10 20:20x10 100:100x50 100:100x50 45:45x22.5
CARRIED most 102:102x51 400:400x200 100:100x60 80:80x40 150:150x60 80:80x40 120:120x60 45:20x10 20:20x10 20:20x10 100:100x50 100:100x50 45:45x22.5
CARRIED auto 102:102x51 400:400x200 100:100x60 80:80x40 150:150x60 80:80x40 120:120x60 45:20x10 20:20x10 20:20x10 100:100x50 100:100x50 45:45x22.5
CARRIED shrunk 102:102x51 400:400x200 100:100x60 80:80x40 150:150x60 80:80x40 120:120x60 45:20x10 20:20x10 20:20x10 100:100x50 100:100x50 45:45x22.5
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
