#!/bin/sh
# Checks the URLs a securitypolicyviolation event tells of, in a page and in
# workers: documentURI without its fragment, sourceFile without its fragment
# and its query, and only the scheme of a blob: or data: URL in both.
# Last line: browser-violation-urls-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-violation-urls-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-violation-urls}
name=browser-violation-urls-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" <<'PY'
import http.server, subprocess, sys, threading

# The worker's script: the eval its policy refuses is told by the event.
WORKER = b'''self.addEventListener('securitypolicyviolation', e => postMessage('worker ' + location.protocol + ' ' + e.sourceFile + ' ' + e.documentURI + ' ' + e.lineNumber));
try { eval('1'); } catch (e) { }'''

PAGE = b'''<!DOCTYPE html><meta charset=utf-8><script>
document.addEventListener('securitypolicyviolation', e => console.log('GOT page ' + e.sourceFile + ' ' + e.documentURI + ' ' + e.lineNumber));
</script><script src="/script.js?q=1#h"></script><script>
try { eval('1'); } catch (e) { }
const text = `''' + WORKER + b'''`;
for (const url of ['/worker.js?q=1#h', URL.createObjectURL(new Blob([text])), 'data:text/javascript,' + encodeURIComponent(text)])
	new Worker(url).onmessage = e => console.log('GOT ' + e.data);
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		kind, body = 'text/javascript', WORKER
		if self.path.startswith('/page'):
			kind, body = 'text/html', PAGE
		elif self.path.startswith('/script'):
			body = b"try { eval('1'); } catch (e) { }"
		self.send_response(200)
		self.send_header('Content-Type', kind)
		self.send_header('Content-Security-Policy', "script-src 'self' 'unsafe-inline' blob: data:")
		self.send_header('Content-Length', str(len(body)))
		self.end_headers()
		self.wfile.write(body)

	def log_message(self, *args):
		pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
here = 'http://127.0.0.1:%d' % server.server_port
result = subprocess.run([sys.argv[1], '--run', '--async', '--threads', '--settle-ms=2000', here + '/page?p=1#x'],
	stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
text = result.stdout.decode('utf-8', 'replace').replace(here, 'HERE')
got = sorted(line.split('GOT ', 1)[1].strip() for line in text.splitlines() if 'GOT ' in line)
want = ['page HERE/page HERE/page?p=1 4', 'page HERE/script.js HERE/page?p=1 1',
	'worker blob: blob blob 2', 'worker data: data data 2', 'worker http: HERE/worker.js HERE/worker.js?q=1 2']
if got != want:
	print(' got ', got)
	print(' want', want)
	sys.exit(1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
