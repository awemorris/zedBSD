#!/bin/sh
# Checks the CSS Custom Highlight API: Highlight as a set of ranges, HighlightRegistry as a map of names, CSS.highlights,
# the values kept after a page replaced Set.prototype and Map.prototype, highlightsFromPoint, and the cascade of ::highlight()
# (its name, inheritance from the highlight above, the properties it takes, getComputedStyle).
# Last line: browser-highlight-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-highlight-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-highlight}
name=browser-highlight-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

cat > "$work/api.html" <<'HTML'
<!DOCTYPE html><p id=p>Hello world</p><script>
const C = (...a) => console.log('CHK', a.join(' | '));
try {
const t = p.firstChild, r = new Range(); r.setStart(t, 0); r.setEnd(t, 5);
const s = new StaticRange({ startContainer: t, startOffset: 6, endContainer: t, endOffset: 11 });
const h = new Highlight(r); h.add(s);
C(h.size, h.has(r), h.has(s), h.priority, h.type, CSS.highlights === CSS.highlights, CSS.highlights.set('a', h) === CSS.highlights, CSS.highlights.size);
C([...h].length, [...CSS.highlights.keys()].join(), h.keys === h.values, h[Symbol.iterator] === h.values, CSS.highlights[Symbol.iterator] === CSS.highlights.entries);
h.priority = 3; h.type = 'grammar-error'; h.type = 'bogus';
C(h.priority, h.type, h.delete(s), h.delete(s), h.size);
const seen = []; const it = h.values(); h.add(s); for (const x of it) seen.push(x === r ? 'r' : 's'); C(seen.join());
h.forEach((v, k, m) => { seen.length = 0; seen.push(v === k, m === h); }); C(seen.join());
const e = [];
for (const f of [() => new HighlightRegistry(), () => new Highlight(1), () => CSS.highlights.set('b', {}), () => h.add(null), () => h.add({})]) {
	try { f(); e.push('no'); } catch (x) { e.push(x.name); }
}
C(e.join(), Object.prototype.toString.call(h), Object.prototype.toString.call(CSS.highlights), Highlight.length, HighlightRegistry.prototype.highlightsFromPoint.length);
C(CSS.highlights.delete('a'), CSS.highlights.delete('a'), CSS.highlights.get('a'), CSS.highlights.has('a'));
} catch (x) { C('ERR', x); }
</script>
HTML
run_js_check api 'CHK 2 | true | true | 0 | highlight | true | true | 1|CHK 2 | a | true | true | true|CHK 3 | grammar-error | true | false | 1|CHK r,s|CHK true,true|CHK TypeError,TypeError,TypeError,TypeError,TypeError | [object Highlight] | [object HighlightRegistry] | 0 | 2|CHK true | false |  | false'

cat > "$work/tamper.html" <<'HTML'
<!DOCTYPE html><p id=p>Hello</p><script>
const t = p.firstChild, r = new Range(); r.setStart(t, 0); r.setEnd(t, 5);
const bad = () => { throw new Error('page method'); };
for (const k of ['add', 'has', 'delete', 'values', 'forEach']) Set.prototype[k] = bad;
for (const k of ['get', 'set', 'has', 'forEach', 'delete']) Map.prototype[k] = bad;
const h = new Highlight(r);
CSS.highlights.set('x', h);
console.log('CHK ' + h.size + ' | ' + h.has(r) + ' | ' + (CSS.highlights.get('x') === h) + ' | ' + CSS.highlights.size);
</script>
HTML
run_js_check tamper 'CHK 1 | true | true | 1'

cat > "$work/point.html" <<'HTML'
<!DOCTYPE html><style>body { margin: 0; font: 16px sans-serif }</style><p id=p>Hello world</p><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const t = p.firstChild, r = new Range(); r.setStart(t, 0); r.setEnd(t, 5);
const s = new StaticRange({ startContainer: t, startOffset: 6, endContainer: t, endOffset: 11 });
const low = new Highlight(r), high = new Highlight(r, s); high.priority = 1;
CSS.highlights.set('high', high); CSS.highlights.set('low', low);
const a = r.getClientRects()[0];
const b = (() => { const q = new Range(); q.setStart(t, 6); q.setEnd(t, 11); return q.getClientRects()[0]; })();
const names = (x, y) => CSS.highlights.highlightsFromPoint(x, y).map(h => (h.highlight === high ? 'high' : 'low') + ':' + h.ranges.length).join();
C(names(a.left + 1, a.top + a.height / 2));
C(names(b.left + 1, b.top + b.height / 2));
C(names(b.right + 50, b.top + 500) === '');
let e = ''; try { CSS.highlights.highlightsFromPoint(NaN, 0); e = 'no'; } catch (x) { e = x.name; }
C(e);
</script>
HTML
run_js_check point 'CHK high:1,low:1|CHK high:1|CHK true|CHK TypeError'

cat > "$work/cascade.html" <<'HTML'
<!DOCTYPE html><style>
p { color: rgb(1, 2, 3); --bg: rgb(5, 6, 7) }
:root::highlight(a) { background-color: rgb(10, 0, 0) }
div::highlight(a) { color: rgb(0, 100, 0) }
p::highlight(a) { text-decoration: underline; margin: 9px; font-size: 40px }
::highlight(b) { color: rgb(0, 0, 200) }
p::highlight( c ) { background-color: var(--bg) }
::highlight(\31 23) { color: rgb(9, 9, 9) }
</style><div id=d><p id=p>Hello</p></div><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const g = (e, n) => getComputedStyle(e, n);
const s = g(p, '::highlight(a)');
C(s.color, s.backgroundColor, s.textDecorationLine, s.marginTop, s.fontSize);
C(g(d, '::highlight(a)').textDecorationLine, g(d, '::highlight(a)').color, g(p, '::highlight(b)').color);
C(g(p, '::highlight(c)').backgroundColor, g(p, '::highlight(zz)').color, g(p, '::highlight(zz)').backgroundColor);
C(document.styleSheets[0].cssRules[5].selectorText, g(p, '::highlight(123)').color, getComputedStyle(p).color, getComputedStyle(p).backgroundColor);
</script>
HTML
run_js_check cascade 'CHK rgb(0, 100, 0) | rgb(10, 0, 0) | underline | 0px | 16px|CHK none | rgb(0, 100, 0) | rgb(0, 0, 200)|CHK rgb(5, 6, 7) | rgb(1, 2, 3) | rgba(0, 0, 0, 0)|CHK p::highlight(c) | rgb(9, 9, 9) | rgb(1, 2, 3) | rgba(0, 0, 0, 0)'

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
