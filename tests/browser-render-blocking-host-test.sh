#!/bin/sh
# Checks a page whose rendering is held back and a parser that waits for a
# script: a parser-blocking script not yet fetched leaves the timers running
# and the page unparsed past it, what a timer writes meanwhile goes where the
# parser stopped, and animation frames (with pagereveal) wait for what blocks
# the rendering: a blocking=render script, module or style sheet, an expected
# element and a parser-blocking script of the head.  A wait ends too when a
# script fails before anything is fetched, or its blocking attribute goes, and
# the frames never wait for ever: an expected element that does not come is
# given up at the parse's end, and whatever has not come after thirty seconds
# is waited for no more (this case takes that long).
# Last line: browser-render-blocking-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-render-blocking-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-render-blocking-host-test}
mkdir -p "$work"
status=0

# Serves the work directory, answering after the seconds the query's d= says,
# or, with t=, sending a script's body slowly over that many seconds.
cat > "$work/server.py" <<'PY'
import functools
import http.server
import sys
import time
import urllib.parse


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        query = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        time.sleep(float(query.get('d', ['0'])[0]))
        if 't' in query:
            self.slowly(float(query['t'][0]))
        else:
            super().do_GET()

    # A body that keeps coming, so that the client's read does not time out.
    def slowly(self, seconds):
        with open(self.translate_path(self.path), 'rb') as served:
            body = served.read()
        self.send_response(200)
        self.send_header('Content-Type', 'text/javascript')
        self.end_headers()
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.wfile.write(b'\n')
            self.wfile.flush()
            time.sleep(min(5.0, max(0.0, end - time.monotonic())))
        self.wfile.write(body)

    def log_message(self, *arguments):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=sys.argv[1]))
with open(sys.argv[2], 'w') as port:
    port.write(str(server.server_address[1]))
server.serve_forever()
PY
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work" "$work/port" 2> "$work/server.log" &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
if [ -z "$port" ]; then
	echo "no server"
	echo "browser-render-blocking-host-test: FAIL"
	exit 1
fi

# check NAME EXPECTED [SETTLE_MS]: runs $work/NAME.html and compares the lines it marks.
check() {
	name=$1
	printf '%s\n' "$2" > "$work/$name.expected"
	timeout 60 "$browser" --run --async --settle-ms="${3:-600}" "http://127.0.0.1:$port/$name.html" 2>&1 |
		sed -n 's/^.*@@ //p' > "$work/$name.out"
	if diff -u "$work/$name.expected" "$work/$name.out"; then
		echo "PASS $name"
	else
		echo "FAIL $name"
		status=1
	fi
}

# The scripts served late.
printf '%s\n' 'log("slow next=" + !!document.getElementById("next"));' > "$work/slow.js"
printf '%s\n' 'log("body");' > "$work/body.js"
printf '%s\n' 'log("late");' > "$work/late.js"
printf '%s\n' 'import "./late.js";' > "$work/module.js"
printf '%s\n' '' > "$work/sheet.css"
log='<script>function log(t){console.log("@@ " + t)}</script>'

# The parser stops before a script that has not come: timers run meanwhile, and what follows is not there yet.
cat > "$work/wait.html" <<PAGE
<!DOCTYPE html>$log
<body>
<script>setTimeout(function(){log("timer next=" + !!document.getElementById("next"))}, 50)</script>
<script src="slow.js?d=0.5"></script>
<p id="next"></p>
<script>log("after next=" + !!document.getElementById("next"))</script>
PAGE
check wait 'timer next=false
slow next=false
after next=true'

# A written script waits after its writer: what a timer writes meanwhile comes after it, and before the rest.
cat > "$work/written.html" <<PAGE
<!DOCTYPE html>$log
<body>
<script>
setTimeout(function(){
	log("timer next=" + !!document.getElementById("next"));
	document.write('<p id="one"></p>');
	document.write('<p id="two"></p>');
}, 50);
document.write('<script src="slow.js?d=0.5" id="slow"><\\/script>');
log("writer done");
</script>
<p id="next"></p>
<script>
log("one after " + document.getElementById("one").previousElementSibling.id);
log("two after " + document.getElementById("two").previousElementSibling.id);
log("next after " + document.getElementById("next").previousElementSibling.id);
</script>
PAGE
check written 'writer done
timer next=false
slow next=false
one after slow
two after one
next after two'

# A parser-blocking script of the head holds the frames back until it ran; pagereveal comes once, after it.
cat > "$work/head.html" <<PAGE
<!DOCTYPE html><head>$log
<script>
addEventListener("pagereveal", function(){log("reveal")});
requestAnimationFrame(function(){log("frame")});
setTimeout(function(){log("timer")}, 50);
document.write('<script src="slow.js?d=0.5"><\\/script>');
</script>
<script>log("on")</script>
</head><body><p id="next"></p>
PAGE
check head 'timer
slow next=false
on
reveal
frame'

# A marked async script and a marked module's import hold the frames back while the body is parsed.
cat > "$work/marked.html" <<PAGE
<!DOCTYPE html><head>$log
<script async blocking="render" src="late.js?d=0.9"></script>
<script>requestAnimationFrame(function(){log("frame")})</script>
</head><body><script src="body.js?d=0.3"></script><script>log("parsed")</script>
PAGE
check marked 'body
parsed
late
frame'
cat > "$work/module.html" <<PAGE
<!DOCTYPE html><head>$log
<script type="module" blocking="render" src="module.js?d=0.9"></script>
<script>requestAnimationFrame(function(){log("frame")})</script>
</head><body><script src="body.js?d=0.3"></script><script>log("parsed")</script>
PAGE
check module 'body
parsed
late
frame'

# Without the mark the frame does not wait for the async script.
cat > "$work/unmarked.html" <<PAGE
<!DOCTYPE html><head>$log
<script async src="late.js?d=0.9"></script>
<script>requestAnimationFrame(function(){log("frame")})</script>
</head><body><script src="body.js?d=0.3"></script><script>log("parsed")</script>
PAGE
check unmarked 'frame
body
parsed
late'

# A marked style sheet holds the frames back until it came.
cat > "$work/sheet.html" <<PAGE
<!DOCTYPE html><head>$log
<link rel="stylesheet" blocking="render" href="sheet.css?d=0.5" onload="log('sheet')">
<script>requestAnimationFrame(function(){log("frame")})</script>
</head><body><p></p>
PAGE
check sheet 'sheet
frame'

# An expected element holds the frames back until the parser closed it.
cat > "$work/expect.html" <<PAGE
<!DOCTYPE html><head>$log
<link rel="expect" blocking="render" href="#target">
<script>requestAnimationFrame(function(){log("frame target=" + !!document.getElementById("target"))})</script>
</head><body><script src="body.js?d=0.4"></script><p id="target"></p>
PAGE
check expect 'body
frame target=true'

# Taking the mark away lets the frames go.
cat > "$work/unmark.html" <<PAGE
<!DOCTYPE html><head>$log
<script async blocking="render" id="held" src="late.js?d=1.5"></script>
<script>
requestAnimationFrame(function(){log("frame")});
setTimeout(function(){document.getElementById("held").removeAttribute("blocking")}, 50);
</script>
</head><body><script src="body.js?d=0.5"></script><script>log("parsed")</script>
PAGE
check unmark 'frame
body
parsed
late'

# A script that fails before anything is fetched ends its wait: an address that cannot be read, a policy's refusal.
cat > "$work/failed.html" <<PAGE
<!DOCTYPE html><head><meta http-equiv="Content-Security-Policy" content="script-src 'self' 'unsafe-inline'">$log
<script>
function marked(src, type) {
	var s = document.createElement("script");
	s.setAttribute("blocking", "render");
	if (type) s.type = type;
	s.onerror = function(){log("error " + (type || "classic"))};
	s.src = src;
	document.head.appendChild(s);
}
marked("http://[", "");
marked("http://[", "module");
marked("http://localhost:$port/late.js", "");
marked("http://localhost:$port/late.js", "module");
requestAnimationFrame(function(){log("frame")});
</script>
</head><body><script src="http://localhost:$port/late.js" onerror="log('refused')"></script><script>log("on")</script>
PAGE
timeout 60 "$browser" --run --async --settle-ms=600 "http://127.0.0.1:$port/failed.html" 2>&1 |
	sed -n 's/^.*@@ //p' > "$work/failed.out"
errors=$(grep -c '^error ' "$work/failed.out")
ending=$(grep -e '^refused$' -e '^on$' -e '^frame$' "$work/failed.out" | tr '\n' ' ')
if [ "$errors" = 4 ] && [ "$ending" = "refused on frame " ]; then
	echo "PASS failed"
else
	echo "FAIL failed (errors=$errors ending=$ending)"
	cat "$work/failed.out"
	status=1
fi

# An expected element that never comes is given up when the parse ends.
cat > "$work/missing.html" <<PAGE
<!DOCTYPE html><head>$log
<link rel="expect" blocking="render" href="#nothing">
<script>requestAnimationFrame(function(){log("frame")})</script>
</head><body><script src="body.js?d=0.4"></script><script>log("parsed")</script>
PAGE
check missing 'body
parsed
frame'

# At thirty seconds the frames come although what was marked has not: the script itself comes later.
cat > "$work/limit.html" <<PAGE
<!DOCTYPE html><head>$log
<script async blocking="render" src="late.js?t=34"></script>
<script>requestAnimationFrame(function(){log("frame held=" + (performance.now() >= 29000))})</script>
</head><body><script>log("parsed")</script>
PAGE
check limit 'parsed
frame held=true
late' 20000

if [ "$status" = 0 ]; then
	echo "browser-render-blocking-host-test: PASS"
else
	echo "browser-render-blocking-host-test: FAIL"
fi
exit "$status"
