#!/bin/sh
# Checks what an embed hears when object-src refuses its URL: neither load nor
# error, for the first src and for a src changed later, while an object hears
# error, and an embed whose redirect is refused or whose response is missing
# still hears load.
# Last line: browser-embed-refused-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-embed-refused-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-embed-refused}
name=browser-embed-refused-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" <<'PY'
import http.server, subprocess, sys, threading

PAGE = b'''<!DOCTYPE html><meta charset=utf-8><body><script>
let refused = 0;
document.addEventListener('securitypolicyviolation', () => refused++);
function make(tag, name, url) {
	const element = document.createElement(tag);
	element.onload = () => console.log('GOT ' + name + ' load');
	element.onerror = () => console.log('GOT ' + name + ' error');
	element[tag === 'embed' ? 'src' : 'data'] = url;
	document.body.append(element);
	return element;
}
make('embed', 'first', '/no/a.html');
make('object', 'object', '/no/a.html');
make('embed', 'redirect', '/ok/redirect');
make('embed', 'missing', '/ok/missing');
const changed = make('embed', 'changed', '/ok/a.html');
changed.addEventListener('load', () => setTimeout(() => {
	changed.onload = () => console.log('GOT changed load again');
	changed.src = '/no/b.html';
	setTimeout(() => console.log('GOT refused ' + refused), 600);
}, 600), { once: true });
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		status, body = 200, b'<!DOCTYPE html><p>shown'
		if self.path == '/':
			body = PAGE
		elif self.path == '/ok/redirect':
			status, body = 302, b''
		elif self.path == '/ok/missing':
			status = 404
		self.send_response(status)
		if status == 302:
			self.send_header('Location', '/no/a.html')
		if self.path == '/':
			self.send_header('Content-Security-Policy', 'object-src http://127.0.0.1:%d/ok/' % self.server.server_port)
		self.send_header('Content-Type', 'text/html')
		self.send_header('Content-Length', str(len(body)))
		self.end_headers()
		self.wfile.write(body)

	def log_message(self, *args):
		pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([sys.argv[1], '--run', '--async', '--settle-ms=2500', 'http://127.0.0.1:%d/' % server.server_port],
	stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
text = result.stdout.decode('utf-8', 'replace')
got = sorted(line.split('GOT ', 1)[1].strip() for line in text.splitlines() if 'GOT ' in line)
want = ['changed load', 'missing load', 'object error', 'redirect load', 'refused 3']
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
