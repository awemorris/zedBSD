#!/bin/sh
# Checks CSSFontFaceRule.style descriptor read/write (src, font-family,
# font-weight, font-display, unicode-range, setProperty, removeProperty,
# getPropertyValue, getPropertyPriority, item, indexed access, cssText,
# invalid value rejection, identity, readonly rule.style, prototype-tamper
# resistance, and post-render single dynamic mutations).
# Last line: browser-font-face-rule-style-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-rule-style-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-face-rule-style}
name=browser-font-face-rule-style-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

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

# 1. Full sequential mutation suite on a single CSSFontFaceRule.
cat > "$work/seq.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-face{font-family:A;src:url(a)}</style><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const r = st.sheet.cssRules[0];
const s = r.style;
C('proto', Object.prototype.toString.call(s) + Object.prototype.toString.call(r) + (s instanceof CSSStyleDeclaration), r.cssText, s.length);
s.src = 'url(b) tech(variations)';
C('src=', r.cssText, s.length);
s.src = 'junk';
C('src=bad', r.cssText, s.length);
s.setProperty('src', 'url(c)');
C('set src', r.cssText, s.length);
s.setProperty('font-weight', '700');
C('set fw', r.cssText, s.length);
s.fontWeight = '100 900';
C('fw=', r.cssText, s.length);
s.fontWeight = 'zzz';
C('fw bad', r.cssText, s.length);
s.fontFamily = '"B C"';
C('ff', r.cssText, s.length);
s.setProperty('font-display', 'swap');
C('disp', r.cssText, s.length);
s.setProperty('unicode-range', 'U+0-FF');
C('ur', r.cssText, s.length);
C('rm', s.removeProperty('src'), r.cssText, s.length);
C('rm fw', s.removeProperty('font-weight'), r.cssText, s.length);
C('rm none', s.removeProperty('font-weight'), s.length);
s.setProperty('font-weight', '700', 'important');
C('imp', r.cssText, s.getPropertyPriority('font-weight'), s.length);
s.setProperty('color', 'red');
C('color', r.cssText, s.length);
s.cssText = 'font-family:Z;src:url(z);color:red';
C('cssText', s.cssText, r.cssText, s.length);
C('get', s.getPropertyValue('font-family') + ',' + s.fontFamily + ',' + s.getPropertyPriority('src') + ',' + s[0] + ',' + s.item(1) + ',' + s.color);
C('same', r.style === s);
r.style = 'font-family:Q;src:url(q)';
C('style=', r.cssText, s.length);
</script>
HTML
run_js_check seq \
	'CHK proto | [object CSSStyleDeclaration][object CSSFontFaceRule]true | @font-face { font-family: A; src: url("a"); } | 2|CHK src= | @font-face { font-family: A; src: url("b") tech(variations); } | 2|CHK src=bad | @font-face { font-family: A; src: url("b") tech(variations); } | 2|CHK set src | @font-face { font-family: A; src: url("c"); } | 2|CHK set fw | @font-face { font-family: A; src: url("c"); font-weight: 700; } | 3|CHK fw= | @font-face { font-family: A; src: url("c"); font-weight: 100 900; } | 3|CHK fw bad | @font-face { font-family: A; src: url("c"); font-weight: 100 900; } | 3|CHK ff | @font-face { font-family: "B C"; src: url("c"); font-weight: 100 900; } | 3|CHK disp | @font-face { font-family: "B C"; src: url("c"); font-weight: 100 900; font-display: swap; } | 4|CHK ur | @font-face { font-family: "B C"; src: url("c"); font-weight: 100 900; font-display: swap; unicode-range: U+0-FF; } | 5|CHK rm | url("c") | @font-face { font-family: "B C"; font-weight: 100 900; font-display: swap; unicode-range: U+0-FF; } | 4|CHK rm fw | 100 900 | @font-face { font-family: "B C"; font-display: swap; unicode-range: U+0-FF; } | 3|CHK rm none |  | 3|CHK imp | @font-face { font-family: "B C"; font-display: swap; unicode-range: U+0-FF; font-weight: 700 !important; } | important | 4|CHK color | @font-face { font-family: "B C"; font-display: swap; unicode-range: U+0-FF; font-weight: 700 !important; color: red; } | 5|CHK cssText | font-family: Z; src: url("z"); | @font-face { font-family: Z; src: url("z"); } | 2|CHK get | Z,Z,,font-family,src,|CHK same | true|CHK style= | @font-face { font-family: Z; src: url("z"); } | 2'

# 2. Prototype tampering must not break CSSFontFaceRule.style operations.
cat > "$work/tamper.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-face{font-family:A;src:url(a)}</style><script>
const r = st.sheet.cssRules[0];
const s = r.style;
String.prototype.replace = function () { throw new Error('tampered replace'); };
String.prototype.toLowerCase = function () { throw new Error('tampered lower'); };
String.prototype.trim = function () { throw new Error('tampered trim'); };
Array.prototype.map = function () { throw new Error('tampered map'); };
Array.prototype.join = function () { throw new Error('tampered join'); };
Array.prototype.splice = function () { throw new Error('tampered splice'); };
s.fontWeight = '600';
s.src = 'url(b) format(woff2)';
const old = s.removeProperty('font-weight');
console.log('CHK', old, '|', s.fontFamily, '|', s.src, '|', r.cssText);
</script>
HTML
run_js_check tamper \
	'CHK 600 | A | url("b") format("woff2") | @font-face { font-family: A; src: url("b") format("woff2"); }'

# 3. Post-render single dynamic mutation on CSSFontFaceRule.style.
cat > "$work/dyn-post-render.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-face{font-family:A;src:url(a)}</style><p>hi</p><script>
const r = st.sheet.cssRules[0];
console.log('CHK before', r.cssText);
requestAnimationFrame(() => setTimeout(() => {
	r.style.fontWeight = '300 800';
	console.log('CHK after', r.cssText, r.style.fontWeight, r.style.length);
}, 50));
</script>
HTML
run_js_check dyn-post-render \
	'CHK before @font-face { font-family: A; src: url("a"); }|CHK after @font-face { font-family: A; src: url("a"); font-weight: 300 800; } 300 800 3'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
