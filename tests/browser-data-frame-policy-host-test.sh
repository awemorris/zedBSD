#!/bin/sh
# Checks the Content-Security-Policy of the data: document of an iframe
# (page/frame-load.c) on the Linux host: it is under the policies of the
# document that started its load, 'self' staying the origin of that one.  Each
# frame has a picture of the page's origin and one of another, and the
# requests the server saw are compared with those Chromium 156 makes.
# Last line: browser-data-frame-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-data-frame-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-data-frame-policy}
[ -x "$browser" ] || { echo "browser-data-frame-policy-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
server=
failed=0

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server: the pages on its first port, the other origin on its second, a line in the log for each picture asked for.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" "$work/requests" 2> "$work/server.log" <<'PY' &
import base64
import http.server
import sys
import threading

PORT_FILE, LOG_FILE = sys.argv[1], sys.argv[2]
PICTURE = base64.b64decode("R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7")
SELF = {"Content-Security-Policy": "img-src 'self'"}
NONE = {"Content-Security-Policy": "img-src 'none'"}
REPORT = {"Content-Security-Policy-Report-Only": "img-src 'none'"}
SCRIPT = {"Content-Security-Policy": "script-src 'nonce-n'"}


def data(tag, before=""):
    """The URL of a data: document with a picture of each origin, which name themselves tag, after a piece of HTML."""
    return "data:text/html," + before + "<img src='{A}/%s-self.gif'><img src='{B}/%s-other.gif'>" % (tag, tag)


def frame(url, attributes=""):
    """An iframe of a URL."""
    return '<iframe %s src="%s"></iframe>' % (attributes, url)


# name -> (headers, body): {A} is the pages' origin, {B} the other one.
PAGES = {
    "attribute": (SELF, frame(data("a"))),
    "sandbox": (SELF, frame(data("a"), "sandbox")),
    "none": (NONE, frame(data("a"))),
    "nested": (SELF, frame(data("a", "<iframe srcdoc='<img src={A}/b-self.gif><img src={B}/b-other.gif>'></iframe>"))),
    "free": ({}, frame(data("a"))),
    "script": (SCRIPT, frame("data:text/html,<script>new Image().src='{A}/refused.gif'</script>"
                             "<script nonce=n>new Image().src='{A}/nonce.gif'</script>")),
    "report": (REPORT, frame(data("a", "<script>addEventListener('securitypolicyviolation',"
                                       "e=>console.log('told '+e.disposition+' '+e.effectiveDirective))</script>"))),
    # A policy the page gets once the frame is there is not the frame's.
    "later": ({}, frame(data("a")) + "<script>onload=()=>{const m=document.createElement('meta');"
              "m.httpEquiv='Content-Security-Policy';m.content=\"img-src 'none'\";document.head.append(m)}</script>"),
    # The frame's document moves itself to another, and the page moves a frame of a page without a policy.
    "itself": (SELF, frame("data:text/html,<script>location='data:text/html,"
                           "<img src={A}/a-self.gif><img src={B}/a-other.gif>'</script>")),
    "parent": (SELF, frame("/plain") + "<script>onload=()=>{frames[0].location="
               "'data:text/html,<img src={A}/a-self.gif><img src={B}/a-other.gif>'}</script>"),
    "plain": ({}, "<p>x</p>"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *arguments):
        pass

    def do_GET(self):
        name = self.path[1:]
        headers, body, kind = {}, b"", "text/plain"
        if name.endswith(".gif"):
            with open(LOG_FILE, "a") as log:
                log.write(name[:-4] + "\n")
            body, kind = PICTURE, "image/gif"
        elif name in PAGES:
            headers, text = PAGES[name]
            for index, mark in enumerate(("{A}", "{B}")):
                text = text.replace(mark, "http://127.0.0.1:%d" % servers[index].server_port)
            body, kind = ("<!DOCTYPE html>" + text).encode(), "text/html; charset=utf-8"
        self.send_response(200)
        for key, value in dict(headers, **{"Content-Type": kind, "Cache-Control": "no-store"}).items():
            self.send_header(key, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) for side in range(2)]
threading.Thread(target=servers[1].serve_forever, daemon=True).start()
with open(PORT_FILE, "w") as file:
    file.write("%d\n" % servers[0].server_port)
servers[0].serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "browser-data-frame-policy-host-test: FAIL (server)"; exit 1; }

# Shows a page and compares the pictures it asked for, and what its frame was told of, with what is expected.
check() { # PAGE EXPECTED
	: > "$work/requests"
	timeout 60 "$browser" --run --threads "http://127.0.0.1:$port/$1" > "$work/$1.out" 2>&1
	seen=$( { sort "$work/requests"; grep -o 'told .*' "$work/$1.out" | sort -u; } | tr '\n' ' ')
	if [ "$seen" = "$2" ]; then
		echo "ok   $1: $seen"
	else
		echo "FAIL $1: $seen ($2expected)"
		failed=1
	fi
}
check attribute "a-self "
check sandbox "a-self "
check none ""
check nested "a-self b-self "
check free "a-other a-self "
check script "nonce "
check report "a-other a-self told report img-src "
check later "a-other a-self "
check itself "a-self "
check parent "a-self "
if [ "$failed" -eq 0 ]; then
	echo "browser-data-frame-policy-host-test: PASS"
	exit 0
fi
echo "browser-data-frame-policy-host-test: FAIL"
exit 1
