#!/bin/sh
# Checks what window.onerror is told of a script that declares a name already
# taken (let undefined): the whole message, the URL and the script's first
# place, for a script of the page, one a script adds, a data: URL's and a file
# of the page's own origin; and only "Script error." for a file of another
# origin, of that error and of one the parser finds.
# Last line: browser-redeclared-error-message-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-redeclared-error-message-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-redeclared-error-message}
name=browser-redeclared-error-message-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Serves the page from one port and the other origin's files from a second, and runs the browser on it.
cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

TAKEN = b"let undefined = 1;"
BROKEN = b"var ;"

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind = "text/javascript"
        if self.path == "/page.html":
            kind = "text/html"
            body = PAGE.replace("OTHER", "http://127.0.0.1:%d" % other.server_port).encode()
        elif self.path.startswith("/taken"):
            body = TAKEN
        elif self.path.startswith("/broken"):
            body = BROKEN
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

PAGE = """<!DOCTYPE html><script>
onerror = function (message, url, line, column, error) {
	console.log('REPORT', message, '|' + String(url).split('/').pop(), line, column, error && error.name);
	return true;
};
function add(set) {
	const script = document.createElement('script');
	set(script);
	document.head.appendChild(script);
}
</script>
<script>let undefined = 1;</script>
<script>add(s => s.textContent = 'let undefined = 1;')</script>
<script>var other = 1; let undefined;</script>
<script src="data:text/javascript,let undefined;"></script>
<script src="taken-own.js"></script>
<script src="OTHER/taken-other.js"></script>
<script src="OTHER/broken-other.js"></script>
"""

page = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (page, other):
    threading.Thread(target=server.serve_forever, daemon=True).start()
done = subprocess.run([sys.argv[1], "--run", "--settle-ms=500", "http://127.0.0.1:%d/page.html" % page.server_port],
    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
sys.stdout.buffer.write(done.stdout)
PY

cat > "$work/want" <<'WANT'
REPORT Uncaught SyntaxError: Identifier 'undefined' has already been declared |page.html 12 9 SyntaxError
REPORT Uncaught SyntaxError: Identifier 'undefined' has already been declared |page.html 1 1 SyntaxError
REPORT Uncaught SyntaxError: Identifier 'undefined' has already been declared |page.html 14 9 SyntaxError
REPORT Uncaught SyntaxError: Identifier 'undefined' has already been declared |javascript,let undefined; 1 1 SyntaxError
REPORT Uncaught SyntaxError: Identifier 'undefined' has already been declared |taken-own.js 1 1 SyntaxError
REPORT Script error. | 0 0 null
REPORT Script error. | 0 0 null
WANT
timeout 90 /usr/bin/python3 -I "$work/run.py" "$browser" > "$work/out" 2>&1
grep '^REPORT' "$work/out" > "$work/actual"
if diff "$work/want" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
