#!/bin/sh
# Checks CSSStyleSheet.insertRule with @import and @namespace: where each may
# go and what is thrown elsewhere, and that an inserted @import fetches its
# sheet, applies it, gives it as rule.styleSheet, follows its media and stops
# applying when it is deleted.  The expected values are Chromium's.
# Last line: browser-insert-import-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-insert-import-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-insert-import}
name=browser-insert-import-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8><style id=a></style><style id=b>@layer a; p{margin:0}</style><style id=c>@import "data:text/css,p{top:0}"; p{margin:0}</style><style id=d>@namespace url(x); p{margin:0}</style><style id=e>@media all{}</style><p id=t>t</p>
<style id=f>@import "data:text/css,p{left:1px}"; @namespace url(x);</style>
<script>
const I='@import url("data:text/css,%23t%7Bcolor:rgb(0,128,0)%7D")', L='@import url("data:text/css,%23t%7Bbackground-color:rgb(1,2,3)%7D") print;';
function t(l,id,r,i){const s=document.getElementById(id).sheet;try{const k=s.insertRule(r,i);console.log('CASE '+l+' ok '+k+' '+[...s.cssRules].map(x=>x.constructor.name).join())}catch(e){console.log('CASE '+l+' '+e.name+' '+s.cssRules.length)}}
t('empty','a',I+';',0);t('open','a',I,1);t('second after','a',L,1);t('style between','a','p{}',1);t('style end','a','p{top:0}',3);t('import after style','a',I,4);t('index','a',I,9);
t('layer1','b',I,1);t('layer0','b',I,0);
t('c1','c',I,1);t('c2','c',I,2);t('c style0','c','p{}',0);
t('d1','d',I,1);t('d0','d',I,0);t('ns in styles','b','@namespace url(y);',0);t('ns empty','e','@namespace url(y);',0);t('ns f','f','@namespace z url(y);',2);t('ns f0','f','@namespace z url(y);',0);t('imp f1','f',I,1);t('imp f end','f',I,3);
t('bad','a','@import;',0);t('two','a',I+';p{}',0);t('charset','a','@charset "x";',0);
const s=a.sheet,r=s.cssRules[0];console.log('CASE now '+r.cssText+' '+r.styleSheet+' '+(r.parentStyleSheet===s)+' '+r.href.slice(0,9)+' '+a.textContent.length);
setTimeout(()=>{const g=getComputedStyle(document.getElementById('t'));console.log('CASE later '+g.color+' '+g.backgroundColor+' '+(r.styleSheet&&r.styleSheet.cssRules.length)+' '+(r.styleSheet&&r.styleSheet.ownerRule===r));
r.styleSheet&&r.styleSheet.cssRules[0].style.setProperty('color','rgb(9,9,9)');console.log('CASE edited '+g.color);
s.cssRules[1].media.mediaText='all';console.log('CASE media '+s.cssRules[1].cssText);
setTimeout(()=>{console.log('CASE media later '+g.backgroundColor);while(s.cssRules.length)s.deleteRule(0);b.sheet.deleteRule(0);c.sheet.disabled=true;b.sheet.disabled=true;d.sheet.disabled=true;f.sheet.disabled=true;console.log('CASE deleted '+g.color+' '+g.backgroundColor)},300)},400);
</script>
HTML

cat > "$work/want" <<'WANT'
CASE empty ok 0 CSSImportRule
CASE open ok 1 CSSImportRule,CSSImportRule
CASE second after ok 1 CSSImportRule,CSSImportRule,CSSImportRule
CASE style between HierarchyRequestError 3
CASE style end ok 3 CSSImportRule,CSSImportRule,CSSImportRule,CSSStyleRule
CASE import after style HierarchyRequestError 4
CASE index IndexSizeError 4
CASE layer1 HierarchyRequestError 2
CASE layer0 ok 0 CSSImportRule,CSSLayerStatementRule,CSSStyleRule
CASE c1 ok 1 CSSImportRule,CSSImportRule,CSSStyleRule
CASE c2 ok 2 CSSImportRule,CSSImportRule,CSSImportRule,CSSStyleRule
CASE c style0 HierarchyRequestError 4
CASE d1 HierarchyRequestError 2
CASE d0 ok 0 CSSImportRule,CSSNamespaceRule,CSSStyleRule
CASE ns in styles InvalidStateError 3
CASE ns empty InvalidStateError 1
CASE ns f ok 2 CSSImportRule,CSSNamespaceRule,CSSNamespaceRule
CASE ns f0 InvalidStateError 3
CASE imp f1 ok 1 CSSImportRule,CSSImportRule,CSSNamespaceRule,CSSNamespaceRule
CASE imp f end HierarchyRequestError 4
CASE bad SyntaxError 4
CASE two SyntaxError 4
CASE charset SyntaxError 4
CASE now @import url("data:text/css,%23t%7Bcolor:rgb(0,128,0)%7D"); [object CSSStyleSheet] true data:text 0
CASE later rgb(0, 128, 0) rgba(0, 0, 0, 0) 1 true
CASE edited rgb(0, 128, 0)
CASE media @import url("data:text/css,%23t%7Bbackground-color:rgb(1,2,3)%7D") all;
CASE media later rgb(1, 2, 3)
CASE deleted rgb(0, 0, 0) rgba(0, 0, 0, 0)
WANT
timeout 60 "$browser" --run --settle-ms=1500 "$work/test.html" < /dev/null > "$work/run.txt" 2>&1
grep -a -o 'CASE .*' "$work/run.txt" > "$work/got"
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
