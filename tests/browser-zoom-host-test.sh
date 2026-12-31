#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-zoom-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-zoom-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# The pages are served over HTTP by two servers on this host, with a frame of
# the page's origin, one of another origin and PDF documents, which the helper
# keiland-pdf of the build reads.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-zoom}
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
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/web.ttf" || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${TEST_CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-zoom-host-test.c \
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


def make_pdf(pages):
    """Letter pages, each painted red."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
    add(2, ("<< /Type /Pages /Count %d /Kids [ %s ] >>"
            % (pages, " ".join("%d 0 R" % (index + 4) for index in range(pages)))).encode())
    stream = b"1 0 0 rg 0 0 612 792 re f"
    add(3, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(stream), stream))
    for index in range(pages):
        add(index + 4, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> /Contents 3 0 R >>")
    xref = len(out)
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % (pages + 4)).encode())
    for number in range(1, pages + 4):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (pages + 4, xref)).encode())
    return bytes(out)


# Two origins: the page's and the other frame's.
handler = functools.partial(Quiet, directory=work)
servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
page_port, frame_port = (server.server_port for server in servers)


def write(name, text):
    style = "<style>@font-face{font-family:W;src:url(web.ttf)}*{margin:0;padding:0;border:0}body{font:16px/20px W}"
    style += "p,div,iframe{display:block;position:absolute;left:0;width:400px;height:20px;white-space:nowrap}</style>"
    with open(work + "/" + name, "w") as out:
        out.write("<!DOCTYPE html><meta charset=utf-8>" + style + text)


with open(work + "/doc.pdf", "wb") as out:
    out.write(make_pdf(3))
keys = ('<script>var cancelKeys=false,cancelWheel=false;'
        'addEventListener("keydown",function(e){if(cancelKeys)e.preventDefault()});'
        'addEventListener("wheel",function(e){if(cancelWheel)e.preventDefault()},{passive:false});'
        'addEventListener("keyup",function(kev){'
        'if(kev.key.indexOf("eval:")===0)console.log("R "+eval(kev.key.substring(5)))},true);</script>')
srcdoc = "<style>*{margin:0;padding:0}body{font:16px/20px monospace}</style><p>inner words</p>"
write("frame.html", "<p>other words</p>")
write("page.html",
      '<p style="top:0">plain words</p>'
      '<iframe srcdoc="' + srcdoc + '" style="top:400px;height:40px"></iframe>'
      '<iframe src="http://127.0.0.1:%d/frame.html" style="top:480px;height:40px"></iframe>' % frame_port +
      '<div style="top:0;height:3000px;pointer-events:none"></div>' + keys)
write("pdfframe.html",
      '<iframe src="http://127.0.0.1:%d/doc.pdf" style="top:0;width:600px;height:400px"></iframe>' % frame_port + keys)
sys.exit(subprocess.call([work + "/test", "http://127.0.0.1:%d/" % page_port]))
PY
