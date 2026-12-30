#!/bin/sh
# Checks on the Linux host the @font-face local() sources: a full name or a
# PostScript name of one of the bundled fonts (any ASCII case) gives that font,
# with no request for a url() after it, and also under a font-src that refuses
# everything; a name no bundled font has is passed by for the next source, and
# a rule with nothing to fetch (such a local() alone, or an empty url()) is a
# face of document.fonts that fails to load, while the page's text is drawn by
# the next family; an src the rule does not take still gives no face.
#   --run --async and --run --threads
# Last line: browser-font-face-local-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-local-host-test.sh [WORK_DIR]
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
work=${1:-$root/build/tmp/browser-font-face-local}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-face-local-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" "$font" <<'PY'
import functools, http.server, os, subprocess, sys, threading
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

# W is the width of the span (or #t), A document.fonts as family:status.
HEAD = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<style>@font-face{font-family:G;src:url(base.ttf)}'
    'span{font-size:100px;white-space:nowrap}</style>'
    'CSSX<script>'
    'function L(x) { console.log("@" + x); }\n'
    'function E(id) { return document.getElementById(id); }\n'
    'function W(id) { return E(id).getBoundingClientRect().width.toFixed(0); }\n'
    'function A() { return "[" + Array.from(document.fonts, function (f) { return f.family + ":" + f.status; }).join(",") + "]"; }\n'
    'function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n'
    'function P(p) { return p.then(function (v) { return "ok " + (v.length === undefined ? v.family : v.length); }, '
    'function (e) { return "rej " + e.name + " " + (e instanceof DOMException); }); }\n'
    '</script><body><span id="t" style="font-family:G">aaaaaaaaaa</span>BODY<script>\n'
)

def later(js):
    return "onload = async function () { await wait(300); try { %s } catch (e) { L('THROW ' + e); } L('END'); };" % js

def face(family, src, more=""):
    return "@font-face{font-family:%s;src:%s%s}" % (family, src, more)

# The rules that give a face without a source, and those that give none.
LISTED = "<style>" + "".join([
    face("L1", 'local("No Such Font")'),
    face("L2", 'local(No Such), local("None Too")'),
    face("E1", "url()"),
    face("E2", 'url("  ")'),
    face("N1", "local()"),
    face("N2", "local(12px)"),
    face("N3", 'local("a" b)'),
    face("N4", 'local("a") format("woff2")'),
    "@font-face{font-family:N5}",
    face("N6", "foo"),
    face("N7", "foo(x)"),
    face("N8", 'url(x.eot) format("embedded-opentype")'),
    face("Two", 'local("x")', ";font-weight:400"),
    face("Two", 'local("x")', ";font-weight:700"),
]) + "</style>"

# Each case: (extra_head, body, script_js, expected_lines, expected_requests)
# The bundled fonts by their names: each span's width is its face's (400 is G's, the next family).
NAMED = "<style>" + "".join([
    face("Full", 'local("Noto Sans Regular")'),
    face("Post", 'local(NotoSans-Regular)'),
    face("Case", 'local("NOTO sans regular")'),
    face("Words", 'local(JetBrains Mono Regular)'),
    face("Family", 'local("Noto Sans")'),
    face("Generic", 'local("sans-serif")'),
    face("Next", 'local("No Such"), url(now.ttf?n1)'),
    face("First", 'local("Noto Sans Regular"), url(now.ttf?n2)'),
    face("Many", 'local(a), local(b), local(c), url(x.woff2) format("woff3"), local(NotoSans-Regular), url(now.ttf?n3)'),
]) + "</style>"

SPANS = ("full", "post", "case", "words", "family", "generic", "next", "first", "many")

PAGES = {
    "named": (NAMED,
              "".join('<br><span id="%s" style="font-family:%s,G">aaaaaaaaaa</span>' % (i, i.capitalize()) for i in SPANS),
              later("await document.fonts.ready; await wait(200); "
                    "L(%s.map(W).join(' ')); L(A());"
                    "L(await P(document.fonts.load('20px Family')));" % list(SPANS)),
              ["561 561 561 600 400 400 950 561 561",
               "[G:loaded,Full:loaded,Post:loaded,Case:loaded,Words:loaded,Family:unloaded,Generic:unloaded,Next:loaded,First:loaded,Many:loaded]",
               "rej NetworkError true", "END"],
              {"/now.ttf?n1": 1, "/now.ttf?n2": 0, "/now.ttf?n3": 0}),
    "script": ("", "",
               later("L(await P(new FontFace('Z', \"local('Noto Sans Regular')\").load()));"
                     "L(await P(new FontFace('Y', \"local('No Such')\").load()));"
                     "var v = new FontFace('V', \"local('No Such'), url(now.ttf?s1)\"); L(await P(v.load()));"),
               ["ok Z", "rej NetworkError true", "ok V", "END"], {"/now.ttf?s1": 1}),
    "policy": ('<meta http-equiv="Content-Security-Policy" content="font-src \'none\'">' +
               "<style>" + face("Full", 'local("Noto Sans Regular")') + "</style>",
               '<br><span id="full" style="font-family:Full,serif">aaaaaaaaaa</span>',
               later("await document.fonts.ready; await wait(200); L(W('full'));"),
               ["561", "END"], {"/base.ttf": 0}),
    "listed": (LISTED, "", later("L(A()); await wait(200); L(A());"),
               ["[G:loaded,L1:unloaded,L2:unloaded,E1:unloaded,E2:unloaded,Two:unloaded,Two:unloaded]"] * 2 + ["END"], {}),
    "used": ("<style>" + face("Six", 'local("x"), url(now.ttf?c6)') +
             "@font-face{font-family:Seven;src:url(now.ttf?c7);src:local(x)}</style>",
             '<br><span id="six" style="font-family:Six,G">aaaaaaaaaa</span><br><span id="seven" style="font-family:Seven,G">aaaaaaaaaa</span>',
             later("W('six'); await document.fonts.ready; await wait(200); L(W('six') + ' ' + W('seven') + A());"),
             ["950 400[G:loaded,Six:loaded,Seven:unloaded]", "END"], {"/now.ttf?c6": 1, "/now.ttf?c7": 0}),
    "load": ("<style>" + face("L", 'local("No Such Font")') + face("M", 'local("No Such Font")', ";font-weight:700") +
             "#l{font:20px L,serif}#s{font:20px serif}</style>",
             '<br><span id="l">aaaaaaaaaa</span><br><span id="s">aaaaaaaaaa</span>',
             later("L('same ' + (W('l') === W('s')) + ' ' + document.fonts.check('20px L'));"
                   "var f = Array.from(document.fonts).filter(function (g) { return g.family === 'L'; })[0];"
                   "L(await P(f.load()) + ' ' + f.status);"
                   "L(await P(document.fonts.load('700 20px M')));"
                   "L('same ' + (W('l') === W('s')));"),
             ["same true false", "rej NetworkError true error", "rej NetworkError true", "same true", "END"], {}),
    "ready": ("<style>" + face("L", 'local("No Such Font")') + "#l{font:20px L,serif}</style>",
              '<br><span id="l">aaaaaaaaaa</span>',
              "onload = async function () { await document.fonts.ready; L('ready ' + document.fonts.status); L('END'); };",
              ["ready loaded", "END"], {}),
}

for name, (extra, body, js, _want, _reqs) in PAGES.items():
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(HEAD.replace("CSSX", extra).replace("BODY", body) + js + "\n</script></body>")

req_lock = threading.Lock()
req_log = []

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "max-age=60")
        super().end_headers()

    def do_GET(self):
        with req_lock:
            req_log.append(self.path)
        try:
            super().do_GET()
        except Exception:
            pass

class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

def check(case):
    name, mode = case
    _extra, _body, _js, want, want_reqs = PAGES[name]
    # A server of its own, so a request is the case's alone.
    server = QuietServer(("127.0.0.1", 0), functools.partial(Handler, directory=work))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_address[1]
    url = "http://127.0.0.1:%d/%s.html" % (port, name)
    with req_lock:
        start_idx = len(req_log)
    cmd = [browser, "--run", mode, "--width=1000", "--height=400"]
    if default_font:
        cmd.append("--font=" + default_font)
    cmd.append(url)
    result = subprocess.run(cmd, cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    server.shutdown()
    server.server_close()
    with req_lock:
        seen = req_log[start_idx:]
    got = [line[1:] for line in (result.stdout + result.stderr).splitlines() if line.startswith("@")]
    bad = []
    if result.returncode != 0:
        bad.append("exit %d" % result.returncode)
    if got != want:
        bad.append("got=%r want=%r" % (got, want))
    for path, count in want_reqs.items():
        actual = sum(1 for p in seen if p == path)
        if actual != count:
            bad.append("req %s=%d want %d" % (path, actual, count))
    return "%s, %s" % (name, mode), bad

# The request log is shared, so the cases run one at a time.
cases = [(name, mode) for name in PAGES for mode in ("--async", "--threads")]
failed = 0
for case in cases:
    label, bad = check(case)
    print("%s %s %s" % ("FAIL" if bad else "ok  ", label, "; ".join(bad)))
    failed += 1 if bad else 0
print("%d of %d failed" % (failed, len(cases)))
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-face-local-host-test: PASS"
	exit 0
fi
echo "browser-font-face-local-host-test: FAIL"
exit 1
