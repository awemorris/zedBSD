#!/bin/sh
# Checks the text of a 205 response as fetch and XMLHttpRequest tell it
# (statusText), next to those of 204 and 206.
# Last line: browser-status-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-status-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-status-text}
name=browser-status-text-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" <<'PY'
import http.server, subprocess, sys, threading

PAGE = b'''<!DOCTYPE html><meta charset=utf-8><script>
(async () => {
	for (const status of [204, 205, 206]) {
		const response = await fetch('/status/' + status);
		console.log('GOT fetch ' + response.status + ' ' + response.statusText);
		await new Promise(done => {
			const request = new XMLHttpRequest();
			request.open('GET', '/status/' + status);
			request.onloadend = () => { console.log('GOT xhr ' + request.status + ' ' + request.statusText); done(); };
			request.send();
		});
	}
	console.log('GOT made ' + JSON.stringify(new Response(null, { status: 205 }).statusText));
})();
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		if self.path.startswith('/status/'):
			self.send_response(int(self.path[8:]))
			body = b''
		else:
			self.send_response(200)
			body = PAGE
		self.send_header('Content-Type', 'text/html')
		self.send_header('Content-Length', str(len(body)))
		self.end_headers()
		self.wfile.write(body)

	def log_message(self, *args):
		pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([sys.argv[1], '--run', '--settle-ms=1500', 'http://127.0.0.1:%d/' % server.server_port],
	stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
text = result.stdout.decode('utf-8', 'replace')
got = [line.split('GOT ', 1)[1].strip() for line in text.splitlines() if 'GOT ' in line]
want = []
for status, words in ((204, 'No Content'), (205, 'Reset Content'), (206, 'Partial Content')):
	want += ['fetch %d %s' % (status, words), 'xhr %d %s' % (status, words)]
# A response a script makes has the text its script gives it, and no other.
want.append('made ""')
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
