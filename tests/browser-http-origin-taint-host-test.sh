#!/bin/sh
# Links tests/browser-http-origin-taint-host-test.c against libbrowser objects
# and verifies Origin header tainting and body header stripping on POST -> 307
# (tainting redirect) -> 303.
# Last line: browser-http-origin-taint-host-test: PASS or FAIL.
#   sh tests/browser-http-origin-taint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${BUILD_DIR:-build/browser-linux}
library=$build/lib/libbrowser.so
name=browser-http-origin-taint-host-test
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-http-taint.XXXXXX") || exit 1
	cleanup_work=1
fi

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command)"; exit 1; }
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra $heap_flags -I. -Iapps/keiland/include -I$build/include -Iuserland/desktop/libbrowser"
sanitize=
if [ "${SANITIZE:-0}" = 1 ]; then
	sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
fi
objects=
libraries=
for word in $link; do
	case $word in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

# shellcheck disable=SC2086
${CC:-cc} $flags -Werror $sanitize tests/browser-http-origin-taint-host-test.c $objects $libraries -o "$work/test" || {
	echo "$name: FAIL (build)"
	[ "$cleanup_work" -eq 1 ] && rm -rf "$work"
	exit 1
}

cat > "$work/server.py" <<'PY'
import http.server, sys, threading

ports_file = sys.argv[1]
ports = {}

def make_handler(role):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass
        def do_POST(self):
            n = int(self.headers.get('Content-Length') or '0')
            if n > 0:
                self.rfile.read(n)
            if role == 'B' and self.path == '/hop1':
                self.send_response(307)
                self.send_header('Location', 'http://127.0.0.1:%d/hop2' % ports['C'])
                self.send_header('Access-Control-Allow-Origin', '*')
                self.end_headers()
                return
            if role == 'C' and self.path == '/hop2':
                self.send_response(303)
                self.send_header('Location', 'http://127.0.0.1:%d/final' % ports['C'])
                self.send_header('Access-Control-Allow-Origin', '*')
                self.end_headers()
                return
            self.send_response(404)
            self.end_headers()
        def do_GET(self):
            if role == 'C' and self.path == '/final':
                orig = self.headers.get('Origin')
                ct = self.headers.get('Content-Type')
                cl = self.headers.get('Content-Length')
                ok = (orig == 'null' and ct is None and cl is None)
                body = b'OK' if ok else ('BAD orig=%r ct=%r cl=%r' % (orig, ct, cl)).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/plain')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_response(404)
            self.end_headers()
    return H

srvC = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler('C'))
ports['C'] = srvC.server_address[1]
threading.Thread(target=srvC.serve_forever, daemon=True).start()
srvB = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler('B'))
ports['B'] = srvB.server_address[1]
with open(ports_file, 'w') as pf:
    pf.write('%d\n' % ports['B'])
srvB.serve_forever()
PY

ports_file="$work/ports"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$ports_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true; [ "$cleanup_work" -eq 1 ] && rm -rf "$work"' EXIT INT TERM

i=0
while [ ! -s "$ports_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$ports_file" ] || { echo "$name: FAIL (server)"; exit 1; }
portB=$(cat "$ports_file")
timeout 60 "$work/test" "http://127.0.0.1:$portB/hop1" "http://127.0.0.1:1"
