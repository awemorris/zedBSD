#!/bin/sh
# A formula nothing changed in is kept when the page around it is laid out again
# (its stretched brackets, bars and roots with it), one that changed is made
# again whole, and every layout is the one the page gets made anew.
# Last line: browser-layout-reuse-math-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-math-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-layout-reuse-math.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-layout-reuse-math-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 8px; font: 16px serif } #box { width: 500px }</style>
<div id="box">
<p id="lead">Lead</p>
<div class="f"><math display="block"><mrow><mo>(</mo><mfrac><mrow><mi>a</mi><mo>+</mo><mn>1</mn></mrow><msqrt><mi>b</mi></msqrt></mfrac><mo>)</mo></mrow><mo>=</mo><munderover><mo>&#x2211;</mo><mrow><mi>n</mi><mo>=</mo><mn>0</mn></mrow><mi>N</mi></munderover><msup><mi>x</mi><mn>2</mn></msup></math></div>
<p class="f">Text with <math><msubsup><mo>&#x222b;</mo><mn>0</mn><mn>1</mn></msubsup><mover><mrow><mi>u</mi><mi>v</mi></mrow><mo>&#xaf;</mo></mover></math> in the line.</p>
<math class="f" id="m" display="block"><mo id="open">[</mo><mfrac id="part"><mn>1</mn><mfrac><mn>2</mn><mn>3</mn></mfrac></mfrac><mo id="close">]</mo><mtext id="end">end</mtext></math>
<math class="f" display="block"><mrow><mo>{</mo><mtable><mtr><mtd><mi>p</mi></mtd><mtd><mi>q</mi></mtd></mtr><mtr><mtd><mroot><mi>r</mi><mn>3</mn></mroot></mtd><mtd><mi>s</mi></mtd></mtr></mtable></mrow></math>
<p id="tail">Tail</p>
</div>
<script>
const id = name => document.getElementById(name), box = id('box'), m = id('m');
const boxes = root => [...root.querySelectorAll('*')].map(e => {
	const r = e.getBoundingClientRect();
	return [r.x, r.y, r.width, r.height].map(v => v.toFixed(2)).join(' ');
});

/* Each step changes the page after a layout; what comes out is compared with the same content in new elements, which nothing is kept of. */
function check(name, change) {
	boxes(box);
	change();
	const kept = boxes(box), copy = box.cloneNode(true);
	box.replaceWith(copy);
	const made = boxes(copy);
	copy.replaceWith(box);
	const at = kept.findIndex((line, index) => line !== made[index]);
	console.log(at < 0 && kept.length === made.length ? 'PASS ' + name : 'FAIL ' + name + ' at ' + box.querySelectorAll('*')[at].localName + ': ' + kept[at] + ' for ' + made[at]);
	boxes(box);
}
check('text before', () => id('lead').textContent = 'More');
check('a taller block before', () => id('lead').style.height = '70px');
check('a narrower block around', () => box.style.width = '320px');
check('a larger font', () => box.style.fontSize = '22px');
const before = id('open').getBoundingClientRect().height;
check('a lower part beside brackets', () => id('part').lastElementChild.replaceWith(document.createElementNS(m.namespaceURI, 'mn')));
check('no part beside them', () => id('part').remove());
console.log((id('open').getBoundingClientRect().height < before ? 'PASS' : 'FAIL') + ' brackets shrink');
check('a bracket that no longer stretches', () => id('close').setAttribute('stretchy', 'false'));
check('room before an operator', () => id('close').setAttribute('lspace', '20px'));
check('an operator that is the last', () => id('end').remove());
check('compact style around', () => box.style.mathStyle = 'compact');
check('deeper style around', () => box.style.mathDepth = '2');
check('the other direction', () => box.dir = 'rtl');
check('text after', () => id('tail').textContent = 'Last');
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"

# The layouts told apart from ones made whole, and how many blocks were kept (13 without the formulas).
differ=$(sed -n 's/^layout-cache:.* mismatches=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
kept=$(sed -n 's/^layout-cache:.* grafts=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
echo "$name: $kept kept, $differ differ"
if [ "${differ:-1}" -ne 0 ] || [ "${kept:-0}" -lt 40 ]; then
	echo "$name: FAIL"
	exit 1
fi
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
