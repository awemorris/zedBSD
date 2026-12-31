#!/bin/sh
# Checks that the documents in iframes that are there already hear of a new
# color scheme and of the window's full screen (matchMedia's change events and
# the styles of their media queries): iframes of the page's origin, of another
# origin, which run in agents of their own, not displayed ones, and iframes
# inside each; and that an iframe made in the full screen starts with both.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-frame-environment-host-test.c against it, from the top of the
# tree.  Last line: browser-frame-environment-host-test: PASS or FAIL.
#   sh tests/browser-frame-environment-host-test.sh [WORK_DIR]
# LIB_DIR gives a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-frame-environment-host-test
out=${1:-$root/build/tmp/browser-frame-environment}
mkdir -p "$out" || exit 1
out=$(cd "$out" && pwd)
lib=${LIB_DIR:-build/browser-linux/lib}
if [ -z "${LIB_DIR:-}" ]; then
	make -f apps/browser/linux/Makefile -j2 browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$(cd "$lib" && pwd)" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$out" <<'PY'
import http.server, subprocess, sys, threading, urllib.parse

work = sys.argv[1]

# A document: its name, what it sees at first and at each change, and its own iframes (name, URL, style).
PAGE = '''<!DOCTYPE html><meta charset=utf-8><style>
p { color: rgb(1, 1, 1); } @media (prefers-color-scheme: dark) { p { color: rgb(2, 2, 2); } }
p { opacity: 1; } @media (display-mode: fullscreen) { p { opacity: 0.5; } }
</style><body><p id=p>text</p>%s<script>
const dark = matchMedia('(prefers-color-scheme: dark)'), full = matchMedia('(display-mode: fullscreen)');
const say = why => console.log('ENV %s ' + why + ' dark=' + dark.matches + ' full=' + full.matches + ' ' + getComputedStyle(p).color + ' ' + getComputedStyle(p).opacity);
dark.onchange = () => say('scheme');
full.onchange = () => { say('display'); if ('%s' == 'top' && full.matches) { const late = document.createElement('iframe'); late.src = '%s'; document.body.append(late); } };
say('made');
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		path = urllib.parse.urlparse(self.path).path.strip('/')
		here, there = ('http://127.0.0.1:%d/' % port for port in ports)
		frames = {
			'top': [('same', here + 'same', ''), ('none', here + 'none', 'display:none'), ('other', there + 'other', ''), ('away', there + 'away', 'display:none')],
			'same': [('inner', here + 'inner', '')],
			'other': [('within', there + 'within', '')],
		}.get(path, [])
		body = (PAGE % (''.join('<iframe id=%s src="%s" style="%s"></iframe>' % frame for frame in frames), path, path, there + 'late')).encode()
		self.send_response(200)
		self.send_header('Content-Type', 'text/html')
		self.send_header('Content-Length', str(len(body)))
		self.end_headers()
		self.wfile.write(body)

	def log_message(self, *args):
		pass

servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
ports = [server.server_port for server in servers]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
sys.exit(subprocess.run([work + '/test', 'http://127.0.0.1:%d/top' % ports[0]], timeout=120).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
