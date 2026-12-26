#!/bin/sh
# Checks CSS Nesting CSSOM serialization, implicit '& ' selector prefixing,
# filtering of disallowed nested at-rules, insertRule validation (SyntaxError
# vs HierarchyRequestError), nested declaration rules, style matching
# consistency, and prototype tamper resistance.
# Last line: browser-css-nesting-cssom-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-nesting-cssom-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-nesting-cssom.XXXXXX")}
name=browser-css-nesting-cssom-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS nesting CSSOM</title>
<style id="st">
.a { color: red; &:hover { color: blue; } .b { color: lime; } @media (min-width: 1px) { color: cyan; } foo {} @font-face { font-family: x; } @keyframes k {} @unknown x {} }
.plain { color: green; }
@media all {}
</style>
<div class="a" id="host"><span class="b" id="child">hi</span><span class="c" id="child2">yo</span></div>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

var R = st.sheet.cssRules;

// 1. Multi-line nested rule serialization, '& ' prefix, disallowed nested at-rules dropped.
var expectedText = '.a {\n  color: red;\n  &:hover { color: blue; }\n  & .b { color: lime; }\n  @media (min-width: 1px) {\n  color: cyan;\n}\n  & foo { }\n}';
check('nested-csstext', R[0].cssText === expectedText, JSON.stringify(R[0].cssText));
var childList = [...R[0].cssRules].map(function (r) { return r.constructor.name + ':' + (r.selectorText || ''); }).join();
check('nested-list', childList === 'CSSStyleRule:&:hover,CSSStyleRule:& .b,CSSMediaRule:,CSSStyleRule:& foo', childList);

// 2. Unchanged control: non-nested style rule stays single-line.
check('plain-control', R[1].cssText === '.plain { color: green; }', R[1].cssText);

// 3. insertRule error classification inside a style rule.
function tryIns(rule, txt) {
	try {
		var idx = rule.insertRule(txt, 0);
		return idx + ':' + rule.cssRules[0].cssText;
	} catch (e) {
		return e.name;
	}
}
var s = document.createElement('style');
s.textContent = '.x{}';
document.head.appendChild(s);
var sr = s.sheet.cssRules[0];
check('ins-hier-fontface', tryIns(sr, '@font-face{}') === 'HierarchyRequestError', tryIns(sr, '@font-face{}'));
check('ins-hier-keyframes', tryIns(sr, '@keyframes q{}') === 'HierarchyRequestError', tryIns(sr, '@keyframes q{}'));
check('ins-hier-import', tryIns(sr, '@import "x"') === 'HierarchyRequestError', tryIns(sr, '@import "x"'));
check('ins-hier-layer-block', tryIns(sr, '@layer z{}') === 'HierarchyRequestError', tryIns(sr, '@layer z{}'));
check('ins-syntax-layer-stmt', tryIns(sr, '@layer z;') === 'SyntaxError', tryIns(sr, '@layer z;'));
check('ins-syntax-bad-sel', tryIns(sr, '&:x{}') === 'SyntaxError', tryIns(sr, '&:x{}'));
check('ins-syntax-empty', tryIns(sr, '') === 'SyntaxError', tryIns(sr, ''));
check('ins-syntax-brace', tryIns(sr, '}') === 'SyntaxError', tryIns(sr, '}'));
check('ins-scope-prefix', tryIns(sr, '@scope(.a){}') === '0:@scope (& .a) {\n}', 'scope');
check('ins-decl-rule', tryIns(sr, 'color:red') === '0:color: red;', 'decl');
s.remove();

// 4. insertRule inside top-level @media vs nested @media inside a style rule.
var mr = R[2];
var mediaRes = ['@import "x"', '@namespace x "y"', '@font-face{}', 'color:red', 'a{', '@layer q;'].map(function (x) {
	try { return String(mr.insertRule(x, 0)); } catch (e) { return e.name; }
}).join();
check('ins-top-media', mediaRes === 'HierarchyRequestError,HierarchyRequestError,0,SyntaxError,0,0', mediaRes);
var nestedMedia = R[0].cssRules[2];
var nmIdx = nestedMedia.insertRule('background-color: yellow', nestedMedia.cssRules.length);
check('ins-nested-media-decl', nmIdx === 1 && nestedMedia.cssRules[1].cssText === 'background-color: yellow;',
	nmIdx + ':' + (nestedMedia.cssRules[1] && nestedMedia.cssRules[1].cssText));

// 5. Dynamic insertRule updates computed style consistently with cssRules.
var beforeC = getComputedStyle(document.getElementById('child2')).color;
R[0].insertRule('.c { color: rgb(12, 34, 56); }', R[0].cssRules.length);
var afterC = getComputedStyle(document.getElementById('child2')).color;
check('dynamic-style-match', beforeC !== 'rgb(12, 34, 56)' && afterC === 'rgb(12, 34, 56)', beforeC + ' -> ' + afterC);

// 6. What the engine keeps of a nested rule is in the list; what is no rule leaves no trace and does not split the declarations.
function textOf(css) { var e = document.createElement('style'), t; e.textContent = css; document.head.appendChild(e); t = [...e.sheet.cssRules].map(function (r) { return r.cssText; }).join(); e.remove(); return t; }
[['layer', 'a{@layer x{top:1px}}', 'a {\n  @layer x {\n  top: 1px;\n}\n}'],
	['layer-statement', 'a{@layer x;top:1px}', 'a { top: 1px; }'],
	['amp-twice', 'a{&&{top:1px}}', 'a {\n  && { top: 1px; }\n}'],
	['amp-after', 'a{.x&{top:1px}}', 'a {\n  .x& { top: 1px; }\n}'],
	['empty-selector', 'a{b,,c{top:1px}}', 'a { }'],
	['no-block', 'a{@media print;left:1px}', 'a { left: 1px; }'],
	['dropped-between', 'a{top:1px;@foo{b{}}left:1px}', 'a { top: 1px; left: 1px; }'],
	['comment', 'a{/*c*/ b /*d*/{top:1px}}', 'a {\n  & b { top: 1px; }\n}'],
	['scope-end', 'a{@scope (.p) to (.q){top:1px}}', 'a {\n  @scope (& .p) to (.q) {\n  top: 1px;\n}\n}'],
	['two-levels', '@media print{a{b{top:1px}}}', '@media print {\n  a {\n  & b { top: 1px; }\n}\n}']].forEach(function (c) {
	check('parse-' + c[0], textOf(c[1]) === c[2], JSON.stringify(textOf(c[1])));
});
var s2 = document.createElement('style');
s2.textContent = '@scope(.p){} .y{}';
document.head.appendChild(s2);
var sc = s2.sheet.cssRules[0], sy = s2.sheet.cssRules[1];
check('ins-scope', [tryIns(sc, 'top:1px'), tryIns(sc, '>b{top:1px}')].join() === '0:top: 1px;,0:> b { top: 1px; }', tryIns(sc, '>b{top:1px}'));
check('ins-trailing-comment', tryIns(sy, 'b{top:1px} /*x*/') === '0:& b { top: 1px; }', tryIns(sy, 'b{top:1px} /*x*/'));
check('ins-bad-decl', [tryIns(sy, 'nope:1px'), tryIns(sy, 'top:zz'), tryIns(sy, 'b,{}')].join() === 'SyntaxError,SyntaxError,SyntaxError', tryIns(sy, 'top:zz'));
s2.remove();

// 7. A rule taken out has no parent and no sheet, nor have the rules inside it a sheet; the rest keep theirs.
var s3 = document.createElement('style');
s3.textContent = '@media all{.g1{top:1px} .g2{top:2px}} .g3{top:3px} .g4{top:4px}';
document.head.appendChild(s3);
var S3 = s3.sheet, media = S3.cssRules[0], g1 = media.cssRules[0], g2 = media.cssRules[1], g3 = S3.cssRules[1], g4 = S3.cssRules[2];
function home(r) { return (r.parentRule === null ? '-' : r.parentRule === media ? 'media' : '?') + (r.parentStyleSheet === null ? '-' : r.parentStyleSheet === S3 ? 'sheet' : '?'); }
check('home-before', [media, g1, g3].map(home).join() === '-sheet,mediasheet,-sheet', [media, g1, g3].map(home).join());
media.deleteRule(0);
check('home-nested', [media, g1, g2].map(home).join() === '-sheet,--,mediasheet', [media, g1, g2].map(home).join());
S3.deleteRule(0);
check('home-deleted', [media, g2, g3, g4].map(home).join() === '--,media-,-sheet,-sheet', [media, g2, g3, g4].map(home).join());
check('home-same', S3.cssRules[0] === g3 && S3.cssRules[1] === g4 && S3.cssRules.length === 2, S3.cssRules.length);
check('gone-text', media.cssText.indexOf('.g2') > 0 && g1.cssText === '.g1 { top: 1px; }', g1.cssText);
function thrown(f) { try { f(); return 'none'; } catch (e) { return e.name; } }
check('delete-errors', [thrown(function () { S3.deleteRule(); }), thrown(function () { S3.deleteRule(9); }), thrown(function () { S3.deleteRule(-1); })].join() === 'TypeError,IndexSizeError,IndexSizeError',
	[thrown(function () { S3.deleteRule(); }), thrown(function () { S3.deleteRule(9); })].join());
s3.remove();

// 8. Prototype tampering safety.
var origSplit = String.prototype.split;
var origMap = Array.prototype.map;
var origJoin = Array.prototype.join;
String.prototype.split = function () { throw new Error('tampered split'); };
Array.prototype.map = function () { throw new Error('tampered map'); };
Array.prototype.join = function () { throw new Error('tampered join'); };
var tIdx = R[0].insertRule('.d { color: purple; }', R[0].cssRules.length);
var tText = R[0].cssRules[tIdx].cssText;
String.prototype.split = origSplit;
Array.prototype.map = origMap;
Array.prototype.join = origJoin;
check('tamper-safe', tText === '& .d { color: purple; }', tText);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
