#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-library-ask-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-library-ask-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# The pages are served over HTTP by two servers on this host, with a frame of
# the page's origin and one of another origin.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-library-ask}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
if [ -n "${LIB_DIR:-}" ]; then
    lib=$LIB_DIR
else
    lib=build/browser-linux/lib
    make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" all >"$out/make.log" 2>&1 ||
        { echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
case $lib in
/*) ;;
*) lib=$PWD/$lib ;;
esac
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${TEST_CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-library-ask-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
    { echo "FAIL (build)"; exit 1; }
timeout 600 /usr/bin/python3 -I - "$out" <<'PY'
import functools
import http.server
import subprocess
import sys
import threading

work = sys.argv[1]


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


# Two origins: the page's and the other frame's.
handler = functools.partial(Quiet, directory=work)
servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
page_port, frame_port = (server.server_port for server in servers)


def write(name, text):
    style = "<style>*{margin:0;padding:0;border:0}body{font:16px/20px monospace}"
    style += "a,p,input,iframe{display:block;position:absolute;left:0;width:400px;height:20px}</style>"
    with open(work + "/" + name, "w") as out:
        out.write("<!DOCTYPE html><meta charset=utf-8>" + style + text)


keys = ('<script>var cancelKeys=false;'
        'addEventListener("keydown",function(e){if(cancelKeys)e.preventDefault()});'
        'addEventListener("keyup",function(kev){'
        'if(kev.key.indexOf("eval:")===0)console.log("R "+eval(kev.key.substring(5)))},true);</script>')
links = ('<a style="top:0" href="#x">fragment</a>'
         '<a style="top:40px" href="second.html">second</a>'
         '<input style="top:80px">')
write("frame.html", "<p>other words</p>")
write("page.html",
      links + '<iframe src="http://127.0.0.1:%d/frame.html" style="top:480px;height:40px"></iframe>' % frame_port + keys)
write("plain.html", links + keys)
write("second.html", "<title>Second</title><p>second page</p>" + keys)
write("third.html", "<title>Third</title><p>third page</p>" + keys)
write("onload.html", '<script>onload=function(){location.replace("third.html")}</script>' + keys)
sys.exit(subprocess.call([work + "/test", "http://127.0.0.1:%d/" % page_port]))
PY
