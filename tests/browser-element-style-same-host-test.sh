#!/bin/sh
# Checks that an element gives the same style and the same dataset each time
# ([SameObject]): what a page adds to the objects stays, they follow the
# element's attributes through every change, and they stay with the element as
# it leaves the document, comes back, goes to another document or is left by
# its frame, while a clone has its own.  They are objects of the realm of the
# element's document, whichever realm's getter reads first, and the collector
# keeps and moves them rightly (the page runs again with the heap checked
# around every collection).
# Last line: browser-element-style-same-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-element-style-same-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-element-style-same-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd) || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><body><p id=p style="color: red" data-a=1></p><iframe id=f srcdoc="<p id=q style='top: 1px' data-b=2></p>"></iframe><script>
function say(n, v) { console.log('LINE ' + n + ' ' + v); }
/* Makes short-lived objects, which the collector frees. */
function churn() { var i, a; for (i = 0; i < 60000; i++) a = { n: [i, '' + i] }; return a.n[0]; }
function same(e) { return (e.style === e.style) + ' ' + (e.dataset === e.dataset); }
var svg = 'http://www.w3.org/2000/svg', math = 'http://www.w3.org/1998/Math/MathML';
onload = function () {
	var p = document.getElementById('p'), frame = document.getElementById('f'), w = frame.contentWindow, d = w.document, q = d.getElementById('q'), s, m, t, c, i, n, e, get, held, lost, kept, dead;
	say('html', same(p));
	e = document.createElementNS(svg, 'g'); say('svg', same(e));
	e = document.createElementNS(svg, 'nothing'); say('svg unknown', same(e));
	e = document.createElementNS(math, 'mi'); say('math', same(e));
	e = document.createElement('no-such'); say('unknown', same(e));
	s = p.style; m = p.dataset; s.mine = 'kept'; say('added', p.style.mine + ' ' + (p.style === s));
	churn(); say('after a while', p.style.mine + ' ' + (p.style === s) + ' ' + (p.dataset === m));
	for (i = 0; i < 40; i++) s['mine' + i] = i;
	churn(); say('many added', p.style.mine39 + ' ' + (p.style === s));
	p.setAttribute('style', 'left: 3px'); say('attribute', (p.style === s) + ' ' + s.left + ' [' + s.color + ']');
	p.style = 'left: 4px'; say('assigned', (p.style === s) + ' ' + s.left + ' ' + p.getAttribute('style'));
	p.removeAttribute('style'); say('attribute gone', (p.style === s) + ' [' + s.left + '] ' + s.length);
	s.top = '5px'; say('written after', p.getAttribute('style') + ' ' + p.style.mine);
	m.b = 2; p.removeAttribute('data-a'); say('dataset', (p.dataset === m) + ' ' + Object.keys(m).join() + ' ' + p.getAttribute('data-b'));
	c = p.cloneNode(true); say('clone', (c.style === s) + ' ' + (c.dataset === m) + ' ' + c.style.top + ' ' + c.style.mine + ' ' + c.dataset.b);
	c.style.top = '6px'; say('clone written', s.top + ' ' + c.style.top);
	p.remove(); churn(); say('removed', (p.style === s) + ' ' + s.mine); document.body.append(p); say('back', (p.style === s) + ' ' + s.top);
	t = q.style; n = q.dataset; t.mine = 'frame'; say('frame', same(q) + ' ' + (t instanceof w.CSSStyleDeclaration) + ' ' + (n instanceof w.DOMStringMap));
	document.adoptNode(q); document.body.append(q); churn();
	say('adopted', (q.style === t) + ' ' + q.style.mine + ' ' + (q.dataset === n) + ' ' + (q.style instanceof w.CSSStyleDeclaration) + ' ' + t.top);
	get = Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'style').get; e = d.createElement('b'); s = get.call(e);
	say('read by another realm', (s === e.style) + ' ' + (s instanceof w.CSSStyleDeclaration) + ' ' + (s instanceof CSSStyleDeclaration));
	get = Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'dataset').get; m = get.call(e);
	say('dataset by another realm', (m === e.dataset) + ' ' + (m instanceof w.DOMStringMap));
	frame.remove(); churn(); t.left = '7px'; say('frame went', (q.style === t) + ' ' + q.getAttribute('style') + ' ' + n.b);
	/* The declaration alone keeps its element. */
	held = (function () { var x = document.createElement('i'); x.style.left = '8px'; return x.style; })(); churn(); held.top = '9px'; say('alone', held.cssText);
	/* Many elements, whose objects are told apart and keep what was added. */
	kept = []; for (i = 0; i < 3000; i++) { e = document.createElement('u'); e.style.mine = i; e.dataset.n = i; if (i % 3 === 0) kept.push(e); }
	churn(); lost = 0; for (i = 0; i < kept.length; i++) if (kept[i].style.mine !== i * 3 || kept[i].dataset.n !== '' + i * 3) lost++;
	say('many', kept.length + ' ' + lost);
	say('not an element', (function () { try { get.call(document); return 'none'; } catch (x) { return x.name; } })());
	say('end', '');
};
</script></body>
HTML

cat > "$work/page.expected" <<'EOF'
LINE html true true
LINE svg true true
LINE svg unknown true true
LINE math true true
LINE unknown true true
LINE added kept true
LINE after a while kept true true
LINE many added 39 true
LINE attribute true 3px []
LINE assigned true 4px left: 4px;
LINE attribute gone true [] 0
LINE written after top: 5px; kept
LINE dataset true b 2
LINE clone false false 5px undefined 2
LINE clone written 5px 6px
LINE removed true kept
LINE back true 5px
LINE frame true true true true
LINE adopted true frame true true 1px
LINE read by another realm true true false
LINE dataset by another realm true true
LINE frame went true top: 1px; left: 7px; 2
LINE alone left: 8px; top: 9px;
LINE many 1000 0
LINE not an element TypeError
LINE end
EOF

# Runs the page with some settings: what it writes is as expected, and the heap's check says nothing.
fail=0
run_page() {
	label=$1
	shift
	env "$@" timeout 300 "$browser" --run --threads --settle-ms=60000 "file://$work/page.html" > "$work/$label.out" 2>&1
	grep -o 'LINE .*' "$work/$label.out" | sed 's/ *$//' > "$work/$label.lines"
	if ! diff "$work/page.expected" "$work/$label.lines" > "$work/$label.diff"; then
		echo "$label: not as expected"
		head -20 "$work/$label.diff"
		fail=1
	fi
	if grep 'browser: gc:' "$work/$label.out" > "$work/$label.faults"; then
		echo "$label: the heap is not right"
		head -5 "$work/$label.faults"
		fail=1
	fi
}
run_page plain VM_GC_VERIFY=0
run_page checked VM_GC_VERIFY=2 VM_GC_YOUNG=64 VM_GC_AGE=1

if [ "$fail" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
