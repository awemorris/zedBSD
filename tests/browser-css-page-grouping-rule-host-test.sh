#!/bin/sh
# Checks CSSPageRule inheritance from CSSGroupingRule, @page margin at-rules
# (@top-left, @top-right, insertRule, deleteRule), dropping unknown descriptors
# such as marks, omitting portrait in size descriptors, and round-trip re-parse.
# Last line: browser-css-page-grouping-rule-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-page-grouping-rule-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-page-grouping-rule-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-page-grouping-rule.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSSPageRule grouping and descriptors</title>
<style>
@page { marks: crop; size: A4; margin: 1cm; size: a4 landscape; foo: bar; margin-left: 2px; }
@page :first { color: red; size: 10px; @top-left { content: "x"; } }
@page a:left { size: b5 portrait; }
@page b { size: portrait b5; page-orientation: rotate-left; }
</style>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}

var rules = Array.prototype.slice.call(document.styleSheets[0].cssRules);
check('ctor-inherits-grouping', String(Object.getPrototypeOf(CSSPageRule) === CSSGroupingRule), 'true');
check('r0-instanceof-grouping', String(rules[0] instanceof CSSGroupingRule), 'true');
check('r0-text', rules[0].cssText, '@page { margin: 1cm 1cm 1cm 2px; size: a4 landscape; }');
check('r0-style', rules[0].style.cssText, 'margin: 1cm 1cm 1cm 2px; size: a4 landscape;');
check('r0-len', String(rules[0].style.length), '5');
check('r0-rules-len', String(rules[0].cssRules.length), '0');

check('r1-text', rules[1].cssText, '@page :first { color: red; size: 10px; @top-left { content: "x"; } }');
check('r1-style', rules[1].style.cssText, 'color: red; size: 10px;');
check('r1-rules-len', String(rules[1].cssRules.length), '1');
check('r1-m0-name', rules[1].cssRules[0].name, 'top-left');
check('r1-m0-type', String(rules[1].cssRules[0].type), '9');
check('r1-m0-text', rules[1].cssRules[0].cssText, '@top-left { content: "x"; }');

check('r2-text', rules[2].cssText, '@page a:left { size: b5; }');
check('r2-style', rules[2].style.cssText, 'size: b5;');
check('r3-text', rules[3].cssText, '@page b { size: b5; page-orientation: rotate-left; }');

/* insertRule and deleteRule for margin rules. */
var idx = rules[0].insertRule('@top-right { content: "y"; }', 0);
check('insert-ok', idx + ' ' + rules[0].cssText, '0 @page { margin: 1cm 1cm 1cm 2px; size: a4 landscape; @top-right { content: "y"; } }');
rules[0].deleteRule(0);
check('delete-ok', String(rules[0].cssRules.length), '0');

/* Negative guard 1: inserting a non-margin style rule throws SyntaxError. */
var neg1 = 'none';
try { rules[0].insertRule('div { color: red; }', 0); } catch (e) { neg1 = e.name; }
check('neg1-insert-style-syntaxerror', neg1, 'SyntaxError');

/* Negative guard 2: inserting an @media rule inside @page throws SyntaxError. */
var neg2 = 'none';
try { rules[0].insertRule('@media all { div { color: red; } }', 0); } catch (e) { neg2 = e.name; }
check('neg2-insert-media-syntaxerror', neg2, 'SyntaxError');

/* Negative guard 3: setting unknown marks descriptor is ignored; out-of-range deleteRule throws IndexSizeError. */
rules[0].style.setProperty('marks', 'crop');
check('neg3-marks-ignored', rules[0].style.getPropertyValue('marks'), '');
var neg3Del = 'none';
try { rules[0].deleteRule(0); } catch (e) { neg3Del = e.name; }
check('neg3-delete-oob-indexsize', neg3Del, 'IndexSizeError');

/* Round-trip re-parse assertion on serialized @page with margin rule. */
var st = document.createElement('style');
st.textContent = rules[1].cssText;
document.head.appendChild(st);
check('roundtrip-reparse', st.sheet.cssRules[0].cssText, rules[1].cssText);
st.textContent = '@media all { @top-left { color: red; } b { color: red; } } @page { @top-left x { color: red; } @top-center; @top-right/* c */{ color: red; } }';
check('margin-only-in-page', String(st.sheet.cssRules[0].cssRules.length), '1');
check('margin-malformed-dropped', st.sheet.cssRules[1].cssText, '@page { @top-right { color: red; } }');

/* A string set as a margin rule's style replaces its declarations. */
var marginStyle = st.sheet.cssRules[1].cssRules[0];
marginStyle.style = 'content: "z"; color: blue';
check('margin-style-set', marginStyle.cssText, '@top-right { content: "z"; color: blue; }');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
