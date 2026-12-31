#!/bin/sh
# Checks that ::marker's content gives a list item's marker (CSS Lists 3
# section 3): none and the empty string show no marker, normal keeps the list
# style's, strings, attr(), counter(), counters() and the quotes are written
# with no space added, a url() with nothing but spaces shows the picture, an
# item of list-style none shows it too, the spaces that end a right-to-left
# item's marker stand by the content, and the marker follows a script's change
# of the rules, the class, the attribute and the count.
# Last line: browser-marker-content-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-marker-content-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-marker-content}
name=browser-marker-content-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/still.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; width: 400px; font: 20px/24px monospace; }
ul, ol { margin: 0; }
.n li::marker { content: none; }
.e li::marker { content: ""; }
.no li::marker { content: normal; }
.k li::marker { content: counter(list-item) ") "; }
.m li::marker { content: counters(list-item, ".") " "; }
.q li::marker { content: "\2192"; }
.o summary::marker { content: ""; }
.p summary::marker { content: "+ "; }
.ls { list-style: none; }
.ls li::marker { content: "* "; }
.a li::marker { content: attr(title) " "; }
.r li::marker { content: "12- "; }
.u li::marker { content: url("data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'><rect width='10' height='10' fill='red'/></svg>") " "; }
.i { display: inline list-item; }
.i::marker { content: "! "; }
</style>
<ul class="n"><li>none</ul>
<ul class="e"><li>empty</ul>
<ul class="no"><li>normal</ul>
<ol class="k"><li>first<li>second</ol>
<ol class="m"><li>outer<ol><li>inner</ol></ol>
<ul class="q"><li>arrow</ul>
<details class="o"><summary>sum</summary></details>
<details class="p"><summary>plus</summary></details>
<ul class="ls"><li>star</ul>
<ul class="a"><li title="T">attr</ul>
<ul class="u"><li>picture</ul>
<ol class="k" style="list-style-position: inside"><li>inside</ol>
<ul class="r" dir="rtl"><li>rtl</ul>
<p style="margin: 0"><span class="i">inline</span></p>
HTML

cat > "$work/changed.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; width: 400px; font: 20px/24px monospace; }
ul, ol { margin: 0; }
.c li::marker { content: counter(list-item) ") "; }
.a li::marker { content: attr(title) " "; }
.e li::marker { content: ""; }
</style>
<ol class="c" id="count"><li>first<li>second</ol>
<ul class="a"><li id="titled" title="T">attr</ul>
<ul id="ruled"><li>ruled</ul>
<ul id="emptied"><li>emptied</ul>
<ul id="back" class="e"><li>back</ul>
<script>
document.body.offsetHeight;
document.getElementById('titled').title = 'U';
var item = document.createElement('li');
item.textContent = 'zero';
var list = document.getElementById('count');
list.insertBefore(item, list.firstChild);
var rule = document.createElement('style');
rule.textContent = '#ruled li::marker { content: "z "; }';
document.head.appendChild(rule);
document.getElementById('emptied').className = 'e';
document.getElementById('back').className = '';
</script>
HTML

for page in still changed; do
	timeout 60 "$browser" --dump=paint --width=400 --height=700 "$work/$page.html" > "$work/$page.txt" 2>&1 || {
		echo "$name: FAIL (dump $page)"
		exit 1
	}
done

# Each row is 24 pixels; the character width comes from the inside marker "1) " before its content.
if /usr/bin/python3 -I - "$work/still.txt" "$work/changed.txt" <<'PY'
import re
import sys

failed = 0


def check(label, got, want):
	global failed
	if got != want:
		print('FAIL', label, got, want)
		failed = 1


def rows(path):
	found = {}
	shapes = {}
	for line in open(path):
		text = re.match(r'text (-?[\d.]+) ([\d.]+) .*? #[0-9a-f]{8} "(.*)"$', line)
		if text:
			found.setdefault(int(float(text.group(2)) // 24), []).append((float(text.group(1)), text.group(3)))
			continue
		shape = re.match(r'(rect|image) (-?[\d.]+) ([\d.]+) ([\d.]+) ([\d.]+)', line)
		if shape:
			shapes.setdefault(int(float(shape.group(3)) // 24), []).append((shape.group(1), float(shape.group(2)), float(shape.group(4))))
	return found, shapes


still, shapes = rows(sys.argv[1])
inside = still.get(13, [])
try:
	cw = (dict((t, x) for x, t in inside)['inside'] - dict((t, x) for x, t in inside)['1) ']) / 3
except KeyError:
	print('FAIL inside', inside)
	sys.exit(1)


def row(number, *want):
	check('row %d' % number, sorted(still.get(number, [])), sorted(want))


row(0, (40, 'none'))
row(1, (40, 'empty'))
row(2, (40, 'normal'))
check('normal bullet', [s[0] for s in shapes.get(2, [])], ['rect'])
check('no bullet', shapes.get(0, []) + shapes.get(1, []), [])
row(3, (40, 'first'), (40 - 3 * cw, '1) '))
row(4, (40, 'second'), (40 - 3 * cw, '2) '))
row(5, (40, 'outer'), (40 - 2 * cw, '1 '))
row(6, (80, 'inner'), (80 - 4 * cw, '1.1 '))
row(7, (40, 'arrow'), (40 - cw, '\u2192'))
row(8, (0, 'sum'))
row(9, (0, '+ '), (2 * cw, 'plus'))
row(10, (40, 'star'), (40 - 2 * cw, '* '))
row(11, (40, 'attr'), (40 - 2 * cw, 'T '))
check('picture', [(s[0], s[1], s[2]) for s in shapes.get(12, [])], [('image', 40 - cw - 10, 10)])
row(12, (40, 'picture'))
row(13, (40, '1) '), (40 + 3 * cw, 'inside'))
# The marker of the right-to-left item is past its end edge (the padding's 40), its last space by the content.
row(14, (360 - 3 * cw, 'rtl'), (360, ' 12-'))
row(15, (0, '!'), (cw, ' '), (2 * cw, 'inline'))

changed, shapes = rows(sys.argv[2])


def after(number, *want):
	check('changed row %d' % number, sorted(changed.get(number, [])), sorted(want))


after(0, (40, 'zero'), (40 - 3 * cw, '1) '))
after(1, (40, 'first'), (40 - 3 * cw, '2) '))
after(2, (40, 'second'), (40 - 3 * cw, '3) '))
after(3, (40, 'attr'), (40 - 2 * cw, 'U '))
after(4, (40, 'ruled'), (40 - 2 * cw, 'z '))
after(5, (40, 'emptied'))
check('emptied bullet', shapes.get(5, []), [])
after(6, (40, 'back'))
check('back bullet', [s[0] for s in shapes.get(6, [])], ['rect'])
sys.exit(failed)
PY
then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
