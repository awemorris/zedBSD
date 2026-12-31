#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-link-tab-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-link-tab-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# The page is served over HTTP, with a frame of its own origin, a sandboxed one
# and one of another origin (a second server on this host).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-link-tab}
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
    -Iapps/keiland/include -I. tests/browser-link-tab-host-test.c \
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
    style = "<style>@font-face{font-family:W;src:url(web.ttf)}*{margin:0;padding:0;border:0}body{font:16px/20px W}"
    style += "a,p,input,iframe{display:block;position:absolute;left:0;width:400px;height:20px;white-space:nowrap}</style>"
    with open(work + "/" + name, "w") as out:
        out.write("<!DOCTYPE html><meta charset=utf-8>" + style + text)


write("frame.html", '<a href="inner.html" style="top:0">frame link</a>')
srcdoc = "<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style><a href=inner.html>frame link</a>"
write("page.html",
      '<a id=l1 href="one.html" style="top:0">one</a>'
      '<a id=l2 href="two.html" target=_blank style="top:40px">two</a>'
      '<a id=l3 href="three.html" download style="top:80px">three</a>'
      '<a id=l4 href="four.html" target="elsewhere" style="top:120px">four</a>'
      '<a id=l5 href="five.html" rel=noreferrer style="top:160px">five</a>'
      '<a id=js href="javascript:window.ran=1" style="top:200px">script</a>'
      '<p style="top:240px">plain words</p>'
      '<a id=l6 href="six.html" style="top:280px">canceled</a>'
      '<input id=cb type=checkbox style="top:320px;width:20px">'
      '<a id=file href="file:///etc/hostname" style="top:360px">local</a>'
      '<iframe srcdoc="' + srcdoc + '" style="top:400px;height:40px"></iframe>'
      '<iframe srcdoc="' + srcdoc + '" sandbox="allow-scripts allow-same-origin" style="top:440px;height:40px"></iframe>'
      '<iframe src="http://127.0.0.1:%d/frame.html" style="top:480px;height:40px"></iframe>' % frame_port +
      '<script>var l6=document.getElementById("l6");'
      'l6.addEventListener("click",function(e){e.preventDefault()});'
      'l6.addEventListener("auxclick",function(e){e.preventDefault()});'
      'addEventListener("keyup",function(kev){'
      'if(kev.key.indexOf("eval:")===0)console.log("R "+eval(kev.key.substring(5)))},true);</script>')
sys.exit(subprocess.call([work + "/test", "http://127.0.0.1:%d/" % page_port, "http://127.0.0.1:%d/" % frame_port]))
PY
