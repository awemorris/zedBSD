#!/bin/sh
# A :has() that asks a :dir() of what is below follows the text, the dir and the
# values that decide it, and a change of a text it does not look at leaves the
# styles of the other elements as they are.
# Last line: browser-css-has-dir-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-has-dir-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-has-dir.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-has-dir-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>
div { color: rgb(1, 1, 1) }
.a:has(.t:dir(rtl)) { color: rgb(2, 2, 2) }
.b:has(> .t:dir(rtl)) { color: rgb(2, 2, 2) }
.c:has(+ .t:dir(rtl)) { color: rgb(2, 2, 2) }
.d:has(.t:not(:dir(ltr))) { color: rgb(2, 2, 2) }
.e:has(:dir(rtl)) { color: rgb(2, 2, 2) }
.hidden { display: none }
</style>
<div id="top"><div id="in"></div></div>
<div id="many"></div>
<p id="far">Text</p>
<script>
const id = name => document.getElementById(name), rules = {
	a: '.a:has(.t:dir(rtl))', b: '.b:has(> .t:dir(rtl))', c: '.c:has(+ .t:dir(rtl))', d: '.d:has(.t:not(:dir(ltr)))', e: '.e:has(:dir(rtl))'
};
const inner = '<div class="t"><p><b id="x">abc</b></p></div>', hebrew = '\u05d0\u05d1';

/* The styles that stand after a change, against what the selectors match when asked now. */
function check(name, attributes, change) {
	for (const key in rules) {
		id('in').innerHTML = '<div class="' + key + '" id="anchor">' + (key === 'c' ? '' : inner.replace('"t"', '"t" ' + attributes)) + '</div>' +
		    (key === 'c' ? inner.replace('"t"', '"t" ' + attributes) : '');
		const anchor = id('anchor'), target = id('in').querySelector('.t');
		const now = () => getComputedStyle(anchor).color === 'rgb(2, 2, 2)', before = now(), wanted = anchor.matches(rules[key]);
		change(target);
		const after = now(), then = anchor.matches(rules[key]);
		console.log((before === wanted && after === then && after !== before ? 'PASS ' : 'FAIL ') + name + ' .' + key + ' ' + [before, wanted, after, then]);
		id('top').removeAttribute('dir');
	}
}
check('text under dir=auto', 'dir="auto"', () => id('x').firstChild.data = hebrew);
check('text under a hidden dir=auto', 'dir="auto" style="display:none"', () => id('x').firstChild.data = hebrew);
check('a text that comes', 'dir="auto"', () => id('x').prepend(hebrew));
check('an element that comes', 'dir="auto"', target => { const e = document.createElement('i'); e.textContent = hebrew; target.prepend(e); });
check('the dir of the element', '', target => target.dir = 'rtl');
check('the dir of one above all', '', () => id('top').dir = 'rtl');
check('the dir that goes', 'dir="rtl"', target => target.removeAttribute('dir'));
check('dir=auto that comes', '', target => { id('x').textContent = hebrew; target.dir = 'auto'; });

/* A control's value decides the direction of the control itself. */
id('in').innerHTML = '<div class="e" id="anchor"><input id="field" dir="auto" value="abc"></div>';
const color = () => getComputedStyle(id('anchor')).color, first = color();
id('field').value = hebrew;
console.log((first === 'rgb(1, 1, 1)' && color() === 'rgb(2, 2, 2)' ? 'PASS' : 'FAIL') + ' the value of an input ' + first + ' ' + color());

/* Text elsewhere leaves the styles of the document as they are (the count of the styles computed is looked at outside). */
id('many').innerHTML = '<p><i>x</i></p>'.repeat(3000);
for (let i = 0; i < 20; i++) {
	id('far').firstChild.data = 'Text ' + i;
	id('far').getBoundingClientRect();
	getComputedStyle(id('anchor')).color;
}
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"

# How many styles were computed: each of the 6000 elements once, not again for each of the 20 changes elsewhere.
styles=$(sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
echo "$name: $styles styles"
if [ "${styles:-999999}" -gt 40000 ]; then
	echo "$name: FAIL"
	exit 1
fi
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
