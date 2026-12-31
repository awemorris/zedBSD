#!/bin/sh
# Small details of pages, one short page each: the page logs lines with t(), which are compared with the ones expected
# (the lines of browser-page-details-cases.txt that start with "= ", as Chromium logs them).
# A case named "@@ name http" is served by a server of the test, with the files after "%% file"; ?delay=MS holds an answer back.
# Last line: browser-page-details-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-page-details-host-test.sh [WORK_DIR [CASE...]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=$root/build/tmp/browser-page-details
if [ $# -gt 0 ]; then
	work=$1
	shift
fi
name=browser-page-details-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" tests/browser-page-details-cases.txt "$@" <<'PY'
import functools
import http.server
import os
import re
import subprocess
import sys
import threading
import time

HEAD = """<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:16px monospace}</style><body><script>
function t() { console.log('T ' + [].slice.call(arguments).join(' ')); }
function $(id) { return document.getElementById(id); }
function box(id) { var r = $(id).getBoundingClientRect(); return [r.x, r.y, r.width, r.height].map(Math.round).join(','); }
function css(id, name, part) { return getComputedStyle($(id), part)[name]; }
function why(f) { try { return String(f()); } catch (e) { return e.name; } }
</script>
"""

class Server(http.server.SimpleHTTPRequestHandler):
	def log_message(self, *args):
		pass

	def do_GET(self):
		held = re.search(r'[?&]delay=(\d+)', self.path)
		if held:
			time.sleep(int(held[1]) / 1000)
		super().do_GET()


browser, work, path = sys.argv[1:4]
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Server, directory=work))
server.handle_error = lambda *request: None  # a request the ended browser left
threading.Thread(target=server.serve_forever, daemon=True).start()
only = sys.argv[4:]
cases = []
for line in open(path, encoding='utf-8'):
	if line.startswith('# ') or line == '#\n':
		continue
	if line.startswith('@@ '):
		cases.append((line[3:].strip(), [], []))
	elif line.startswith('= '):
		cases[-1][2].append(line[2:].rstrip())
	elif cases:
		cases[-1][1].append(line)

bad = 0
for case, html, want in cases:
	if only and case.split(' ')[0] not in only:
		continue
	case, _, served = case.partition(' ')
	parts = re.split(r'(?m)^%% (.*)\n', ''.join(html))
	os.makedirs(work + '/' + case, exist_ok=True)
	page = work + '/' + case + '/index.html'
	with open(page, 'w', encoding='utf-8') as f:
		f.write(HEAD + parts[0])
	for name, text in zip(parts[1::2], parts[2::2]):
		with open(work + '/' + case + '/' + name, 'w', encoding='utf-8') as f:
			f.write(text)
	if served:
		page = 'http://127.0.0.1:%d/%s/index.html' % (server.server_address[1], case)
	try:
		out = subprocess.run([browser, '--run'] + (['--async', '--settle-ms=1000'] if served else ['--settle-ms=300']) + [page], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30).stdout
	except subprocess.TimeoutExpired:
		out = b'T (timed out)'
	got = [line[line.index('T ') + 2:].rstrip() for line in out.decode('utf-8', 'replace').split('\n') if 'T ' in line]
	if got != want:
		bad += 1
		print('NG', case)
		print('  got: ', got)
		print('  want:', want)
print(len(cases), 'cases,', bad, 'differ')
sys.exit(1 if bad else 0)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
