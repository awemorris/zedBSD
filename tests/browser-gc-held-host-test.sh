#!/bin/sh
# Checks, on the Linux host, what the collector of the JavaScript heap frees
# while C code of the browser waits for a script: the elements such code has
# in its hands stay (the element that loses the focus while its handlers run,
# a script element that waits for style sheets while the callbacks of other
# requests take it out of the document), the elements nothing has go also
# within one long script (the script of a frame's document, a script another
# one put in, which runs at the end of a timer's checkpoint, a click's
# handler, an observer's callback for what the parser put in, at the end of
# the text or before a script), and a page whose animation frames follow
# one another does not grow because the time between two of them is too short
# for a collection.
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
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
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

LOOP = "var n = 0; for (var i = 0; i < 3000000; i++) { if (document.createElement('div')) n++; } console.log('end ' + n);"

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
unset VM_GC_BODIES

# The elements a long script lets go do not wait for its end.
run frame frame 'end 3000000\n' --settle-ms=1000 && resident frame "$loop_most_kib"
run click click 'end 3000000\n' --click=40,60 --settle-ms=1000 && resident click "$loop_most_kib"
run insert insert 'end 3000000\n' --threads --settle-ms=1000 && resident insert "$loop_most_kib"
run observe observe 'end 3000000\n' --threads --settle-ms=1000 && resident observe "$loop_most_kib"
run observe-script observe-script 'end 3000000\nwaited\n' --threads --settle-ms=1000 && resident observe-script "$loop_most_kib"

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
