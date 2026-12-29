#!/bin/sh
# Checks on the Linux host that CSS @font-face rules appear in document.fonts
# in cascade order (before script-added FontFace objects, excluding shadow tree
# rules), expose their descriptors and status, settle FontFace.loaded and
# document.fonts.load() with matching FontFace objects, report sheet faces in
# loadingdone/loadingerror events, disconnect cleanly when rules leave, and
# work inside iframes.
#   --run --async and --run --threads
# Last line: browser-font-face-set-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-set-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
case "$browser" in
/*) ;;
*) browser="$root/$browser" ;;
esac
font=${BROWSER_FONT:-}
if [ -z "$font" ]; then
	for f in "$root/userland/desktop/fonts/mahora/Mahora-Regular.ttf" \
	    /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf \
	    /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf; do
		if [ -f "$f" ]; then
			font=$f
			break
		fi
	done
fi
case "$font" in
""|/*) ;;
*) font="$root/$font" ;;
esac
work=${1:-$root/build/tmp/browser-font-face-set}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-face-set-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" "$font" <<'PY'
import functools, http.server, os, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser, default_font = sys.argv[1], sys.argv[2], sys.argv[3]

def font(path, advance):
    pen = TTGlyphPen(None)
    pen.moveTo((20, 0))
    pen.lineTo((20, 700))
    pen.lineTo((advance - 20, 700))
    pen.lineTo((advance - 20, 0))
    pen.closePath()
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "space", "a"])
    builder.setupCharacterMap({32: "space", 97: "a"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": pen.glyph()})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "a": (advance, 20)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "X", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

font("base.ttf", 400)
font("now.ttf", 950)
font("two.ttf", 700)
font("held.ttf", 950)

HEAD = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<style id="base">@font-face{font-family:B;src:url(base.ttf)}'
    '#t{font-size:100px;white-space:nowrap;font-family:B}</style>'
    'CSSX<script>'
    'function L(x) { console.log("@" + x); }\n'
    'function W() { return document.getElementById("t").getBoundingClientRect().width.toFixed(0); }\n'
    'function S(f) { return f.family + ":" + f.status; }\n'
    'function A() { return "[" + Array.from(document.fonts, S).join(",") + "]"; }\n'
    'function E(e) { L(e.type + " [" + Array.prototype.map.call(e.fontfaces, S).join(",") + "] " + document.fonts.status); }\n'
    'function LISTEN() { ["loading", "loadingdone", "loadingerror"].forEach(function (n) { document.fonts.addEventListener(n, E); }); }\n'
    'function CSS(c, first) { var s = document.createElement("style"); s.textContent = c; '
    'if (first) document.head.insertBefore(s, document.head.firstChild); else document.head.appendChild(s); return s; }\n'
    'function T(f) { try { return String(f()); } catch (e) { return e.name + ": " + e.message; } }\n'
    'function G(n) { return Array.from(document.fonts).filter(function (f) { return f.family.replace(/"/g, "") === n; })[0]; }\n'
    'function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n'
    'function P(p) { return p.then(function (v) { return "ok " + (Array.isArray(v) ? "[" + v.map(S).join(",") + "]" : v && v.family); }, '
    'function (e) { return "rej " + e.name + ": " + e.message; }); }\n'
    '</script><body><span id="t">aaaaaaaaaa</span><script>var t = document.getElementById("t"), F = document.fonts;\n'
)

def later(js):
    return "onload = async function () { await wait(400); try { %s } catch (e) { L('THROW ' + e); } L('END'); };" % js

# Each case: (extra_head, script_js, expected_lines, expected_requests_or_None)
PAGES = {
    "basic": (
        "<style>@font-face{font-family:'Good Font';src:url(now.ttf?bs)}@font-face{font-family:Bad;src:url(none.ttf?bs)}"
        "@font-face{font-family:Unused;src:url(two.ttf?bs)}</style>"
        "<p style=\"font-family:'Good Font'\">a</p><p style='font-family:Bad'>a</p>",
        later(
            "L(F.size + A());"
            "var k = 0; F.forEach(function (f, g, s) { k++; if (f !== g || s !== F) L('bad'); });"
            "L(k + ' ' + [...F].length);"
            "L(F.values().next().value === G('Good Font') || F.values().next().value.family);"
            "L(Array.from(F)[0] === Array.from(F)[0]);"
            "L(F.check('16px \"Good Font\"') + ' ' + F.check('16px Unused') + ' ' + F.check('16px None'));"
        ),
        [
            "4[B:loaded,Good Font:loaded,Bad:error,Unused:unloaded]",
            "4 4",
            "B",
            "true",
            "true false true",
            "END",
        ],
        {"/now.ttf?bs": 1, "/none.ttf?bs": 1, "/two.ttf?bs": 0},
    ),
    "order": (
        "",
        later(
            "F.add(new FontFace('S1', 'url(two.ttf?or)')); L(A());"
            "CSS('@font-face{font-family:Last;src:url(now.ttf?or1)}'); L(A());"
            "CSS('@font-face{font-family:First;src:url(now.ttf?or2)}', true); L(A());"
            "var b = G('B'); CSS('#t{color:red}'); L('same ' + (b === G('B')));"
            "var cs = new CSSStyleSheet(); cs.replaceSync('@font-face{font-family:Adopt;src:url(now.ttf?or3)}');"
            "document.adoptedStyleSheets = [cs]; L(A());"
            "document.adoptedStyleSheets = []; L(A());"
        ),
        [
            "[B:loaded,S1:unloaded]",
            "[B:loaded,Last:unloaded,S1:unloaded]",
            "[First:unloaded,B:loaded,Last:unloaded,S1:unloaded]",
            "same true",
            "[First:unloaded,B:loaded,Last:unloaded,Adopt:unloaded,S1:unloaded]",
            "[First:unloaded,B:loaded,Last:unloaded,S1:unloaded]",
            "END",
        ],
        {"/now.ttf?or1": 0, "/now.ttf?or2": 0, "/now.ttf?or3": 0, "/two.ttf?or": 0},
    ),
    "remove": (
        "",
        later(
            "var s = CSS('@font-face{font-family:F;src:url(now.ttf?rm)}#t{font-family:F,B}');"
            "var f = G('F'); L(A()); await F.ready; L(W() + A());"
            "s.remove(); L('gone ' + F.size + ' ' + F.has(f) + ' ' + S(f) + ' ' + W());"
            "document.head.appendChild(s); L('back ' + A() + ' ' + W() + ' same ' + (G('F') === f));"
            "await wait(150); L('later ' + A() + W());"
            "var g = G('F'); s.disabled = true; L('dis ' + A() + W());"
            "s.disabled = false; L('en ' + A() + W() + ' same ' + (G('F') === g));"
            "await wait(100); L(A() + W());"
            "g = G('F'); s.sheet.disabled = true; L(A());"
            "s.sheet.disabled = false; L(A() + ' same ' + (G('F') === g));"
            "s.sheet.deleteRule(0); L('del ' + A() + W());"
        ),
        [
            "[B:loaded,F:unloaded]",
            "950[B:loaded,F:loaded]",
            "gone 1 false F:loaded 400",
            "back [B:loaded,F:loaded] 950 same false",
            "later [B:loaded,F:loaded]950",
            "dis [B:loaded]400",
            "en [B:loaded,F:loaded]950 same false",
            "[B:loaded,F:loaded]950",
            "[B:loaded]",
            "[B:loaded,F:loaded] same false",
            "del [B:loaded]400",
            "END",
        ],
        {"/now.ttf?rm": 1},
    ),
    "dup-shadow": (
        "",
        later(
            "CSS('@font-face{font-family:F;src:url(now.ttf?ds)}@font-face{font-family:F;src:url(now.ttf?ds)}');"
            "L(A());"
            "var d = document.createElement('div'); document.body.appendChild(d);"
            "d.attachShadow({mode: 'open'}).innerHTML = '<style>@font-face{font-family:Sh;src:url(now.ttf?sh)}</style><span>a</span>';"
            "L('shadow ' + A());"
            "t.style.fontFamily = 'F,B'; W(); await wait(200); L(A() + W());"
        ),
        [
            "[B:loaded,F:unloaded]",
            "shadow [B:loaded,F:unloaded]",
            "[B:loaded,F:loaded]950",
            "END",
        ],
        {"/now.ttf?ds": 1},
    ),
    "api": (
        "<style>@font-face{font-family:'Good Font';src:url(now.ttf?ap1);font-weight:500 700;font-style:oblique 10deg;"
        "unicode-range:u+61-7a, U+0020;font-display:swap;ascent-override:90%;size-adjust:110%;font-stretch:condensed}"
        "@font-face{font-family:Plain;src:url(now.ttf?ap2);font-weight:bogus}"
        "@font-face{font-family:Miss;src:url(none.ttf?ap3)}</style>",
        later(
            "var f = G('Good Font');"
            "L(T(function () { return F.delete(f); }) + ' ' + F.size);"
            "L(T(function () { return F.add(f) === F; }));"
            "F.add(new FontFace('S1', 'url(two.ttf?ap)')); F.clear(); L(A());"
            "var m = document.createElement('iframe'); document.body.appendChild(m);"
            "L(T(function () { return m.contentDocument.fonts.add(f); }));"
            "L(['family','style','weight','stretch','unicodeRange','variant','featureSettings','display',"
            "'ascentOverride','descentOverride','lineGapOverride','sizeAdjust','status'].map(function (n) { return n + '=' + f[n]; }).join(';'));"
            "L(['family','style','weight','stretch','unicodeRange','variant','featureSettings','display',"
            "'ascentOverride','descentOverride','lineGapOverride','sizeAdjust'].map(function (n) { return G('Plain')[n]; }).join(';'));"
            "L(f instanceof FontFace);"
            "L(await P(G('Plain').load()));"
            "L(S(G('Plain')));"
            "L(await P(G('Plain').loaded));"
            "L(await P(F.load('16px \"Good Font\"')));"
            "L(await P(F.load('16px \"Good Font\"')));"
            "L(await P(F.load('16px Nope')));"
            "L(await P(F.load('16px Miss')));"
            "L(A());"
            "L(await P(G('Miss').loaded));"
            "var beforeCss = document.styleSheets[1].cssRules[0].cssText;"
            "f.weight = '700';"
            "L(f.weight + ' ' + (document.styleSheets[1].cssRules[0].cssText === beforeCss));"
            "document.styleSheets[1].cssRules[0].style.setProperty('font-weight', '300');"
            "L(G('Good Font').weight + ' same ' + (f === G('Good Font')) + ' ' + f.weight);"
            "G('Plain').family = 'Other'; L(A());"
        ),
        [
            "false 4",
            "true",
            "[B:loaded,Good Font:unloaded,Plain:unloaded,Miss:unloaded]",
            "[object FontFaceSet]",
            "family=Good Font;style=oblique 10deg;weight=500 700;stretch=condensed;unicodeRange=U+61-7A, U+20;"
            "variant=normal;featureSettings=normal;display=swap;ascentOverride=90%;descentOverride=normal;"
            "lineGapOverride=normal;sizeAdjust=110%;status=unloaded",
            "Plain;normal;normal;normal;U+0-10FFFF;normal;normal;auto;normal;normal;normal;100%",
            "true",
            "ok Plain",
            "Plain:loaded",
            "ok Plain",
            "ok [Good Font:loaded]",
            "ok [Good Font:loaded]",
            "ok []",
            "rej NetworkError: A network error occurred.",
            "[B:loaded,Good Font:loaded,Plain:loaded,Miss:error]",
            "rej NetworkError: A network error occurred.",
            "700 true",
            "300 same false 700",
            "[B:loaded,Good Font:unloaded,Other:loaded,Miss:error]",
            "END",
        ],
        {"/now.ttf?ap1": 1, "/now.ttf?ap2": 1, "/none.ttf?ap3": 1},
    ),
    "events": (
        "",
        later(
            "LISTEN();"
            "var s = CSS('@font-face{font-family:F;src:url(held.ttf?ev1)}@font-face{font-family:Z;src:url(none.ttf?ev2)}#t{font-family:F,Z,B}');"
            "L(A() + F.status);"
            "F.ready.then(function () { L('ready ' + W() + A() + F.status); });"
            "await wait(100); L(A() + F.status);"
            "await wait(1200); L('end' + A());"
            "var q = CSS('@font-face{font-family:Q;src:url(held.ttf?ev3)}#t{font-family:Q,B}');"
            "W(); L(A() + F.status);"
            "F.ready.then(function () { L('ready ' + W() + A() + F.status); });"
            "await wait(100); q.remove(); L('gone ' + A() + F.status + W());"
            "await wait(50); L(F.status);"
            "await wait(1100); L('end' + A() + F.status);"
        ),
        [
            "[B:loaded,F:unloaded,Z:unloaded]loaded",
            "loading [] loading",
            "[B:loaded,F:loading,Z:unloaded]loading",
            "loadingdone [F:loaded] loaded",
            "ready 950[B:loaded,F:loaded,Z:unloaded]loaded",
            "end[B:loaded,F:loaded,Z:unloaded]",
            "[B:loaded,F:loaded,Z:unloaded,Q:loading]loading",
            "loading [] loading",
            "gone [B:loaded,F:loaded,Z:unloaded]loading950",
            "loading",
            "loadingdone [] loaded",
            "ready 950[B:loaded,F:loaded,Z:unloaded]loaded",
            "end[B:loaded,F:loaded,Z:unloaded]loaded",
            "END",
        ],
        {"/held.ttf?ev1": 1, "/held.ttf?ev3": 1},
    ),
    "promise": (
        "",
        later(
            "var s = CSS('@font-face{font-family:F;src:url(held.ttf?pr1)}');"
            "var f = G('F');"
            "f.loaded.then(function (x) { L('loaded ' + (x === f)); });"
            "t.style.fontFamily = 'F,B'; W(); L(S(f));"
            "await wait(50); s.remove(); L('gone ' + S(f));"
            "await wait(1000); L(S(f));"
            "L(T(function () { F.add(f); return A(); }));"
            "L(W()); await wait(100); L(W());"
            "var s2 = CSS('@font-face{font-family:F2;src:url(now.ttf?pr2)}'), f2 = G('F2');"
            "s2.remove(); L(S(f2)); L(await P(f2.load()));"
        ),
        [
            "F:loading",
            "gone F:loading",
            "loaded true",
            "F:loaded",
            "[B:loaded,F:loaded]",
            "950",
            "950",
            "F2:unloaded",
            "ok F2",
            "END",
        ],
        {"/held.ttf?pr1": 1, "/now.ttf?pr2": 1},
    ),
    "early": (
        "<style>@font-face{font-family:F;src:url(held.ttf?ea)}#t{font-family:F,B}</style>",
        "L('parse ' + F.size + A() + F.status);"
        "LISTEN();"
        "F.load('16px F').then(function (v) { L('load ' + v.length + ' ' + W()); });"
        "L(A() + F.status);"
        "F.ready.then(function () { L('ready ' + A() + W()); });"
        "onload = function () { L('onload ' + A()); setTimeout(function () { L('END'); }, 1200); };",
        [
            "parse 2[B:unloaded,F:unloaded]loaded",
            "[B:unloaded,F:loading]loading",
            "loading [] loading",
            "onload [B:unloaded,F:loaded]",
            "load 1 950",
            "loadingdone [F:loaded] loaded",
            "ready [B:unloaded,F:loaded]950",
            "END",
        ],
        {"/held.ttf?ea": 1},
    ),
    "frame": (
        "",
        later(
            "var m = document.createElement('iframe');"
            "m.srcdoc = '<style>@font-face{font-family:F;src:url(now.ttf?fr)}</style>"
            "<span id=x style=\"font:100px F\">aaaa</span>';"
            "document.body.appendChild(m); await wait(400);"
            "var d = m.contentDocument, x = d.getElementById('x'), f = Array.from(d.fonts)[0] || {};"
            "L(d.fonts.size + S(f) + x.getBoundingClientRect().width.toFixed(0) + ' ' + "
            "(f instanceof FontFace) + ' ' + (f instanceof m.contentWindow.FontFace));"
            "d.querySelector('style').remove();"
            "L(d.fonts.size + ' ' + (x.getBoundingClientRect().width < 380));"
            "L(A());"
        ),
        [
            "1F:loaded380 false true",
            "0 true",
            "[B:loaded]",
            "END",
        ],
        {"/now.ttf?fr": 1},
    ),
    "shadow-load": (
        "",
        later(
            "var d = document.createElement('div'); document.body.appendChild(d);"
            "var r = d.attachShadow({mode: 'open'});"
            "CSS('@font-face{font-family:F;font-weight:400;src:url(now.ttf?sl1)}');"
            "var sh = document.createElement('style');"
            "sh.textContent = '@font-face{font-family:F;font-weight:700;src:url(two.ttf?sl2)}"
            "@font-face{font-family:S;src:url(none.ttf?sl3)}"
            "@font-face{font-family:T;src:url(two.ttf?sl4)}';"
            "r.appendChild(sh);"
            "L('chk ' + F.check('16px S') + ' ' + F.check('16px T') + ' ' + F.check('700 16px F'));"
            "L('lF ' + await P(F.load('700 16px F', 'a')));"
            "L('lS ' + await P(F.load('16px S', 'a')));"
            "L('lT ' + await P(F.load('16px T', 'a')));"
            "L('after ' + G('F').weight + ':' + G('F').status + ' ' + F.check('700 16px F'));"
            "CSS('@font-face{font-family:A;src:url(now.ttf?sl5)}@font-face{font-family:O;src:url(now.ttf?sl6)}');"
            "L('ord1 ' + A());"
            "var sh2 = document.createElement('style');"
            "sh2.textContent = '@font-face{font-family:A;src:url(now.ttf?sl5)}';"
            "r.appendChild(sh2);"
            "L('ord2 ' + A());"
            "L('empty ' + await P(F.load('16px A', '')) + ' ' + F.check('16px O', ''));"
        ),
        [
            "chk true true false",
            "lF ok [F:loaded]",
            "lS ok []",
            "lT ok []",
            "after 400:loaded true",
            "ord1 [B:loaded,F:loaded,A:unloaded,O:unloaded]",
            "ord2 [B:loaded,F:loaded,A:unloaded,O:unloaded]",
            "empty ok [] true",
            "END",
        ],
        {"/now.ttf?sl1": 1, "/two.ttf?sl2": 0, "/none.ttf?sl3": 0, "/two.ttf?sl4": 0, "/now.ttf?sl5": 0},
    ),
    "reenable-event": (
        "",
        later(
            "LISTEN();"
            "var s = CSS('@font-face{font-family:A;src:url(now.ttf?re1)}');"
            "await F.load('16px A', 'a'); await wait(250);"
            "var f0 = G('A');"
            "s.disabled = true; L('dis ' + F.size + ' ' + S(f0));"
            "await wait(50);"
            "s.disabled = false; var f1 = G('A'); L('en ' + A() + ' same ' + (f0 === f1));"
            "CSS('@font-face{font-family:C;src:url(held.ttf?re2)}#t{font-family:C,B}');"
            "W(); await wait(1000); L('done ' + A());"
        ),
        [
            "loading [] loading",
            "loadingdone [A:loaded] loaded",
            "dis 1 A:loaded",
            "en [B:loaded,A:loaded] same false",
            "loading [] loading",
            "loadingdone [C:loaded] loaded",
            "done [B:loaded,A:loaded,C:loaded]",
            "END",
        ],
        {"/now.ttf?re1": 1, "/held.ttf?re2": 1},
    ),
    "desc-parse": (
        "",
        later(
            "var s1 = CSS('@font-face{font-family:C;src:url(now.ttf?dp1);"
            "font-weight:400 /* m */ 700;font-style:italic;"
            "unicode-range:U+41/*A*/,U+42;font-display:swap;"
            "font-feature-settings:\"a/*b\" /* mid */ 1}');"
            "var fc = G('C');"
            "L('cm ' + fc.weight + '|' + fc.style + '|' + fc.unicodeRange + '|' + fc.display + '|' + fc.featureSettings);"
            "s1.remove();"
            "var sBase = CSS('@font-face{font-family:P;font-weight:400;src:url(base.ttf?dp3)}');"
            "var cases = ["
            "  ['paren', 'foo:(a;font-weight:700'],"
            "  ['bracket', 'foo:[a;font-weight:700'],"
            "  ['curly', 'foo:{a;font-weight:700'],"
            "  ['closed', 'foo:(a);font-weight:700'],"
            "  ['extra', 'foo:a);font-weight:700']"
            "];"
            "for (var i = 0; i < cases.length; i++) {"
            "  var st = CSS('@font-face{font-family:P;src:url(now.ttf?dp2);' + cases[i][1] + '}', true);"
            "  var fp = Array.from(F).filter(function (x) { return x.family === 'P'; })[0];"
            "  t.style.fontFamily = 'P'; t.style.fontWeight = '700'; W(); await wait(150);"
            "  L(cases[i][0] + ' ' + fp.weight + ' ' + fp.style + ' w=' + W());"
            "  st.remove();"
            "}"
            "sBase.remove();"
        ),
        [
            'cm 400 700|italic|U+41, U+42|swap|"a/*b" 1',
            "paren normal normal w=400",
            "bracket normal normal w=400",
            "curly normal normal w=400",
            "closed 700 normal w=950",
            "extra 700 normal w=950",
            "END",
        ],
        {"/now.ttf?dp2": 1},
    ),
    "stretch-edit": (
        "",
        later(
            "LISTEN();"
            "var s = CSS('@font-face{font-family:A;src:url(now.ttf?nostore=1&se=1)}#t{font-family:A,B}');"
            "await F.load('16px A', 'a'); await wait(250);"
            "var r = s.sheet.cssRules[0];"
            "var vals = ['condensed', 'expanded', 'normal'];"
            "for (var i = 0; i < vals.length; i++) {"
            "  r.style.setProperty('font-stretch', vals[i]);"
            "  W(); await wait(80);"
            "  L(vals[i] + ' ' + A() + ' ' + G('A').stretch);"
            "}"
            "CSS('@font-face{font-family:D;src:url(held.ttf?se2)}#t{font-family:D,B}');"
            "W(); await wait(1000);"
            "CSS('@font-face{font-family:A;src:url(now.ttf?nostore=1&se=1);font-stretch:ultra-expanded}');"
            "L('two ' + Array.from(F).filter(function (x) { return x.family === 'A'; }).map(function (x) { return x.stretch; }).join(','));"
        ),
        [
            "loading [] loading",
            "loadingdone [A:loaded] loaded",
            "condensed [B:loaded,A:loaded] condensed",
            "expanded [B:loaded,A:loaded] expanded",
            "normal [B:loaded,A:loaded] normal",
            "loading [] loading",
            "loadingdone [D:loaded] loaded",
            "two normal,ultra-expanded",
            "END",
        ],
        {"/now.ttf?nostore=1&se=1": 1, "/held.ttf?se2": 1},
    ),
    "detach-tamper": (
        "",
        later(
            "var m = document.createElement('iframe');"
            "m.srcdoc = '<style>@font-face{font-family:K;src:url(now.ttf?dt1)}</style><p>a</p>';"
            "document.body.appendChild(m); await wait(300);"
            "var d = m.contentDocument;"
            "d.fonts.add(new m.contentWindow.FontFace('X1', 'url(now.ttf?dt2)'));"
            "d.fonts.add(new m.contentWindow.FontFace('X2', 'url(now.ttf?dt3)'));"
            "L('before ' + d.fonts.size);"
            "var st = d.querySelector('style');"
            "m.remove();"
            "L('det ' + d.fonts.size);"
            "st.remove();"
            "L('det2 ' + d.fonts.size);"
            "var s = CSS('@font-face{font-family:M;src:url(now.ttf?dt4)}');"
            "var fm = G('M');"
            "var orig = Object.getOwnPropertyDescriptor(Map.prototype, 'size');"
            "Object.defineProperty(Map.prototype, 'size', { get: function () { return 0; }, configurable: true });"
            "s.remove();"
            "L('tamper ' + F.size + ' ' + F.has(fm));"
            "Object.defineProperty(Map.prototype, 'size', orig);"
        ),
        [
            "before 3",
            "det 2",
            "det2 2",
            "tamper 1 false",
            "END",
        ],
        {"/now.ttf?dt1": 0, "/now.ttf?dt4": 0},
    ),
    "cross-doc-add": (
        "",
        later(
            "var m = document.createElement('iframe');"
            "m.srcdoc = '<p id=p style=\"font-size:100px\">aaaa</p>';"
            "document.body.appendChild(m); await wait(200);"
            "var g = m.contentDocument, dEv = [], gEv = [];"
            "['loading', 'loadingdone', 'loadingerror'].forEach(function (n) {"
            "  F.addEventListener(n, function (e) { dEv.push(e.type + ':' + Array.prototype.map.call(e.fontfaces, S).join(',')); });"
            "  g.fonts.addEventListener(n, function (e) { gEv.push(e.type + ':' + Array.prototype.map.call(e.fontfaces, S).join(',')); });"
            "});"
            "CSS('@font-face{font-family:A;src:url(held.ttf?cd1)}@font-face{font-family:C;src:url(now.ttf?cd2)}');"
            "var a = G('A'), c = G('C');"
            "g.fonts.add(c); L('added ' + g.fonts.size);"
            "a.load(); L('a ' + a.status);"
            "g.fonts.add(a); L('g ' + g.fonts.status + ' ' + g.fonts.size);"
            "g.fonts.ready.then(function () { gEv.push('ready:' + a.status + ':' + g.fonts.status); });"
            "await wait(1100);"
            "L('dEv ' + dEv.join('|'));"
            "L('gEv ' + gEv.join('|'));"
            "L('afterA ' + g.fonts.status + ' ' + a.status);"
            "g.getElementById('p').style.fontFamily = 'C';"
            "g.getElementById('p').getBoundingClientRect();"
            "await wait(400);"
            "L('afterC ' + c.status + ' ' + F.check('16px C') + ' ' + g.fonts.check('16px C'));"
            "L('del ' + g.fonts.delete(a) + ' ' + g.fonts.delete(c) + ' ' + g.fonts.size);"
        ),
        [
            "added 1",
            "a loading",
            "g loading 2",
            "dEv loading:|loadingdone:A:loaded",
            "gEv loading:|loadingdone:A:loaded|ready:loaded:loaded",
            "afterA loaded loaded",
            "afterC loaded true true",
            "del true true 0",
            "END",
        ],
        {"/held.ttf?cd1": 1, "/now.ttf?cd2": 1},
    ),
    "cross-doc-counted": (
        "",
        later(
            "var m1 = document.createElement('iframe'); m1.srcdoc = '<p>1</p>'; document.body.appendChild(m1);"
            "var m2 = document.createElement('iframe');"
            "m2.srcdoc = '<style>@font-face{font-family:D2;src:url(held.ttf?cc2)}</style><p>2</p>';"
            "document.body.appendChild(m2);"
            "var m3 = document.createElement('iframe'); m3.srcdoc = '<p>3</p>'; document.body.appendChild(m3);"
            "var m4 = document.createElement('iframe'); m4.srcdoc = '<p>4</p>'; document.body.appendChild(m4);"
            "var m5 = document.createElement('iframe'); m5.srcdoc = '<p>5</p>'; document.body.appendChild(m5);"
            "await wait(250);"
            "CSS('@font-face{font-family:D1;src:url(held.ttf?cc1)}');"
            "var f1 = G('D1'); f1.load(); m1.contentDocument.fonts.add(f1);"
            "var st1 = m1.contentDocument.fonts.status;"
            "m1.contentDocument.fonts.delete(f1);"
            "await m1.contentDocument.fonts.ready;"
            "L('del ' + st1 + ' ' + m1.contentDocument.fonts.status);"
            "await F.ready;"
            "var f2 = Array.from(m2.contentDocument.fonts)[0];"
            "f2.load(); F.add(f2); var st2 = F.status;"
            "m2.remove(); await F.ready;"
            "L('det-src ' + st2 + ' ' + F.status + ' ' + f2.status);"
            "CSS('@font-face{font-family:D3;src:url(held.ttf?cc3)}');"
            "var f3 = G('D3'); f3.load(); var g3 = m3.contentDocument; g3.fonts.add(f3);"
            "var st3 = g3.fonts.status; m3.remove();"
            "await F.ready; await g3.fonts.ready;"
            "L('det-dst ' + st3 + ' ' + g3.fonts.status + ' ' + f3.status);"
            "CSS('@font-face{font-family:D4;src:url(held-none.ttf?cc4)}');"
            "var f4 = G('D4'); f4.load(); var g4 = m4.contentDocument; g4.fonts.add(f4);"
            "var st4 = g4.fonts.status; var err4 = 0;"
            "g4.fonts.addEventListener('loadingerror', function (e) { err4 = e.fontfaces.length; });"
            "await g4.fonts.ready; await F.ready;"
            "L('fail ' + st4 + ' ' + g4.fonts.status + ' ' + f4.status + ' ' + err4);"
            "var s5 = CSS('@font-face{font-family:D5;src:url(held.ttf?cc5)}');"
            "var f5 = G('D5'); f5.load(); var g5 = m5.contentDocument; g5.fonts.add(f5);"
            "var st5 = g5.fonts.status; s5.remove();"
            "await g5.fonts.ready; await F.ready;"
            "L('disc ' + st5 + ' ' + g5.fonts.status + ' ' + f5.status);"
        ),
        [
            "del loading loaded",
            "det-src loading loaded loaded",
            "det-dst loading loaded loaded",
            "fail loading loaded error 1",
            "disc loading loaded loaded",
            "END",
        ],
        {"/held.ttf?cc1": 1, "/held.ttf?cc3": 1, "/held-none.ttf?cc4": 1},
    ),
}

for name, (extra, js, _want, _reqs) in PAGES.items():
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(HEAD.replace("CSSX", extra) + js + "\n</script></body>")

req_lock = threading.Lock()
req_log = []

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def end_headers(self):
        if "nostore=1" in self.path:
            self.send_header("Cache-Control", "no-store")
        else:
            self.send_header("Cache-Control", "max-age=60")
        super().end_headers()

    def do_GET(self):
        with req_lock:
            req_log.append(self.path)
        if self.path.startswith("/held.ttf") or self.path.startswith("/held-none.ttf"):
            time.sleep(0.6)
        try:
            super().do_GET()
        except Exception:
            pass

class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = QuietServer(("127.0.0.1", 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()

def check(case):
    name, mode = case
    _extra, _js, want, want_reqs = PAGES[name]
    url = "http://127.0.0.1:%d/%s.html" % (server.server_address[1], name)
    with req_lock:
        start_idx = len(req_log)
    cmd = [browser, "--run", mode, "--width=1000", "--height=200"]
    if default_font:
        cmd.append("--font=" + default_font)
    cmd.append(url)
    result = subprocess.run(
        cmd,
        cwd=work, capture_output=True, text=True, errors="replace", timeout=90
    )
    with req_lock:
        seen = req_log[start_idx:]
    all_lines = (result.stdout + result.stderr).splitlines()
    got = [line[1:] for line in all_lines if line.startswith("@")]
    bad = []
    if result.returncode != 0:
        bad.append("exit %d" % result.returncode)
    if name == "early":
        # onload may fire before or after load/loadingdone/ready depending on timing,
        # but load, loadingdone and ready stay ordered and all expected lines appear.
        if got != want:
            early_no_onload = [l for l in got if not l.startswith("onload ")]
            want_no_onload = [l for l in want if not l.startswith("onload ")]
            onload_lines = [l for l in got if l.startswith("onload ")]
            if early_no_onload != want_no_onload or len(onload_lines) != 1 or onload_lines[0] not in ("onload [B:unloaded,F:loaded]", "onload [B:unloaded,F:loading]"):
                bad.append("got=%r want=%r" % (got, want))
    elif got != want:
        bad.append("got=%r want=%r" % (got, want))
    for path, count in want_reqs.items():
        actual = sum(1 for p in seen if p == path)
        if actual != count:
            bad.append("req %s=%d want %d" % (path, actual, count))
    return "%s, %s" % (name, mode), bad

cases = [(name, mode) for name in PAGES for mode in ("--async", "--threads")]
failed = 0
for case in cases:
    label, bad = check(case)
    print("%s %s %s" % ("FAIL" if bad else "ok  ", label, "; ".join(bad)))
    failed += 1 if bad else 0
print("%d of %d failed" % (failed, len(cases)))
server.shutdown()
server.server_close()
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-face-set-host-test: PASS"
	exit 0
fi
echo "browser-font-face-set-host-test: FAIL"
exit 1
