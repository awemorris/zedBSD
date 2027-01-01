#!/bin/sh
# Checks that a first load stopped before the view showed any page can be reloaded, with a server on the loopback that
# answers late.  Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-stopped-load-host-test.c against it, from the top of the tree.
# Last line: browser-stopped-load-host-test: PASS or FAIL.
#   sh tests/browser-stopped-load-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-stopped-load-host-test
out=${1:-build/tmp/browser-stopped-load}
mkdir -p "$out" || exit 1
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
build=${BUILD:-build/browser-linux}
lib=$build/lib
server=

cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

ZEDBSD_DIRECT_PYTHON=1 make -f apps/browser/linux/Makefile -j"${JOBS:-4}" CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-stopped-load-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (test build)"; exit 1; }

# The server, whose pages come half a second after they were asked for.
: > "$out/port"
/usr/bin/python3 -I - "$out/port" 2>"$out/server.log" <<'PY' &
import http.server
import sys
import time


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"<!DOCTYPE html><title>slow</title><body>slow"
        time.sleep(0.5)
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(sys.argv[1], "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!

port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	if [ -s "$out/port" ]; then
		read -r port < "$out/port"
		break
	fi
	sleep 0.1
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

XDG_DATA_HOME=$out timeout 120 "$out/test" "$port"
