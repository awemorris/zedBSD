#!/bin/sh
# Checks on the Linux host that document.fonts is an event target that tells of its fonts' loading: the loading,
# loadingdone and loadingerror events (their order around document.fonts.ready, the faces they carry and the state of
# the set while they are delivered), the handler attributes, the interfaces FontFaceSet and FontFaceSetLoadEvent, no
# event when nothing loads, and delivery on a page that replaced the methods of EventTarget.
# Each page logs lines; what they must be is what a Chromium of 2026 logs for the same page, including sheet
# @font-face faces listed in loadingdone and loadingerror events.
#   --run --async and --run --threads
# Last line: browser-font-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-events}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-events-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser = sys.argv[1], sys.argv[2]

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
    builder.setupNameTable({"familyName": "Late", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

font("base.ttf", 400)
font("now.ttf", 950)
font("held.ttf", 950)
with open(os.path.join(work, "slow.css"), "w") as out:
    out.write("#t{color:blue}")

# What every page has: L logs a line, E an event with its faces, READY the width when document.fonts.ready settles.
HEAD = ('<!DOCTYPE html><meta charset="utf-8"><style>@font-face{font-family:B;src:url(base.ttf)}'
        '#t{font-size:100px;white-space:nowrap;font-family:B}</style>'
        '<script>function L(x) { console.log("@" + x); }\n'
        'function W() { return document.getElementById("t").getBoundingClientRect().width.toFixed(0); }\n'
        'function S(f) { return f.family + ":" + f.status; }\n'
        'function E(e) { L(e.type + " [" + Array.prototype.map.call(e.fontfaces, S).join(",") + "] " + document.fonts.status); }\n'
        'function LISTEN() { ["loading", "loadingdone", "loadingerror"].forEach(function (n) { document.fonts.addEventListener(n, E); }); }\n'
        'function READY() { document.fonts.ready.then(function () { L("ready " + W() + " " + document.fonts.status); }); }\n'
        'function CSS(c) { var s = document.createElement("style"); s.textContent = c; document.head.appendChild(s); }\n'
        '</script><body><span id="t">aaaaaaaaaa</span><script>var t = document.getElementById("t");\n')

# A script run a while after the load.
def later(js):
    return "onload = function () { setTimeout(function () { %s }, 600); };" % js

LATE = "CSS('@font-face{font-family:F;src:url(held.ttf)}#t{font-family:F,B}');"
# A line a good while later, when whatever the page's fonts did has long been told.
END = "setTimeout(function () { L('end ' + W() + ' ' + document.fonts.status); }, 2000);"
ADD = "var f = new FontFace('G', 'url(%s)'); document.fonts.add(f); t.style.fontFamily = 'G,B';"
CYCLE = ["loading [] loading", "loadingdone [] loaded"]

# Each page: its script and the lines it must log.
PAGES = {
    "sheet": (later("LISTEN(); " + LATE + " L('sync ' + document.fonts.status); READY();"),
              ["sync loaded", "loading [] loading", "loadingdone [F:loaded] loaded", "ready 950 loaded"]),
    "added": (later("LISTEN(); " + ADD % "held.ttf" + " READY();"),
              ["loading [] loading", "loadingdone [G:loaded] loaded", "ready 950 loaded"]),
    "added-missing": (later("LISTEN(); " + ADD % "slow-none.ttf" + " READY();"),
                      CYCLE + ["loadingerror [G:error] loaded", "ready 400 loaded"]),
    "added-load": (later("LISTEN(); var f = new FontFace('G', 'url(held.ttf)'); document.fonts.add(f); f.load(); READY();"),
                   ["loading [] loading", "loadingdone [G:loaded] loaded", "ready 400 loaded"]),
    "load-added": (later("LISTEN(); var f = new FontFace('G', 'url(held.ttf)'); f.load(); document.fonts.add(f); READY();"),
                   ["loading [] loading", "loadingdone [G:loaded] loaded", "ready 400 loaded"]),
    "loaded-then-added": (later("LISTEN(); var f = new FontFace('G', 'url(held.ttf)'); "
                                "f.load().then(function () { L('face loaded'); document.fonts.add(f); READY(); });"),
                          ["face loaded", "ready 400 loaded"]),
    "set-load": (later("LISTEN(); CSS('@font-face{font-family:F;src:url(held.ttf)}'); "
                       "document.fonts.load('10px F').then(function () { L('load'); }); READY();"),
                 ["loading [] loading", "load", "loadingdone [F:loaded] loaded", "ready 400 loaded"]),
    "nothing": (later("LISTEN(); t.style.color = 'red'; CSS('p{color:red}'); "
                      "document.fonts.add(new FontFace('G', 'url(held.ttf)')); READY(); setTimeout(READY, 300);"),
                ["ready 400 loaded", "ready 400 loaded"]),
    "nothing-link": (later("LISTEN(); var l = document.createElement('link'); l.rel = 'stylesheet'; l.href = 'slow.css'; "
                           "document.head.appendChild(l); L('sync ' + document.fonts.status); READY();"),
                     ["sync loaded", "ready 400 loaded"]),
    "twice": (later("LISTEN(); " + LATE + " READY(); READY(); document.fonts.ready.then(function () { "
                    "CSS('@font-face{font-family:H;src:url(held.ttf?2)}#t{font-family:H,B}'); READY(); });"),
              ["loading [] loading", "loadingdone [F:loaded] loaded", "ready 950 loaded", "ready 950 loaded",
               "loading [] loading", "loadingdone [H:loaded] loaded", "ready 950 loaded"]),
    "handlers": (later("document.fonts.onloading = function (e) { L('on ' + e.type + ' ' + (this === document.fonts) + ' ' + "
                       "(e.target === document.fonts) + ' ' + e.isTrusted + ' ' + Object.prototype.toString.call(e) + ' ' + "
                       "e.bubbles + ' ' + e.cancelable + ' ' + Object.isFrozen(e.fontfaces)); }; "
                       "document.fonts.onloadingdone = document.fonts.onloadingerror = function (e) { L('on ' + e.type); }; "
                       + LATE + " READY();"),
                 ["on loading true true true [object FontFaceSetLoadEvent] false false true", "on loadingdone",
                  "ready 950 loaded"]),
    "shape": ("var F = document.fonts; L([typeof FontFaceSet, typeof FontFaceSetLoadEvent, F instanceof FontFaceSet, "
              "F instanceof EventTarget, Object.prototype.toString.call(F), F.onloading, F.onloadingdone, F.onloadingerror, "
              "'onloading' in F, typeof F.addEventListener, typeof F.dispatchEvent].join(','));\n"
              "try { new FontFaceSet(); L('made'); } catch (e) { L(e.name + ': ' + e.message); }\n"
              "var ev = new FontFaceSetLoadEvent('x'); L([ev.type, ev.fontfaces.length, ev instanceof Event, "
              "Object.isFrozen(ev.fontfaces), FontFaceSetLoadEvent.length].join(','));\n"
              "var g = new FontFace('G', 'url(now.ttf)'); L(new FontFaceSetLoadEvent('y', { fontfaces: [g] }).fontfaces[0] === g);\n"
              "try { new FontFaceSetLoadEvent('y', { fontfaces: [1] }); L('took 1'); } catch (e) { L(e.name); }\n"
              "try { new FontFaceSetLoadEvent(); } catch (e) { L(e.name); }\n"
              "var n = 0; F.addEventListener('zz', function () { n++; }); F.dispatchEvent(new Event('zz')); L('zz ' + n);",
              ["function,function,true,true,[object FontFaceSet],,,,true,function,function",
               "TypeError: Failed to construct 'FontFaceSet': Illegal constructor", "x,0,true,true,1", "true", "TypeError",
               "TypeError", "zz 1"]),
    "replaced": (later("var add = EventTarget.prototype.addEventListener; "
                       "document.fonts.onloading = function (e) { L('on ' + e.type); }; add.call(document.fonts, 'loadingdone', E); "
                       "EventTarget.prototype.addEventListener = EventTarget.prototype.dispatchEvent = "
                       "EventTarget.prototype.removeEventListener = function () { L('page method called'); }; "
                       "window.EventTarget = window.Event = window.FontFaceSetLoadEvent = window.FontFaceSet = null; "
                       "Array.prototype[Symbol.iterator] = function () { L('iterator'); return [][Symbol.iterator](); }; "
                       + LATE + " READY();"),
                 ["on loading", "loadingdone [F:loaded] loaded", "ready 950 loaded"]),
    # A set that only listens hears of the fonts a layout asks for, without the page reading ready, status or load().
    "listens": ("LISTEN(); " + END, ["loading [] loading", "loadingdone [B:loaded] loaded", "end 950 loaded"], "held.ttf?b"),
    "listens-ready": ("LISTEN(); READY(); " + END, ["loading [] loading", "loadingdone [B:loaded] loaded", "ready 950 loaded", "end 950 loaded"], "held.ttf?b"),
    # The font the page starts with is told of first, then the one the script brings in.
    "style-after-load": ("LISTEN(); " + later(LATE) + END,
                         ["loading [] loading", "loadingdone [B:loaded] loaded",
                          "loading [] loading", "loadingdone [F:loaded] loaded", "end 950 loaded"]),
    "used-added": ("LISTEN(); " + later(ADD % "held.ttf") + END,
                   ["loading [] loading", "loadingdone [B:loaded] loaded",
                    "loading [] loading", "loadingdone [G:loaded] loaded", "end 950 loaded"]),
    # A face of a sheet that no source gives is an error of the set and is listed in loadingerror.
    "first-missing": ("LISTEN(); document.fonts.ready.then(function () { L('ready ' + document.fonts.status); }); "
                      "setTimeout(function () { L('end ' + document.fonts.status); }, 2000);",
                      CYCLE + ["loadingerror [B:error] loaded", "ready loaded", "end loaded"], "none.ttf"),
    "late-missing": (later("LISTEN(); CSS('@font-face{font-family:F;src:url(none.ttf)}#t{font-family:F,B}'); READY();"),
                     CYCLE + ["loadingerror [F:error] loaded", "ready 400 loaded"]),
    # A page that changes what the event interface inherits from does not stop the events or ready.
    "changed-interface": (later("window.onerror = function () { L('error'); }; "
                                "Object.setPrototypeOf(FontFaceSetLoadEvent, function () { throw new Error('changed'); }); "
                                "LISTEN(); " + LATE + " READY();"),
                          ["loading [] loading", "loadingdone [F:loaded] loaded", "ready 950 loaded"]),
}
# A page is its script, the lines it must log and, when it is not base.ttf, the font its text starts with.
for name, page in PAGES.items():
    head = HEAD if len(page) == 2 else HEAD.replace("url(base.ttf)", "url(%s)" % page[2])
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(head + page[0] + "</script></body>")

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path.startswith("/held") or self.path.startswith("/slow"):
            time.sleep(0.6)
        super().do_GET()

# The browser may close a connection while a font is still sent.  That is not a failure, and a thread that reported it
# on stderr while this process ends would abort the process.
class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = QuietServer(("127.0.0.1", 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()

def check(case):
    name, mode = case
    url = "http://127.0.0.1:%d/%s.html" % (server.server_address[1], name)
    result = subprocess.run([browser, "--run", mode, "--width=1000", "--height=200", url],
                            cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
    got = [line[1:] for line in (result.stdout + result.stderr).splitlines() if line.startswith("@")]
    bad = []
    if result.returncode != 0:
        bad.append("the browser exits %d" % result.returncode)
    if got != PAGES[name][1]:
        bad.append(" | ".join(got) or "nothing logged")
    return "%s, %s" % (name, mode), bad

cases = [(name, mode) for name in PAGES for mode in ("--async", "--threads")]
failed = 0
with ThreadPoolExecutor(3) as pool:
    for name, bad in pool.map(check, cases):
        print("%s %s %s" % ("FAIL" if bad else "ok  ", name, "; ".join(bad)))
        failed += 1 if bad else 0
print("%d of %d failed" % (failed, len(cases)))
server.shutdown()
server.server_close()
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-events-host-test: PASS"
	exit 0
fi
echo "browser-font-events-host-test: FAIL"
exit 1
