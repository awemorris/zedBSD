#!/bin/sh
# Checks, on the Linux host, what window.stop() does to the scripts still
# being fetched: each one hears error in a task of its own and never runs; a
# parsed document stopped before its load is complete and never hears load;
# one that loaded already is left as it is; a frame stops only its own
# document's scripts; and a document written afterwards loads.
# Last line: browser-window-stop-scripts-host-test: PASS or FAIL.
#   sh tests/browser-window-stop-scripts-host-test.sh [WORK_DIR]
# BROWSER is the browser to run (build/browser-linux/bin/browser).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-window-stop-scripts-host-test
work=${1:-$root/build/tmp/browser-window-stop-scripts}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, time

HEAD = b'<!DOCTYPE html><meta charset="utf-8"><script>function log(t) { console.log("EV:" + t); }\n' \
       b'function slow(tag) { var s = document.createElement("script"); s.src = "/slow.js?" + tag;\n' \
       b'  s.onload = function () { log(tag + ":onload"); }; s.onerror = function () { log(tag + ":onerror"); };\n' \
       b'  document.head.appendChild(s); log(tag + ":appended"); }\n' \
       b'addEventListener("load", function () { log("load:" + document.readyState); });</script>'

PAGES = {
    '/dcl': HEAD + b'<script>document.addEventListener("DOMContentLoaded", function () {\n'
            b'log("dcl:" + document.readyState); slow("slow"); log("calling:" + document.readyState);\n'
            b'window.stop(); log("called:" + document.readyState); });</script>',
    '/dcl-held': HEAD + b'<img src="/slow.png"><script>document.addEventListener("DOMContentLoaded", function () {\n'
            b'slow("slow"); setTimeout(function () { window.stop(); log("called:" + document.readyState); }, 50); });</script>',
    '/after-load': HEAD + b'<script>addEventListener("load", function () { setTimeout(function () {\n'
            b'slow("late"); window.stop(); log("called:" + document.readyState); }, 10); });</script>',
    '/parse': HEAD + b'<script>slow("parse"); window.stop(); log("called:" + document.readyState);</script>',
    '/frame': HEAD + b'<script>addEventListener("message", function (e) { log(e.data); });\n'
            b'slow("parent");</script><iframe src="/child"></iframe>',
    '/child': b'<!DOCTYPE html><script>function say(t) { parent.postMessage(t, "*"); }\n'
            b'document.addEventListener("DOMContentLoaded", function () {\n'
            b'var s = document.createElement("script"); s.src = "/slow.js?child";\n'
            b's.onload = function () { say("child:onload"); }; s.onerror = function () { say("child:onerror"); };\n'
            b'document.head.appendChild(s); window.stop(); say("child:called:" + document.readyState); });</script>',
    '/written': HEAD + b'<script>document.addEventListener("DOMContentLoaded", function () {\n'
            b'window.stop(); setTimeout(function () { document.open();\n'
            b'document.write("<script>addEventListener(\'load\', function () { console.log(\'EV:written:load\'); });<\\/script>");\n'
            b'document.close(); }, 10); });</script>',
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/slow.js':
            time.sleep(0.4)
            tag = self.path.split('?')[1] if '?' in self.path else ''
            body = ('console.log("EV:%s:ran");\n' % tag).encode()
            kind = 'text/javascript'
        elif path == '/slow.png':
            time.sleep(1.0)
            body = b''
            kind = 'image/png'
        elif path in PAGES:
            body = PAGES[path]
            kind = 'text/html'
        else:
            self.send_error(404)
            return
        try:
            self.send_response(200)
            self.send_header('Content-Type', kind)
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % server.server_port
browser = sys.argv[1]

CASES = [
    ('dcl', ['dcl:interactive', 'slow:appended', 'calling:interactive', 'called:complete', 'slow:onerror']),
    ('dcl-held', ['slow:appended', 'called:complete', 'slow:onerror']),
    ('after-load', ['load:complete', 'late:appended', 'called:complete', 'late:onerror']),
    ('parse', ['parse:appended', 'called:complete', 'parse:onerror']),
    ('frame', ['parent:appended', 'child:called:complete', 'child:onerror', 'parent:ran', 'parent:onload', 'load:complete']),
    ('written', ['written:load']),
]

bad = 0
for label, expected in CASES:
    # Run in the background loading only: a plain --run reads each script at once, before anything could stop it.
    for extra in (['--async'], ['--threads']):
        command = [browser, '--run', '--settle-ms=2000'] + extra + [base + '/' + label]
        result = subprocess.run(command, capture_output=True, text=True, errors='replace', timeout=60)
        out = result.stdout + result.stderr
        got = [line.strip()[3:] for line in out.splitlines() if line.strip().startswith('EV:')]
        # The frame's and its parent's lines come from two documents, whose order between each other is not fixed.
        if label == 'frame':
            same = sorted(got) == sorted(expected)
        else:
            same = got == expected
        name = label + ' ' + extra[0]
        if result.returncode == 0 and same:
            print('PASS ' + name)
        else:
            print('FAIL %s: %s (want %s)' % (name, got, expected))
            bad += 1
server.shutdown()
sys.exit(1 if bad else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
