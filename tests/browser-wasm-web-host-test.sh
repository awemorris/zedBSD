#!/bin/sh
# Checks WebAssembly in a window and in a Worker served on 127.0.0.1 (python3),
# with BROWSER_WASM=1, on the Linux host.  Under each Content-Security-Policy,
# tests/browser-wasm/web-csp.js checks which calls compile bytes, the
# CompileError of a refused one, and the violation events; the console's line
# of a violation is checked here.  The environment's VM_GC_MOVE and
# VM_GC_BODIES are passed on to every run.  The files in WORK_DIR are written
# over, and none is removed.
# Last line: browser-wasm-web-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-wasm-web-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-${TMPDIR:-$root/build/tmp}/browser-wasm-web}
name=browser-wasm-web-host-test
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

fail() {
	echo "FAIL: $1"
	failures=$((failures + 1))
}

# The server and one run of the browser.  The arguments are the browser, the
# script, the page (p or w), the case, and the headers to send as csp=TEXT or
# ro=TEXT (Report-Only).  /p loads the script and /w runs it in a Worker; the
# headers are on the page /p, or on the Worker's script.
cat >"$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, urllib.parse

browser, script, page, case = sys.argv[1:5]
headers = [argument.split('=', 1) for argument in sys.argv[5:]]
with open(script, 'rb') as source:
    code = source.read()

P = b'<!DOCTYPE html><html><body><script src="/web-csp.js"></script></body></html>'
W = (b'<!DOCTYPE html><html><body><script>var worker = new Worker("/web-csp.js" + location.search);'
     b'worker.onmessage = function (event) { console.log(event.data); };'
     b'worker.onerror = function (event) { console.log("WASMWEB FAIL worker " + event.message); };</script></body></html>')

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qsl(url.query, keep_blank_values=True)
        kind, status, extra = 'text/html', 200, []
        if url.path == '/p':
            body, extra = P, query
        elif url.path == '/w':
            body = W
        elif url.path == '/web-csp.js':
            kind, body, extra = 'text/javascript', code, query
        elif url.path == '/frame':
            body = b'<!DOCTYPE html><html><body></body></html>'
        else:
            status, body = 404, b''
        try:
            self.send_response(status)
            self.send_header('Content-Type', kind)
            for key, value in extra:
                if key == 'csp':
                    self.send_header('Content-Security-Policy', value)
                elif key == 'ro':
                    self.send_header('Content-Security-Policy-Report-Only', value)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
query = urllib.parse.urlencode([('case', case)] + [(key, value) for key, value in headers])
address = 'http://127.0.0.1:%d/%s?%s' % (server.server_address[1], page, query)
run = subprocess.run([browser, '--run', '--settle-ms=60000', '--threads', address], capture_output=True, text=True, errors='replace', timeout=300)
sys.stdout.write(run.stdout)
sys.stderr.write(run.stderr)
sys.exit(run.returncode)
PY

# Judges one run: the case, the page (p or w), the number of checks, then the
# headers.  Leaves the run's output in $log.
run() {
	case_name=$1
	page=$2
	count=$3
	shift 3
	log=$work/$case_name-$page.log
	BROWSER_WASM=1 BROWSER_WORKER=1 timeout 400 "$python" -I "$work/run.py" "$browser" \
	    "$root/tests/browser-wasm/web-csp.js" "$page" "$case_name" "$@" >"$log" 2>&1
	status=$?
	fails=$(grep -c 'WASMWEB FAIL ' "$log")
	passes=$(grep -c 'WASMWEB PASS ' "$log")
	done_lines=$(grep -c 'WASMWEB DONE' "$log")
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$passes" -ne "$count" ] || [ "$done_lines" -ne 1 ]; then
		fail "$case_name $page (status $status, $passes of $count passed, $fails failed, done $done_lines)"
		grep 'WASMWEB FAIL ' "$log" | head -8
	else
		echo "ok: $case_name $page ($passes checks)"
	fi
}

# One case in a window (17 checks) and in a Worker (14 checks): the case, then the headers.
both() {
	case_name=$1
	shift
	run "$case_name" p 17 "$@"
	run "$case_name" w 14 "$@"
}

both none
both image "csp=img-src 'self'"
both self "csp=script-src 'self'"
both inline "csp=script-src 'self' 'unsafe-inline'"
both fallback "csp=default-src 'self'"
both sample "csp=script-src 'self' 'report-sample'"
both wasm "csp=script-src 'self' 'wasm-unsafe-eval'"
both mixed "csp=script-src 'self' 'WASM-unsafe-EVAL'"
both unsafe "csp=script-src 'self' 'unsafe-eval'"
both two "csp=script-src 'self' 'wasm-unsafe-eval'" "csp=script-src 'self'"
both report "ro=script-src 'self'"
both trusted "csp=require-trusted-types-for 'script'; script-src 'self' 'wasm-unsafe-eval'"

# The console's line of a violation: with the directive that stood in, and of a policy that only reports.
told="Compiling or instantiating a WebAssembly module violates the following Content Security policy directive because 'unsafe-eval' is not an allowed source of script:"
if grep -qF "$told \"default-src 'self'\". Note that 'script-src' was not explicitly set, so 'default-src' is used as a fallback. The action has been blocked." "$work/fallback-p.log"; then
	echo "ok: console blocked"
else
	fail "console blocked"
fi
if grep -qF "$told \"script-src 'self'\". The policy is report-only, so the violation has been logged but no further action has been taken." "$work/report-p.log"; then
	echo "ok: console report-only"
else
	fail "console report-only"
fi

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL ($failures)"
fi
[ "$failures" -eq 0 ]
