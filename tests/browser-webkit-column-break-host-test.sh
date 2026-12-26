#!/bin/sh
# Checks legacy -webkit-column-break-before, -after, and -inside shorthands:
# parsing and CSS.supports(), getComputedStyle() reverse mapping, el.style
# getter/setter/cssText/removeProperty/priority, and multi-column layout
# (CSS Fragmentation Module Level 3 sections 3.1-3.2).
# Last line: browser-webkit-column-break-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webkit-column-break-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-webkit-column-break-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-webkit-column-break.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>webkit-column-break</title>
<style>
body { margin: 0; }
#a { -webkit-column-break-before: always; -webkit-column-break-after: avoid; -webkit-column-break-inside: avoid; }
#b { -webkit-column-break-before: column; -webkit-column-break-after: page; -webkit-column-break-inside: auto; }
#c { break-before: column; break-after: avoid; break-inside: avoid; }
#d { break-before: avoid-column; break-after: always; break-inside: avoid-column; }
#e { break-before: page; break-after: left; break-inside: avoid-page; }
.mc { columns: 2; column-gap: 0; column-fill: auto; width: 200px; height: 100px; }
.item { height: 20px; }
#mc2 { -webkit-column-break-before: always; }
</style>
<div id="a"></div>
<div id="b"></div>
<div id="c"></div>
<div id="d"></div>
<div id="e"></div>
<div class="mc"><div class="item" id="mc1"></div><div class="item" id="mc2"></div></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function csRow(id) {
	var cs = getComputedStyle(document.getElementById(id));
	return [
		cs.getPropertyValue('break-before'),
		cs.getPropertyValue('-webkit-column-break-before'),
		cs.getPropertyValue('break-after'),
		cs.getPropertyValue('-webkit-column-break-after'),
		cs.getPropertyValue('break-inside'),
		cs.getPropertyValue('-webkit-column-break-inside')
	].join(',');
}

check('cs #a', csRow('a'), 'column,always,avoid,avoid,avoid,avoid');
check('cs #b', csRow('b'), 'auto,auto,auto,auto,auto,auto');
check('cs #c', csRow('c'), 'column,always,avoid,avoid,avoid,avoid');
check('cs #d', csRow('d'), 'avoid-column,avoid,always,auto,avoid-column,avoid');
check('cs #e', csRow('e'), 'page,,left,,avoid-page,');

var csa = getComputedStyle(document.getElementById('a'));
check('cs camel', [csa.webkitColumnBreakBefore, csa.webkitColumnBreakAfter, csa.webkitColumnBreakInside].join(','), 'always,avoid,avoid');

check('supports always', CSS.supports('-webkit-column-break-before', 'always'), true);
check('supports column', CSS.supports('-webkit-column-break-before', 'column'), false);
check('supports avoid', CSS.supports('-webkit-column-break-inside', 'avoid'), true);
check('supports avoid-column', CSS.supports('-webkit-column-break-inside', 'avoid-column'), false);

/* el.style write, read, cssText, removeProperty, priority */
var el = document.createElement('div');
el.style.webkitColumnBreakBefore = 'always';
check('style set before', [
	el.style.webkitColumnBreakBefore,
	el.style.getPropertyValue('-webkit-column-break-before'),
	el.style.breakBefore,
	el.style.cssText
].join('|'), '||column|break-before: column;');

var remBefore = el.style.removeProperty('-webkit-column-break-before');
check('style remove before', [remBefore, el.style.breakBefore, el.style.cssText].join('|'), '||');

el.style.setProperty('-webkit-column-break-after', 'always', 'important');
check('style after important', [
	el.style.webkitColumnBreakAfter,
	el.style.breakAfter,
	el.style.getPropertyPriority('-webkit-column-break-after'),
	el.style.getPropertyPriority('break-after'),
	el.style.cssText
].join('|'), '|column|important|important|break-after: column !important;');
check('style remove after', el.style.removeProperty('-webkit-column-break-after') + '|' + el.style.breakAfter, '|');

el.style.webkitColumnBreakInside = 'avoid';
check('style inside avoid', [el.style.webkitColumnBreakInside, el.style.breakInside, el.style.cssText].join('|'), '|avoid|break-inside: avoid;');
check('style remove inside', el.style.removeProperty('-webkit-column-break-inside') + '|' + el.style.breakInside, '|');

/* Invalid values ignored on el.style */
el.style.webkitColumnBreakBefore = 'column';
el.style.webkitColumnBreakInside = 'avoid-column';
check('style invalid ignored', el.style.cssText, '');

/* Multi-column layout actually breaks to column 2 */
var r1 = document.getElementById('mc1').getBoundingClientRect();
var r2 = document.getElementById('mc2').getBoundingClientRect();
check('multicol break', Math.round(r1.left) + ',' + Math.round(r2.left) + ',' + Math.round(r2.top), '0,100,0');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
