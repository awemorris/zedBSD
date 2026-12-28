#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-control-caret-color-host-test.c against it, from the top of the
# tree, with a server on this machine that holds back the web font of one page.
# Last line: browser-control-caret-color-host-test: PASS or FAIL.
#   sh tests/browser-control-caret-color-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-control-caret-color-host-test
out=${1:-build/tmp/browser-control-caret-color}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
cp userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf "$out/tall.ttf" ||
	{ echo "$name: FAIL (font)"; exit 1; }

# The server: the files of the build directory, the slow font held until the test ends.
cat > "$out/server.py" <<'PY'
import functools, http.server, sys, time

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == '/slow.ttf':
            time.sleep(120)
            return
        super().do_GET()

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=sys.argv[1]))
server.daemon_threads = True
with open(sys.argv[2], 'w') as port:
    port.write(str(server.server_address[1]))
server.serve_forever()
PY
port_file="$out/port"
: >"$port_file"
/usr/bin/python3 -I "$out/server.py" "$out" "$port_file" &
server=$!
tries=0
while [ ! -s "$port_file" ] && [ $tries -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
timeout 120 "$out/test" "$out" "$(cat "$port_file")"
status=$?
kill "$server"
wait "$server" 2>/dev/null
exit $status
