#!/bin/sh
# The parts of a formula laid out once come out as when each is measured first
# (which any min-width asks for), and a deep formula takes no more time than its
# depth.
# Last line: browser-mathml-fit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mathml-fit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-mathml-fit.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-mathml-fit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 8px; font: 20px serif } .measured * { min-width: .001px }</style>
<div id="once"></div><div id="again" class="measured"></div><div id="deep"></div>
<script>
const id = name => document.getElementById(name), rects = root => [...root.querySelectorAll('*')].map(e => {
	const r = e.getBoundingClientRect(), at = root.getBoundingClientRect();
	return [r.x - at.x, r.y - at.y, r.width, r.height].map(v => v.toFixed(1)).join(' ');
});
const cases = {
	row: '<mrow><mo>(</mo><mrow><mi>a</mi><mo>+</mo><mn>1</mn></mrow><mo>)</mo></mrow>',
	fraction: '<mfrac><mrow><mi>a</mi><mo>-</mo><mi>b</mi></mrow><mfrac><mn>1</mn><mrow><mi>c</mi><mo>=</mo><mn>12</mn></mrow></mfrac></mfrac>',
	brackets: '<mrow><mo>[</mo><mrow><mfrac><mn>1</mn><mfrac><mn>2</mn><mn>3</mn></mfrac></mfrac></mrow><mo>]</mo></mrow>',
	root: '<mroot><mrow><mi>x</mi><msqrt><mi>y</mi><mo>+</mo><mi>z</mi></msqrt></mrow><mrow><mn>3</mn></mrow></mroot>',
	limits: '<munderover><mo>&#x2211;</mo><mrow><mi>n</mi><mo>=</mo><mn>0</mn></mrow><mi>N</mi></munderover><mover><mrow><mi>a</mi><mi>b</mi><mi>c</mi></mrow><mo>&#xaf;</mo></mover>',
	scripts: '<msup><mrow><mi>e</mi></mrow><mrow><mo>-</mo><msub><mi>t</mi><mrow><mi>i</mi><mi>j</mi></mrow></msub></mrow></msup>',
	padded: '<mpadded width="60px" lspace="5px"><mrow><mi>p</mi><mi>q</mi></mrow></mpadded>',
	framed: '<mrow style="padding:3px 7px;border:2px solid;margin:4px"><mi>f</mi><mrow style="width:50px"><mi>g</mi></mrow><mrow style="max-width:4px"><mi>h</mi><mi>i</mi></mrow></mrow>',
	matrix: '<mrow><mo>{</mo><mtable><mtr><mtd><mrow><mi>p</mi><mo>+</mo><mi>q</mi></mrow></mtd><mtd><mi>r</mi></mtd></mtr></mtable></mrow>'
};
for (const name in cases) for (const dir of ['ltr', 'rtl']) for (const display of ['inline', 'block']) {
	for (const box of [id('once'), id('again')])
		box.innerHTML = '<math dir="' + dir + '" display="' + display + '">' + cases[name] + '</math>';
	const once = rects(id('once')), again = rects(id('again'));
	const at = once.findIndex((r, index) => r !== again[index]);
	console.log(at < 0 ? 'PASS ' + name + ' ' + dir + ' ' + display : 'FAIL ' + name + ' ' + dir + ' ' + display + ': ' + once[at] + ' for ' + again[at]);
}

/* A formula of twice the depth takes about twice the time (measuring each level first took four times). */
const deep = id('deep'), time = depth => {
	deep.innerHTML = ('<math>' + '<mrow>'.repeat(depth) + '<mi>x</mi>' + '</mrow>'.repeat(depth) + '</math> ').repeat(150);
	let least = 1e9;
	for (let i = 0; i < 9; i++) {
		deep.style.fontSize = 16 + i % 2 + 'px';
		const start = performance.now();
		deep.getBoundingClientRect().height;
		least = Math.min(least, performance.now() - start);
	}
	return least;
};
const shallow = time(20), twice = time(40);
console.log((twice < shallow * 3 ? 'PASS' : 'FAIL') + ' time by depth ' + shallow.toFixed(1) + ' ' + twice.toFixed(1));
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 --threads "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
