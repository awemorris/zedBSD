#!/bin/sh
# Checks the min-content width that a form control with a percentage in its
# widths gives the box around it: a percentage width makes a text field, a list
# or a slider nothing, a percentage maximum does not, and neither does it to a
# check box; a picture is made nothing by both.
# Last line: browser-control-percent-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-percent-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-control-percent-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each control, in each kind of container, with each width: whether the container is nothing wide, as wide as the control goes without the percentage, or 60.
cat > "$work/control.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>control</title>
<style>body{margin:0;font:16px/20px monospace}input,textarea,select{font:inherit;border:0;padding:0;margin:0}.n{width:min-content}</style>
<body><script>
const kinds = { text: '<input size=10', area: '<textarea cols=5 rows=2', list: '<select', check: '<input type=checkbox', range: '<input type=range', picture: '<canvas width=40 height=30' };
const ends = { area: '</textarea>', list: '<option>abc</option></select>', picture: '</canvas>' };
const boxes = ['block', 'flex', 'flex;flex-direction:column', 'grid', 'inline-block'];
const widths = ['width:50%', 'width:100%', 'max-width:50%', 'max-width:100%', 'width:60px;max-width:100%'];
function wide(kind, box, style) {
	const e = document.createElement('div');
	e.className = 'n';
	e.innerHTML = '<div style="display:' + box + '">' + kinds[kind] + ' style="' + style + '">' + (ends[kind] || '') + '</div>';
	document.body.appendChild(e);
	const w = e.getBoundingClientRect().width;
	e.remove();
	return w;
}
for (const kind in kinds) for (const box of boxes) {
	const own = wide(kind, box, '');
	console.log('CONTROL ' + kind + ' ' + box + ' ' + widths.map(style => { const w = wide(kind, box, style); return w === 0 ? 'none' : w === 60 ? '60' : Math.abs(w - own) < 1 ? 'own' : w; }).join(' '));
}
</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/control.html" 2>&1 |
	    grep -o 'CONTROL .*' | sed "s/^/$verify /" >> "$work/actual"
done

# What each gives, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
CONTROL text block none none own own 60
CONTROL text flex none none own own 60
CONTROL text flex;flex-direction:column none none own own 60
CONTROL text grid none none own own 60
CONTROL text inline-block none none own own 60
CONTROL area block none none own own 60
CONTROL area flex none none own own 60
CONTROL area flex;flex-direction:column none none own own 60
CONTROL area grid none none none none 60
CONTROL area inline-block none none own own 60
CONTROL list block none none own own 60
CONTROL list flex none none own own 60
CONTROL list flex;flex-direction:column none none own own 60
CONTROL list grid none none own own 60
CONTROL list inline-block none none own own 60
CONTROL check block own own own own 60
CONTROL check flex own own own own 60
CONTROL check flex;flex-direction:column own own own own 60
CONTROL check grid own own own own 60
CONTROL check inline-block own own own own 60
CONTROL range block none none own own 60
CONTROL range flex none none own own 60
CONTROL range flex;flex-direction:column none none own own 60
CONTROL range grid none none own own 60
CONTROL range inline-block none none own own 60
CONTROL picture block none none none none none
CONTROL picture flex none none none none none
CONTROL picture flex;flex-direction:column none none none none none
CONTROL picture grid none none none none none
CONTROL picture inline-block none none none none none
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
