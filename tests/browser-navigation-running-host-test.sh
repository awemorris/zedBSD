#!/bin/sh
# Checks a navigation the program asks for while a page's script runs (an
# address typed, a step back, a reload): the script ends by itself before the
# page is asked to be left, and one that does not end is stopped.  Builds
# libbrowser for the Linux host (apps/browser/linux/Makefile), runs a local
# server and tests/browser-navigation-running-host-test.c against both.
# Last line: browser-navigation-running-host-test: PASS or FAIL.
#   sh tests/browser-navigation-running-host-test.sh [WORK_DIR]
# ENGINE=DIR takes a library already built there; with CFLAGS of a sanitizer
# it is one built with the same (MIKUSCAPE_LINUX_SANITIZE).
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-navigation-running}
name=browser-navigation-running-host-test
mkdir -p "$work" || exit 1

# The library: the one given, or the tree's own.
engine=${ENGINE:-}
if [ -z "$engine" ]; then
	engine=$root/build/browser-linux
	make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser > "$work/make.log" 2>&1 ||
	    { echo "$name: FAIL (libbrowser build, see $work/make.log)"; exit 1; }
fi
lib=$(cd "$engine/lib" && pwd) || { echo "$name: FAIL (no library)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-navigation-running-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/test" ||
    { echo "$name: FAIL (build)"; exit 1; }

# The server: /work's query says how long its script runs.
cat > "$work/run.py" <<'PY'
import http.server
import subprocess
import sys
import threading
import time

WORK = b'''<!DOCTYPE html><meta charset="utf-8"><title>work</title><script>
var kind = location.search.slice(1);
function busy(ms) { var end = performance.now() + ms; while (performance.now() < end) ; }
addEventListener('beforeunload', function () { console.log('BEFOREUNLOAD'); });
addEventListener('pagehide', function () { console.log('PAGEHIDE'); });
setTimeout(function () {
	var request;
	console.log('BEGIN');
	if (kind === 'wait') {
		request = new XMLHttpRequest();
		request.open('GET', '/late', false);
		request.send();
	}
	fetch('/soon').then(function () { console.log('FETCHED'); });
	setTimeout(function () { console.log('TIMER'); }, 50);
	Promise.resolve().then(function () { console.log('MICROTASK'); });
	try { busy(kind === 'ever' ? 1e9 : 400); } finally { console.log('FINALLY'); }
	console.log('END');
}, 100);
</script>'''

HTML = ('Content-Type', 'text/html; charset=utf-8')


class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, status, headers, body):
        self.send_response(status)
        for key, value in headers:
            self.send_header(key, value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def do_GET(self):
        path = self.path.partition('?')[0]
        if path == '/work':
            self.answer(200, [HTML], WORK)
        elif path == '/frame':
            self.answer(200, [HTML], b'<!DOCTYPE html><title>frame</title><iframe src="/work?ever"></iframe>')
        elif path == '/plain':
            self.answer(200, [HTML], b'<!DOCTYPE html><title>plain</title><script>console.log("PLAIN")</script>')
        elif path == '/none':
            self.answer(204, [], b'')
        elif path == '/file':
            self.answer(200, [('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=f.bin')], b'file')
        elif path == '/soon':
            time.sleep(0.7)
            self.answer(200, [('Content-Type', 'text/plain')], b'text')
        elif path == '/late':
            time.sleep(12)
            self.answer(200, [('Content-Type', 'text/plain')], b'text')
        else:
            self.answer(404, [HTML], b'')

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([sys.argv[1], 'http://127.0.0.1:%d' % server.server_address[1]], timeout=400)
sys.exit(result.returncode)
PY
if /usr/bin/python3 -I "$work/run.py" "$work/test"; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
