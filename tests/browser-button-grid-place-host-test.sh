#!/bin/sh
# Checks where the content of a <button> that is a grid or a flex container stands:
# where the container's alignment puts it, not centered once more.
# Last line: browser-button-grid-place-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-button-grid-place-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-button-grid-place.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-button-grid-place-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>button place</title>
<style>body{margin:0;font:14px/21px sans-serif}button{appearance:none;box-sizing:border-box;border:1px solid;height:28px;padding:0;margin:0}i{display:block;width:16px;height:16px}</style>
<body><script>
function place(label, style, want) {
	var button = document.createElement('button');
	button.style.cssText = style;
	button.appendChild(document.createElement('i'));
	document.body.appendChild(button);
	var got = button.firstChild.getBoundingClientRect().top - button.getBoundingClientRect().top;
	console.log((Math.abs(got - want) < 0.6 ? 'PASS ' : 'FAIL ') + label + ': ' + got + ', want ' + want);
}
place('grid centered', 'display:inline-grid;place-content:center', 6);
place('grid at the start', 'display:grid', 1);
place('grid centered in a min-height', 'display:grid;place-content:center;height:auto;min-height:40px', 12);
place('grid at the start of a min-height', 'display:grid;height:auto;min-height:40px', 1);
place('flex centered', 'display:inline-flex;align-items:center', 6);
place('flex at the start', 'display:flex;align-items:start', 1);
place('flex at the start of a min-height', 'display:flex;align-items:start;height:auto;min-height:40px', 1);
place('column at the start of a min-height', 'display:flex;flex-direction:column;height:auto;min-height:40px', 1);
place('block', 'display:block;height:40px', 12);
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
