#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-drag-element-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-drag-element-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-drag-element}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
if [ -n "${LIB_DIR:-}" ]; then
    lib=$LIB_DIR
else
    lib=build/browser-linux/lib
    make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
        { echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
case $lib in
/*) ;;
*) lib=$PWD/$lib ;;
esac
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/web.ttf" || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${TEST_CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-drag-element-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
    { echo "FAIL (build)"; exit 1; }
# Two servers of the test's directory: the page's origin, and another for the frame of another agent.
exec /usr/bin/python3 -I - "$out" <<'PY'
import http.server, subprocess, sys, threading

work = sys.argv[1]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
sys.exit(subprocess.call(['timeout', '300', work + '/test', work] + [str(server.server_port) for server in servers]))
PY
