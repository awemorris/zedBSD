#!/bin/sh
# Checks on the Linux host that removing, disabling, deleting, rewriting, or
# reordering @font-face style sheets updates layout and text rendering without
# re-fetching already loaded fonts, in main documents, iframes, and shadow
# trees, and that script-added FontFace entries win over later sheet rules.
#   --run --async and --run --threads
# Last line: browser-font-face-remove-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-remove-host-test.sh [WORK_DIR]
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
work=${1:-$root/build/tmp/browser-font-face-remove}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-face-remove-host-test: FAIL (build)"; exit 1; }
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
    builder.setupCharacterMap({32: "space", 97: "a", 0x430: "a"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": pen.glyph()})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "a": (advance, 20)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Face", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

font("base.ttf", 400)
font("now.ttf", 950)
font("two.ttf", 700)
font("held.ttf", 950)

with open(os.path.join(work, "f.css"), "w") as out:
    out.write("@font-face{font-family:F;src:url(now.ttf?link)}")

HEAD = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<style id="base">@font-face{font-family:B;src:url(base.ttf)}'
    '#t{font-size:100px;white-space:nowrap;font-family:B}</style>'
    'CSSX<script>'
    'function L(x) { console.log("@" + x); }\n'
    'function W() { return document.getElementById("t").getBoundingClientRect().width.toFixed(0); }\n'
    'function CSS(c, first) { var s = document.createElement("style"); s.textContent = c; '
    'if (first) document.head.insertBefore(s, document.head.firstChild); else document.head.appendChild(s); return s; }\n'
    'function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n'
    '</script><body><span id="t">aaaaaaaaaa</span><script>var t = document.getElementById("t");\n'
)

def later(js):
    return "onload = async function () { await wait(300); try { %s } catch (e) { L('THROW ' + e); } L('END'); };" % js

# Each case: (html_body_js, extra_head, expected_lines, expected_font_requests)
PAGES = {
    "style-cycle": (
        later(
            "t.style.fontFamily = 'F,B';"
            "var s = CSS('@font-face{font-family:F;src:url(now.ttf?sc)}');"
            "W(); await wait(250); L('init ' + W());"
            "s.remove(); L('rm ' + W());"
            "document.head.appendChild(s); L('back ' + W());"
            "s.disabled = true; L('dis ' + W());"
            "s.disabled = false; L('en ' + W());"
            "s.sheet.disabled = true; L('sdis ' + W());"
            "s.sheet.disabled = false; L('sen ' + W());"
            "s.sheet.deleteRule(0); L('del ' + W());"
            "s.sheet.insertRule('@font-face{font-family:F;src:url(now.ttf?sc)}', 0); await wait(150); L('ins ' + W());"
        ),
        "",
        ["init 950", "rm 400", "back 950", "dis 400", "en 950", "sdis 400", "sen 950", "del 400", "ins 950", "END"],
        {"/now.ttf?sc": 1},
    ),
    "link-cycle": (
        later(
            "t.style.fontFamily = 'F,B';"
            "var l = document.createElement('link'); l.rel = 'stylesheet'; l.href = 'f.css';"
            "document.head.appendChild(l); await wait(350); L('init ' + W());"
            "l.disabled = true; L('dis ' + W());"
            "l.disabled = false; await wait(100); L('en ' + W());"
            "l.sheet.disabled = true; L('sdis ' + W());"
            "l.sheet.disabled = false; await wait(100); L('sen ' + W());"
            "l.remove(); L('rm ' + W());"
            "document.head.appendChild(l); await wait(250); L('back ' + W());"
        ),
        "",
        ["init 950", "dis 400", "en 950", "sdis 400", "sen 950", "rm 400", "back 950", "END"],
        {"/now.ttf?link": 1},
    ),
    "adopted-cycle": (
        later(
            "t.style.fontFamily = 'F,B';"
            "var cs = new CSSStyleSheet(); cs.replaceSync('@font-face{font-family:F;src:url(now.ttf?ad)}');"
            "document.adoptedStyleSheets = [cs]; W(); await wait(250); L('init ' + W());"
            "document.adoptedStyleSheets = []; L('gone ' + W());"
            "document.adoptedStyleSheets = [cs]; await wait(150); L('back ' + W());"
        ),
        "",
        ["init 950", "gone 400", "back 950", "END"],
        {"/now.ttf?ad": 1},
    ),
    "rewrite-src": (
        later(
            "var s = CSS('@font-face{font-family:F;src:url(now.ttf?rw)}'); CSS('#t{font-family:F,B}');"
            "W(); await wait(250); L('now1 ' + W());"
            "s.textContent = '@font-face{font-family:F;src:url(two.ttf?rw)}'; W(); await wait(250); L('two1 ' + W());"
            "s.textContent = '@font-face{font-family:F;src:url(now.ttf?rw)}'; W(); await wait(250); L('now2 ' + W());"
            "s.textContent = '@font-face{font-family:F;src:url(none.ttf?rw)}'; W(); await wait(250); L('miss ' + W());"
            "s.textContent = '@font-face{font-family:F;src:url(now.ttf?rw)}'; W(); await wait(250); L('now3 ' + W());"
            "s.sheet.cssRules[0].style.setProperty('src', 'url(two.ttf?rw)'); W(); await wait(250); L('prop ' + W());"
        ),
        "",
        ["now1 950", "two1 700", "now2 950", "miss 400", "now3 950", "prop 700", "END"],
        {"/now.ttf?rw": 1, "/two.ttf?rw": 1, "/none.ttf?rw": 1},
    ),
    "cascade-order": (
        later(
            "var s1 = CSS('@font-face{font-family:F;src:url(now.ttf?co)}');"
            "var s2 = CSS('@font-face{font-family:F;src:url(two.ttf?co)}');"
            "t.style.fontFamily = 'F,B'; W(); await wait(250); L('init ' + W());"
            "s2.remove(); W(); await wait(250); L('no2 ' + W());"
            "document.head.insertBefore(s2, s1); W(); await wait(250); L('before ' + W());"
            "document.head.appendChild(s2); W(); await wait(250); L('after ' + W());"
        ),
        "",
        ["init 700", "no2 950", "before 950", "after 700", "END"],
        {"/now.ttf?co": 1, "/two.ttf?co": 1},
    ),
    "duplicate-sheets": (
        later(
            "var s1 = CSS('@font-face{font-family:F;src:url(now.ttf?dp)}');"
            "var s2 = CSS('@font-face{font-family:F;src:url(now.ttf?dp)}');"
            "t.style.fontFamily = 'F,B'; W(); await wait(250); L('init ' + W());"
            "s2.remove(); L('rm1 ' + W());"
            "s1.remove(); L('rm2 ' + W());"
            "document.head.appendChild(s1); L('back ' + W());"
        ),
        "",
        ["init 950", "rm1 950", "rm2 400", "back 950", "END"],
        {"/now.ttf?dp": 1},
    ),
    "remove-inflight": (
        "var b0 = document.createElement('span'); b0.style.fontFamily = 'B'; b0.textContent = 'a'; document.body.appendChild(b0);"
        "var s = document.getElementById('hf');"
        "var readyDone = false, loaded = false;"
        "document.fonts.ready.then(function () { readyDone = true; L('ready ' + W()); });"
        "window.addEventListener('load', function () { loaded = true; L('load ' + W()); });"
        "setTimeout(function () {"
        "  s.remove(); L('removed ' + W());"
        "  setTimeout(async function () {"
        "    L('flags ' + readyDone + ' ' + loaded + ' ' + W());"
        "    document.head.appendChild(s); await wait(150); L('back ' + W());"
        "    L('END');"
        "  }, 1100);"
        "}, 150);",
        "<style id=\"hf\">@font-face{font-family:F;src:url(held.ttf?inf)}</style><style>#t{font-family:F,B}</style>",
        ["removed 400", "ready 400", "load 400", "flags true true 400", "back 950", "END"],
        {"/held.ttf?inf": 1},
    ),
    "iframe-rules": (
        later(
            "var m = document.createElement('iframe');"
            "m.srcdoc = '<style id=\"fb\">@font-face{font-family:B;src:url(base.ttf)}</style>'"
            " + '<style id=\"fs\">@font-face{font-family:F;src:url(now.ttf?fr)}</style>'"
            " + '<span style=\"font-family:B\">a</span>'"
            " + '<span id=\"x\" style=\"font-size:100px;white-space:nowrap;font-family:F,B\">aaaaaaaaaa</span>';"
            "document.body.appendChild(m); await wait(400);"
            "var d = m.contentDocument, x = d.getElementById('x'), s = d.getElementById('fs');"
            "function X() { return x.getBoundingClientRect().width.toFixed(0); }"
            "L('init ' + X());"
            "s.remove(); L('rm ' + X());"
            "d.head.appendChild(s); await wait(150); L('back ' + X());"
            "s.disabled = true; L('dis ' + X());"
            "s.disabled = false; await wait(150); L('en ' + X());"
            "s.sheet.deleteRule(0); L('del ' + X());"
            "s.sheet.insertRule('@font-face{font-family:F;src:url(two.ttf?fr)}', 0); X(); await wait(250); L('ins ' + X());"
        ),
        "",
        ["init 950", "rm 400", "back 950", "dis 400", "en 950", "del 400", "ins 700", "END"],
        {"/now.ttf?fr": 1, "/two.ttf?fr": 1},
    ),
    "shadow-remove": (
        later(
            "var host = document.createElement('div'); document.body.appendChild(host);"
            "var sr = host.attachShadow({mode: 'open'});"
            "sr.innerHTML = '<style>@font-face{font-family:B;src:url(base.ttf)}</style>'"
            " + '<style id=\"ss\">@font-face{font-family:F;src:url(now.ttf?sh)}</style>'"
            " + '<span id=\"st\" style=\"font-size:100px;white-space:nowrap;font-family:F,B\">aaaaaaaaaa</span>';"
            "var st = sr.getElementById('st'), ss = sr.getElementById('ss');"
            "function SW() { return st.getBoundingClientRect().width.toFixed(0); }"
            "SW(); await wait(300); L('init ' + SW());"
            "ss.remove(); L('rm ' + SW());"
            "sr.appendChild(ss); await wait(150); L('back ' + SW());"
        ),
        "",
        ["init 950", "rm 400", "back 950", "END"],
        {"/now.ttf?sh": 1},
    ),
    "unrelated-style": (
        later(
            "CSS('@font-face{font-family:F;src:url(now.ttf?un)}#t{font-family:F,B}');"
            "W(); await wait(250); L('init ' + W());"
            "CSS('.other{color:green}'); L('after1 ' + W());"
            "CSS('.another{background:yellow}'); L('after2 ' + W());"
        ),
        "",
        ["init 950", "after1 950", "after2 950", "END"],
        {"/now.ttf?un": 1},
    ),
    "script-wins": (
        later(
            "document.fonts.add(new FontFace('F', 'url(now.ttf?sw)'));"
            "t.style.fontFamily = 'F,B'; W(); await wait(300); L('script ' + W());"
            "CSS('@font-face{font-family:F;src:url(two.ttf?sw)}');"
            "W(); await wait(300); L('after ' + W());"
        ),
        "",
        ["script 950", "after 950", "END"],
        {"/now.ttf?sw": 1},
    ),
    "range-weight-restore": (
        later(
            "document.body.appendChild(document.createElement('p')).textContent = 'zz';"
            "t.style.fontFamily = 'F,B'; t.style.fontWeight = '700';"
            "W(); await wait(200); L('init ' + W());"
            "var s = CSS('@font-face{font-family:F;font-weight:700;src:url(two.ttf?rwr);unicode-range:U+400-4FF}');"
            "W(); await wait(200); L('add ' + W());"
            "s.remove(); L('rm ' + W());"
            "await wait(100); document.head.appendChild(s); L('back ' + W());"
            "await wait(300); L('later ' + W());"
        ),
        "<style>@font-face{font-family:F;font-weight:400;src:url(now.ttf?rwr)}</style>",
        ["init 950", "add 400", "rm 950", "back 400", "later 400", "END"],
        {"/now.ttf?rwr": 1, "/two.ttf?rwr": 0},
    ),
    "failure-events": (
        later(
            "var n = []; ['loading', 'loadingdone', 'loadingerror'].forEach(function (e) {"
            " document.fonts.addEventListener(e, function () { n.push(e); }); });"
            "t.style.fontFamily = 'F,B';"
            "function told(s) { L(s + ' ' + n.join(' ')); n = []; }"
            "var s = CSS('@font-face{font-family:F;src:url(none.ttf?fe1)}'); W(); await wait(250); told('first');"
            "s.textContent = '@font-face{font-family:F;src:url(none.ttf?fe2)}'; W(); await wait(250); told('rewritten');"
            "s.remove(); W(); await wait(100); told('removed');"
            "document.head.appendChild(s); W(); await wait(250); told('back');"
        ),
        "",
        ["first loading loadingdone loadingerror", "rewritten loading loadingdone loadingerror", "removed ",
         "back loading loadingdone loadingerror", "END"],
        {"/none.ttf?fe1": 1, "/none.ttf?fe2": 2},
    ),
    "load-after-add": (
        later(
            "document.body.appendChild(document.createElement('p')).textContent = 'zz';"
            "t.style.fontFamily = 'F,B'; t.style.fontWeight = '700';"
            "W(); await wait(200); L('init ' + W());"
            "CSS('@font-face{font-family:F;font-weight:700;src:url(two.ttf?laa);unicode-range:U+400-4FF}');"
            "document.fonts.load('700 16px F', '\\u0430');"
            "L('sync ' + W());"
            "await wait(300); L('later ' + W());"
        ),
        "<style>@font-face{font-family:F;font-weight:400;src:url(now.ttf?laa)}</style>",
        ["init 950", "sync 400", "later 400", "END"],
        {"/now.ttf?laa": 1, "/two.ttf?laa": 1},
    ),
}

for name, (js, extra, _want, _reqs) in PAGES.items():
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(HEAD.replace("CSSX", extra) + js + "\n</script></body>")

req_lock = threading.Lock()
req_log = []

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        with req_lock:
            req_log.append(self.path)
        if self.path.startswith("/held.ttf"):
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
    _js, _extra, want, want_reqs = PAGES[name]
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
    for line in all_lines:
        if not line.startswith("@") and "mismatch" in line.lower():
            bad.append(line[:120])
            break
    if name == "remove-inflight":
        # ready and load may fire in either order once the in-flight font finishes.
        expected_set = {"ready 400", "load 400"}
        if len(got) != 6 or got[0] != "removed 400" or set(got[1:3]) != expected_set or got[3:] != ["flags true true 400", "back 950", "END"]:
            bad.append("got=%r" % (got,))
    elif got != want:
        bad.append("got=%r want=%r" % (got, want))
    for path, count in want_reqs.items():
        actual = sum(1 for p in seen if p == path)
        if actual != count:
            bad.append("req %s=%d want %d" % (path, actual, count))
    return "%s, %s" % (name, mode), bad

# Run sequentially per case so per-case request counts stay isolated.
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
	echo "browser-font-face-remove-host-test: PASS"
	exit 0
fi
echo "browser-font-face-remove-host-test: FAIL"
exit 1
