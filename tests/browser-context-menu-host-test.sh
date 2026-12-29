#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-context-menu-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-context-menu-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# The pages of a frame of another origin, which runs in an agent of its own, are
# served over HTTP by two servers on this host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-context-menu}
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
    -Iapps/keiland/include -I. tests/browser-context-menu-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
    { echo "FAIL (build)"; exit 1; }
timeout 300 /usr/bin/python3 -I - "$out" <<'PY'
import functools
import http.server
import subprocess
import sys
import threading

work = sys.argv[1]


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


# Two origins: the page's and its frame's.
handler = functools.partial(Quiet, directory=work)
servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
page_port, frame_port = (server.server_port for server in servers)


def write(name, text):
    style = "<style>@font-face{font-family:W;src:url(web.ttf)}*{margin:0;padding:0;border:0}body{font:16px/20px W}</style>"
    with open(work + "/" + name, "w") as out:
        out.write("<!DOCTYPE html><meta charset=utf-8>" + style + text)


write("remote-frame.html",
      "<p id=q>inner words here</p><script>getSelection().setBaseAndExtent(q.firstChild,0,q.firstChild,5);console.log('F READY')</script>")
write("remote.html",
      '<iframe src="http://127.0.0.1:%d/remote-frame.html" style="display:block;position:absolute;left:0;top:340px;width:400px;height:40px"></iframe>' % frame_port)
sys.exit(subprocess.call([work + "/test", work, "http://127.0.0.1:%d/remote.html" % page_port]))
PY
