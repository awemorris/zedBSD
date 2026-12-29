#!/bin/sh
# Checks on the Linux host that only the @font-face rules of the document
# tree's sheets whose media hold are used and listed in document.fonts: rules
# under @media and <style media>, shadow trees' sheets, a frame whose size
# changes and a page shown at another resolution.  A face not used is not
# fetched.
#   --run --async and --run --threads
# Last line: browser-font-face-media-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-media-host-test.sh [WORK_DIR]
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
work=${1:-$root/build/tmp/browser-font-face-media}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-face-media-host-test: FAIL (build)"; exit 1; }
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

# W is the width of ten letters in the span #t (or the one given), N the families document.fonts lists.
HEAD = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<style>@font-face{font-family:B;src:url(base.ttf)}'
    '#t{font-size:100px;white-space:nowrap;font-family:F,B}</style>'
    'CSSX<script>'
    'function L(x) { console.log("@" + x); }\n'
    'function W(e) { return (e || document.getElementById("t")).getBoundingClientRect().width.toFixed(0); }\n'
    'function N(d) { return "[" + Array.from((d || document).fonts, function (f) { return f.family; }).join(",") + "]"; }\n'
    'function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n'
    'function SHADOW(css) { var d = document.createElement("div"); document.body.appendChild(d); '
    'var r = d.attachShadow({mode: "open"}); r.innerHTML = css + "<span id=s>aaaaaaaaaa</span>"; return r; }\n'
    'var SPAN = "<style>#s{font-size:100px;white-space:nowrap;font-family:F,B}</style>";\n'
    '</script><body><span id="t">aaaaaaaaaa</span><script>\n'
)

def later(js):
    return "onload = async function () { await wait(300); try { %s } catch (e) { L('THROW ' + e); } L('END'); };" % js

def face(query, tag):
    return "@font-face{font-family:F;src:url(now.ttf?%s)}" % tag if query is None else \
        "@media %s{@font-face{font-family:F;src:url(now.ttf?%s)}}" % (query, tag)

PLAIN = later("L(W() + N()); await wait(200); L(W() + N());")

def shown(line):
    return [line, line, "END"]

# Each case: (extra_head, script_js, options, expected_lines (or a tuple of the first and last lines), expected_requests)
PAGES = {
    "print": ("<style>%s</style>" % face("print", "c1"), PLAIN, ["--width=900"],
              shown("400[B]"), {"/now.ttf?c1": 0}),
    "screen": ("<style>%s</style>" % face("screen", "c2"), PLAIN, ["--width=900"],
               shown("950[B,F]"), {"/now.ttf?c2": 1}),
    "wide": ("<style>%s</style>" % face("(min-width:700px)", "c3"), PLAIN, ["--width=900"],
             shown("950[B,F]"), {"/now.ttf?c3": 1}),
    "narrow": ("<style>%s</style>" % face("(min-width:700px)", "c3"), PLAIN, ["--width=600"],
               shown("400[B]"), {"/now.ttf?c3": 0}),
    "style-print": ("<style media=print>%s</style>" % face(None, "c4"), PLAIN, ["--width=900"],
                    shown("400[B]"), {"/now.ttf?c4": 0}),
    "style-wide": ('<style media="(min-width:700px)">%s</style>' % face(None, "c5"), PLAIN, ["--width=900"],
                   shown("950[B,F]"), {"/now.ttf?c5": 1}),
    "style-narrow": ('<style media="(min-width:700px)">%s</style>' % face(None, "c5"), PLAIN, ["--width=600"],
                     shown("400[B]"), {"/now.ttf?c5": 0}),
    "nested": ("<style>@media screen{%s}</style>" % face("print", "c6"), PLAIN, ["--width=900"],
               shown("400[B]"), {"/now.ttf?c6": 0}),
    "shadow": ("", later(
        "var r = SHADOW('<style>%s</style>' + SPAN);"
        "L(W(r.getElementById('s')) + N()); await wait(200); L(W(r.getElementById('s')) + N());" % face(None, "c7")),
        ["--width=900"], shown("400[B]"), {"/now.ttf?c7": 0}),
    "shadow-adopted": ("", later(
        "var r = SHADOW(SPAN); var cs = new CSSStyleSheet(); cs.replaceSync('%s'); r.adoptedStyleSheets = [cs];"
        "L(W(r.getElementById('s')) + N()); await wait(200); L(W(r.getElementById('s')) + N());" % face(None, "c8")),
        ["--width=900"], shown("400[B]"), {"/now.ttf?c8": 0}),
    "shadow-uses": ("<style>%s</style>" % face(None, "c9"), later(
        "var r = SHADOW(SPAN); W(r.getElementById('s')); await wait(200);"
        "L(W(r.getElementById('s')) + N()); await wait(200); L(W(r.getElementById('s')) + N());"),
        ["--width=900"], shown("950[B,F]"), {"/now.ttf?c9": 1}),
    "adopted": ("", later(
        "var cs = new CSSStyleSheet(); cs.replaceSync('%s'); document.adoptedStyleSheets = [cs]; W(); await wait(200);"
        "L(W() + N()); await wait(200); L(W() + N());" % face(None, "c10")),
        ["--width=900"], shown("950[B,F]"), {"/now.ttf?c10": 1}),
    "frame": ("", later(
        "var m = document.createElement('iframe'); m.style.cssText = 'width:600px;height:200px;border:0';"
        "m.srcdoc = '<style>@font-face{font-family:G;src:url(base.ttf)}%s"
        "body{margin:0}#s{font-size:100px;white-space:nowrap;font-family:F,G}</style><span id=s>aaaaaaaaaa</span>';"
        "await new Promise(function (ok) { m.onload = ok; document.body.appendChild(m); });"
        "var d = m.contentDocument; function S() { return W(d.getElementById('s')) + N(d); }"
        "S(); await wait(200); L(S());"
        "m.style.width = '900px'; S(); await wait(200); L(S());"
        "m.style.width = '600px'; S(); await wait(200); L(S());" % face("(min-width:700px)", "c11")),
        ["--width=1000"], ["400[G]", "950[G,F]", "400[G]", "END"], {"/now.ttf?c11": 1}),
    "resolution": ("<style>%s</style>" % face("(min-resolution:1.5dppx)", "c12"),
                   "setInterval(function () { L(W() + N()); }, 100);", ["--width=900", "--settle-ms=1500", "--rescale=2"],
                   ("400[B]", "950[B,F]"), {"/now.ttf?c12": 1}),
}

for name, (extra, js, _options, _want, _reqs) in PAGES.items():
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(HEAD.replace("CSSX", extra) + js + "\n</script></body>")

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
    _extra, _js, options, want, want_reqs = PAGES[name]
    # A server of its own, so a request is the case's alone.
    server = QuietServer(("127.0.0.1", 0), functools.partial(Handler, directory=work))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_address[1]
    url = "http://127.0.0.1:%d/%s.html" % (port, name)
    with req_lock:
        start_idx = len(req_log)
    cmd = [browser, "--run", mode, "--height=300"] + options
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
    if isinstance(want, tuple):
        if not got or (got[0], got[-1]) != want:
            bad.append("ends=%r want=%r" % (got[:1] + got[-1:], want))
    elif got != want:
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
	echo "browser-font-face-media-host-test: PASS"
	exit 0
fi
echo "browser-font-face-media-host-test: FAIL"
exit 1
