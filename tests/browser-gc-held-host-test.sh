#!/bin/sh
# Checks, on the Linux host, what the collector of the JavaScript heap frees
# while C code of the browser waits for a script: the elements such code has
# in its hands stay (the element that loses the focus while its handlers run,
# a script element that waits for style sheets while the callbacks of other
# requests take it out of the document, a frame that its own script, or one
# of a frame in it, takes out from an observer's callback, a timer, a deferred
# script or an event's handler), the elements nothing has go also within one
# long script (the script of a frame's document, also of one its load's
# handler gave the frame, a script another one put in, which runs at the end
# of a timer's checkpoint, a click's handler, an observer's callback for what
# the parser put in, at the end of the text or before a script, what waits for
# a frame's fonts or for a part of a response, and the handlers of a sheet's
# load, of readystatechange, also of an XML document's, of DOMContentLoaded,
# of a frame's beforeunload, of a transition's end and of a message), and a page whose animation frames follow
# one another does not grow because the time between two of them is too short
# for a collection.  The same holds for the handlers of a frame's document's
# readystatechange, DOMContentLoaded and load, of the frame element's load and
# of the events document.close() fires, and a frame may go from the handlers
# of those events and of pageshow.
# The first ones run with VM_GC_BODIES=1, which has everything that may be
# freed freed at once; a browser built with the address sanitizer sees each
# use of what was freed.  BROWSER_SANITIZED=1 leaves out the bounds of memory.
# Last line: browser-gc-held-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gc-held-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-gc-held-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-gc-held.XXXXXX")}
mkdir -p "$work" || exit 1
sanitized=${BROWSER_SANITIZED:-0}
server=
failed=0

# A loop of three million elements takes 60 MB when each is freed soon, and more than 1300 when none is before the script ends.
loop_most_kib=200000
loop_count=3000000
[ "$sanitized" = 0 ] || loop_count=100000

# The page of the animation frames has about 20 MB that live and lets 200 MB go.
frames_most_bytes=100000000

# Ends the server this script started.
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server of the pages: a style sheet that is late, and two answers that come while a script waits for it.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" "$loop_count" 2> "$work/server.log" <<'PY' &
import http.server
import socketserver
import sys
import time

CHURN = "function churn(n) { for (var i = 0; i < n; i++) { document.createElement('i'); new Event('q'); } }"

WAIT = """<!DOCTYPE html><html><head><script>""" + CHURN + """
function take(name) {
  var s = document.getElementById('victim');
  console.log(name + ' found ' + !!s);
  if (s) { s.remove(); s = null; }
  churn(60000);
  console.log(name + ' done');
}
var x = new XMLHttpRequest();
x.open('GET', '/a');
x.onload = function () { Promise.resolve().then(function () { take('request'); }); };
x.send();
</script><link rel=stylesheet href=/fast.css></head><body>%s<p>after</p><script>console.log('end')</script></body></html>"""

INLINE = '<script id=victim>console.log("waited");</script>'
OUTSIDE = '<script id=victim src=/v.js></script>'

FOCUS = """<!DOCTYPE html><html><head></head><body><section id=w><div><button id=o>o</button></div></section>
<iframe style='position:absolute;left:0;top:0;width:300px;height:200px'
 srcdoc="<body style='margin:0'><button style='width:200px;height:150px'>b</button>"></iframe><script>
function script() {
  var s = document.createElement('script');
  s.src = 'data:text/javascript,' + encodeURIComponent("for(var i=0;i<60000;i++){document.createElement('i');new Event('q');}console.log('end')");
  document.head.appendChild(s);
}
document.getElementById('o').addEventListener('blur', function () { console.log('blur'); document.getElementById('w').remove(); });
addEventListener('blur', function () { document.body.offsetHeight; script(); });
addEventListener('load', function () { document.getElementById('o').focus(); console.log('focus ' + document.activeElement.id); });
</script></body></html>"""

LOOP = "var n = 0; for (var i = 0; i < %s; i++) { if (document.createElement('div')) n++; } console.log('end ' + n);" % sys.argv[2]

FRAME = '<!DOCTYPE html><iframe srcdoc="<script>' + LOOP + '</script>"></iframe>'

CLICK = """<!DOCTYPE html><body style="margin:0"><button id=b style="width:200px;height:200px">x</button><script>
document.getElementById('b').addEventListener('click', function () { """ + LOOP + """ });
</script>"""

INSERT = """<!DOCTYPE html><p>x</p><script>
setTimeout(function () { var s = document.createElement('script'); s.src = '/loop.js'; document.head.appendChild(s); }, 100);
</script>"""

OBSERVE = """<!DOCTYPE html><body><script>
new MutationObserver(function (records, observer) { observer.disconnect(); """ + LOOP + """ }).observe(document, { childList: true, subtree: true });
</script><p>x</p>%s</body>"""

CHANGE = """<!DOCTYPE html><iframe id=f srcdoc="<p>x</p>"></iframe><script>
var count = 0;
f.onload = function () { if (count++ == 0) f.srcdoc = "<script>""" + LOOP + """<\\/script>"; };
</script>"""

FONTS = '<!DOCTYPE html><iframe srcdoc="<p>x</p><script>document.fonts.ready.then(function () { ' + LOOP + ' })</script>"></iframe>'

PART = """<!DOCTYPE html><p>x</p><script>
fetch('/slow-body').then(function (r) { return r.body.getReader().read(); }).then(function () { """ + LOOP + """ });
</script>"""

SHEET = """<!DOCTYPE html><p>x</p><script>
var l = document.createElement('link');
l.rel = 'stylesheet'; l.href = '/a.css'; l.onload = function () { """ + LOOP + """ };
document.head.appendChild(l);
</script>"""

STATE = """<!DOCTYPE html><p>x</p><script>
document.onreadystatechange = function () { if (document.readyState == 'interactive') { """ + LOOP + """ } };
</script>"""

PARSED = "<!DOCTYPE html><p>x</p><script>document.addEventListener('DOMContentLoaded', function () { " + LOOP + " });</script>"

LEAVE = """<!DOCTYPE html><iframe id=f srcdoc="<script>onbeforeunload = function () { """ + LOOP + """ }</script>"></iframe><script>
var count = 0;
f.onload = function () { if (count++ == 0) setTimeout(function () { f.srcdoc = '<p>y</p>'; }, 50); };
</script>"""

TRANSITION = """<!DOCTYPE html><style>#t { color: red; transition: color 0.1s }</style><p id=t>x</p><script>
t.addEventListener('transitionend', function () { """ + LOOP + """ });
setTimeout(function () { t.style.color = 'blue'; }, 100);
</script>"""

MESSAGE = """<!DOCTYPE html><p>x</p><script>
addEventListener('message', function () { """ + LOOP + """ });
setTimeout(function () { postMessage(1, '*'); }, 100);
</script>"""

XML = """<html xmlns="http://www.w3.org/1999/xhtml"><body><p>x</p><script><![CDATA[
document.onreadystatechange = function () { if (document.readyState == 'interactive') { """ + LOOP + """ } };
]]></script></body></html>"""

def made(script):
    return '<!DOCTYPE html><iframe srcdoc="<p>x</p><script>' + script + '</script>"></iframe>'


# The events of a frame's document and of its element, each with the long loop in its handler.
FRAME_STATE = made("document.onreadystatechange = function () { if (document.readyState == 'interactive') { " + LOOP + " } };")
FRAME_PARSED = made("document.addEventListener('DOMContentLoaded', function () { " + LOOP + " });")
FRAME_COMPLETE = made("document.onreadystatechange = function () { if (document.readyState == 'complete') { " + LOOP + " } };")
FRAME_LOAD = made("onload = function () { " + LOOP + " };")
ELEMENT = '<!DOCTYPE html><iframe id=f srcdoc="<p>x</p>"></iframe><script>f.onload = function () { ' + LOOP + ' };</script>'


def closed(listen):
    return """<!DOCTYPE html><p>x</p><script>
setTimeout(function () { document.open(); """ + listen + """ document.write('<p>y</p>'); document.close(); }, 100);
</script>"""


# The events that document.close() fires while the script that closes waits.
CLOSE_STATE = closed("document.onreadystatechange = function () { if (document.readyState == 'interactive') { " + LOOP + " } };")
CLOSE_PARSED = closed("document.addEventListener('DOMContentLoaded', function () { " + LOOP + " });")
CLOSE_LOAD = closed("onload = function () { " + LOOP + " };")

# A page whose frame is taken out from inside: gone() runs in the frame, or in one in it, and goes on after it.
GONE = "<script>" + CHURN + "</script><iframe id=f src=/%s></iframe><script>%s</script>"
OUT = "<script>var T = top; function gone(f) { f.remove(); f = null; T.churn(40000); T.console.log('end gone'); }"
OUT_SCRIPT = """function put() { var s = T.document.createElement('script');
s.src = 'data:text/javascript,' + encodeURIComponent("f.remove(); churn(40000); console.log('end gone')");
T.document.head.appendChild(s); T.churn(1000); }"""
OUT_OBSERVE = "new MutationObserver(function (r, o) { o.disconnect(); gone(%s); }).observe(document, { childList: true, subtree: true });</script><p>x</p>"
OUT_AFTER = "<script>T.console.log('end but it ran')</script>"

FRAMES = """<!DOCTYPE html><body><p id=d>x</p><script>
var kept = [], count = 0, begun = performance.now();
function step() {
  var a = [], i;
  for (i = 0; i < 2000; i++) a.push({ a: i, b: [i, i + 1] });
  kept.push(a);
  if (kept.length > 60) kept.shift();
  d.textContent = count++;
  if (performance.now() - begun < 8000) requestAnimationFrame(step);
  else console.log('end ' + (count > 100));
}
requestAnimationFrame(step);
</script>"""

PAGES = {
    "/inline": ("text/html", WAIT % INLINE, 0),
    "/outside": ("text/html", WAIT % OUTSIDE, 0),
    "/focus": ("text/html", FOCUS, 0),
    "/frame": ("text/html", FRAME, 0),
    "/click": ("text/html", CLICK, 0),
    "/insert": ("text/html", INSERT, 0),
    "/loop.js": ("text/javascript", LOOP, 0),
    "/observe": ("text/html", OBSERVE % "", 0),
    "/observe-script": ("text/html", OBSERVE % "<script>console.log('waited')</script>", 0),
    "/change": ("text/html", CHANGE, 0),
    "/fonts": ("text/html", FONTS, 0),
    "/part": ("text/html", PART, 0),
    "/sheet": ("text/html", SHEET, 0),
    "/state": ("text/html", STATE, 0),
    "/parsed": ("text/html", PARSED, 0),
    "/leave": ("text/html", LEAVE, 0),
    "/transition": ("text/html", TRANSITION, 0),
    "/message": ("text/html", MESSAGE, 0),
    "/xml": ("application/xhtml+xml", XML, 0),
    "/frame-state": ("text/html", FRAME_STATE, 0),
    "/frame-parsed": ("text/html", FRAME_PARSED, 0),
    "/frame-complete": ("text/html", FRAME_COMPLETE, 0),
    "/frame-load": ("text/html", FRAME_LOAD, 0),
    "/element-load": ("text/html", ELEMENT, 0),
    "/close-state": ("text/html", CLOSE_STATE, 0),
    "/close-parsed": ("text/html", CLOSE_PARSED, 0),
    "/close-load": ("text/html", CLOSE_LOAD, 0),
    "/a.css": ("text/css", "p { color: red }", 0),
    "/gone-observer": ("text/html", GONE % ("in-observer", ""), 0),
    "/in-observer": ("text/html", OUT + OUT_OBSERVE % "frameElement" + OUT_AFTER, 0),
    "/gone-nested": ("text/html", GONE % ("in-nested", ""), 0),
    "/in-nested": ("text/html", "<p>m</p><iframe src=/in-nested-in></iframe><p>n</p>", 0),
    "/in-nested-in": ("text/html", OUT + OUT_OBSERVE % "parent.frameElement" + OUT_AFTER, 0),
    "/gone-timer": ("text/html", GONE % ("in-timer", ""), 0),
    "/in-timer": ("text/html", OUT + OUT_SCRIPT + "setTimeout(put, 50); setTimeout(function () { T.console.log('end but it ran'); }, 400);</script>", 0),
    "/gone-defer": ("text/html", GONE % ("in-defer", ""), 0),
    "/in-defer": ("text/html", OUT + OUT_SCRIPT + "</script><script defer src=/put.js></script><script defer src=/ran.js></script><p>x</p>", 0),
    "/put.js": ("text/javascript", "put();", 0),
    "/ran.js": ("text/javascript", "T.console.log('end but it ran');", 0),
    "/gone-sheet": ("text/html", GONE % ("in-sheet", ""), 0),
    "/in-sheet": ("text/html", OUT + "</script><link rel=stylesheet href=/a.css onload='gone(frameElement)'><p>x</p>", 0),
    "/gone-size": ("text/html", GONE % ("in-size", "setTimeout(function () { f.style.width = '77px'; }, 300);"), 0),
    "/in-size": ("text/html", OUT + "onresize = function () { gone(frameElement); };</script><p>x</p>", 0),
    "/gone-leave": ("text/html", GONE % ("in-leave", "setTimeout(function () { f.src = '/a'; }, 300);"), 0),
    "/in-leave": ("text/html", OUT + "onbeforeunload = function () { gone(frameElement); };</script><p>x</p>", 0),
    "/gone-parsed": ("text/html", GONE % ("in-parsed", ""), 0),
    "/in-parsed": ("text/html", OUT + "document.addEventListener('DOMContentLoaded', function () { gone(frameElement); });</script><p>x</p>", 0),
    "/gone-complete": ("text/html", GONE % ("in-complete", ""), 0),
    "/in-complete": ("text/html", OUT + "document.onreadystatechange = function () { if (document.readyState == 'complete') gone(frameElement); };</script><p>x</p>", 0),
    "/gone-load": ("text/html", GONE % ("in-load", ""), 0),
    "/in-load": ("text/html", OUT + "onload = function () { gone(frameElement); };</script><p>x</p>", 0),
    "/gone-pageshow": ("text/html", GONE % ("in-pageshow", ""), 0),
    "/in-pageshow": ("text/html", OUT + "onpageshow = function () { gone(frameElement); };</script><p>x</p>", 0),
    "/gone-element": ("text/html", GONE % ("a", "f.onload = function () { var held = f; held.remove(); held = null; churn(40000); console.log('end gone'); };"), 0),
    "/frames": ("text/html", FRAMES, 0),
    "/fast.css": ("text/css", "@import url(/slow.css); b { color: blue }", 0),
    "/slow.css": ("text/css", "p { color: red }", 1.6),
    "/a": ("text/plain", "a", 0.4),
    "/v.js": ("text/javascript", "console.log('waited')", 0),
}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *arguments):
        pass

    def do_GET(self):
        if self.path == "/slow-body":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", "8")
            self.end_headers()
            self.wfile.write(b"part")
            self.wfile.flush()
            time.sleep(1.5)
            self.wfile.write(b"rest")
            return
        kind, body, late = PAGES.get(self.path, ("text/plain", "", 0))
        time.sleep(late)
        self.send_response(200 if self.path in PAGES else 404)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body.encode())))
        self.end_headers()
        self.wfile.write(body.encode())


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


server = Server(("127.0.0.1", 0), Handler)
with open(sys.argv[1], "w") as out:
    out.write(str(server.server_address[1]))
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# Runs a page (check, page, the lines it is to write, options): its lines, its status, and no word of a sanitizer.
run() {
	check=$1
	page=$2
	printf '%b' "$3" > "$work/$check.expected"
	shift 3
	timeout 170 /usr/bin/time -o "$work/$check.time" -f '%M' "$browser" --run --stats "$@" "http://127.0.0.1:$port/$page" > "$work/$check.out" 2> "$work/$check.err"
	status=$?
	grep '^\(end\|waited\|blur\|focus\|request\)' "$work/$check.out" > "$work/$check.lines"
	diff "$work/$check.expected" "$work/$check.lines" > "$work/$check.diff"
	same=$?
	if [ "$status" -ne 0 ] || [ "$same" -ne 0 ] || grep -q 'ERROR: AddressSanitizer\|runtime error' "$work/$check.err"; then
		echo "FAIL $check (status $status, $work/$check.err)"
		grep -m 1 'ERROR: AddressSanitizer\|runtime error' "$work/$check.err"
		head -n 6 "$work/$check.diff"
		failed=1
		return 1
	fi
	return 0
}

# Checks the most memory the process had (KiB) after a run that did all else.
resident() {
	most=$(tail -n 1 "$work/$1.time")
	if [ "$sanitized" = 0 ] && [ "$most" -gt "$2" ]; then
		echo "FAIL $1: $most KiB, at most $2"
		failed=1
		return
	fi
	echo "PASS $1 ($most KiB)"
}

# An element that loses the focus is taken out by its handler, and a script runs before the focus has moved on.
export VM_GC_BODIES=1
for mode in "" --threads; do
	run "focus$mode" focus 'focus o\nblur\nend\n' $mode --click=40,60 --settle-ms=3000 && echo "PASS focus$mode"
done

# A script element is taken out while it waits: it runs all the same, as its text was ready.
for mode in --async --threads; do
	for page in inline outside; do
		run "$page$mode" $page 'request found true\nrequest done\nwaited\nend\n' $mode --settle-ms=8000 && echo "PASS $page$mode"
	done
done

# A frame goes while its own script or a handler of its events runs, and what
# waits goes on without it (a frame has a resize only where it is drawn).
for way in observer nested timer defer sheet leave size parsed complete load pageshow element; do
	for mode in --async --threads; do
		[ "$way$mode" != size--async ] || continue
		run "gone-$way$mode" "gone-$way" 'end gone\n' $mode --settle-ms=1500 && echo "PASS gone-$way$mode"
	done
done
unset VM_GC_BODIES

# The elements a long script lets go do not wait for its end.
run frame frame "end $loop_count\n" --settle-ms=1000 && resident frame "$loop_most_kib"
for script in change fonts part sheet state parsed leave transition message xml \
    frame-state frame-parsed frame-complete frame-load element-load close-state close-parsed close-load; do
	run "$script" "$script" "end $loop_count\n" --threads --settle-ms=1000 && resident "$script" "$loop_most_kib"
done
run click click "end $loop_count\n" --click=40,60 --settle-ms=1000 && resident click "$loop_most_kib"
run insert insert "end $loop_count\n" --threads --settle-ms=1000 && resident insert "$loop_most_kib"
run observe observe "end $loop_count\n" --threads --settle-ms=1000 && resident observe "$loop_most_kib"
run observe-script observe-script "end $loop_count\nwaited\n" --threads --settle-ms=1000 && resident observe-script "$loop_most_kib"

# Frames that follow one another, on a thread of their own: a heap that comes to its limit is collected all the same.
if run frames frames 'end true\n' --threads --settle-ms=20000; then
	peak=$(sed -n 's/.*mem\.js\.bytes\.peak=\([0-9]*\).*/\1/p' "$work/frames.err" | tail -n 1)
	if [ -z "$peak" ] || { [ "$sanitized" = 0 ] && [ "$peak" -gt "$frames_most_bytes" ]; }; then
		echo "FAIL frames: ${peak:-no} bytes of the heap, at most $frames_most_bytes"
		failed=1
	else
		echo "PASS frames ($peak bytes)"
	fi
fi

# The verdict.
if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
