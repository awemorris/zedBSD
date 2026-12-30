#!/bin/sh
# Checks on the Linux host that a frame of another origin, which runs in an agent of its own (--threads), that
# points the top window at the page's own URL with a fragment moves the page there and does not load it again,
# and that any other URL is loaded.  Last line: browser-top-fragment-remote-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-top-fragment-remote-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-top-fragment-remote-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

"$python" -I - "$browser" <<'PY'
import subprocess
import sys
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

browser = sys.argv[1]
name = "browser-top-fragment-remote-host-test"
failures = 0
requests = []

# The page: it says what it hears, and asks the frame inside for one move after another.
PAGE = """<!DOCTYPE html><body style="margin:0;height:4000px"><p id=q style="position:absolute;top:900px;margin:0">q</p>
<p id=r style="position:absolute;top:1200px;margin:0">r</p><script>
var said = [], steps = ['href #q', 'href #q', 'replace #r', 'link #q', 'prevent #r', 'load'], at = -1, h;
addEventListener('hashchange', function () { said.push('hash ' + location.hash + ' y' + Math.round(scrollY)); });
function next() {
  if (at >= 0) console.log(steps[at] + ' | [' + said.join('; ') + '] at ' + location.hash + ' hl ' + (history.length - h));
  at++;
  said = [];
  h = history.length;
  if (at === steps.length) return;
  if (steps[at].indexOf('prevent') === 0)
    navigation.addEventListener('navigate', function (e) { e.preventDefault(); }, { once: true });
  document.querySelector('iframe').contentWindow.postMessage([steps[at], location.href.split('#')[0]], '*');
  if (steps[at] !== 'load') setTimeout(next, 500);
}
console.log('doc ' + location.search);
</script><iframe src="http://localhost:%PORT%/frame.html" style="position:fixed;top:0"
 onload="if (location.search !== '?done') setTimeout(next, 300)"></iframe>"""

FRAME = """<!DOCTYPE html><a id=a target=_top>a</a><script>
onmessage = function (e) {
  var step = e.data[0].split(' '), url = e.data[1] + (step[1] || '');
  if (step[0] === 'href' || step[0] === 'prevent') top.location.href = url;
  if (step[0] === 'replace') top.location.replace(url);
  if (step[0] === 'link') { a.href = url; a.click(); }
  if (step[0] === 'load') top.location.href = url.replace(/\\?.*/, '?done#q');
};
</script>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        if address.path == "/page.html":
            requests.append(address.query)
        body = (PAGE if address.path == "/page.html" else FRAME).replace("%PORT%", str(second.server_port)).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)


# Two origins: the page's, and the frame's.
first = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first, second):
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()

want = [
    "doc ?start",
    "href #q | [hash #q y900] at #q hl 1",
    "href #q | [] at #q hl 1",
    "replace #r | [hash #r y1200] at #r hl 0",
    "link #q | [hash #q y900] at #q hl 1",
    "prevent #r | [] at #q hl 0",
    "doc ?done",
]
done = subprocess.run([browser, "--run", "--async", "--threads", "--follow=3", "--settle-ms=6000", "--width=800", "--height=600",
                       "http://127.0.0.1:%d/page.html?start" % first.server_port],
                      capture_output=True, text=True, errors="replace", timeout=100)
got = [line for line in done.stdout.splitlines() if line.startswith(("doc ", "href ", "replace ", "link ", "prevent "))]
if done.returncode != 0:
    print("FAIL: exit %d %s" % (done.returncode, done.stderr[-600:]))
    failures += 1
if got != want:
    print("FAIL: the page said\n    " + "\n    ".join(got) + "\n  want\n    " + "\n    ".join(want))
    failures += 1
if requests != ["start", "done"]:
    print("FAIL: the page was asked for as %s" % requests[:8])
    failures += 1

first.shutdown()
second.shutdown()
print(name + ": " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
