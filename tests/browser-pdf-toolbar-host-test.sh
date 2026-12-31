#!/bin/sh
# Checks the PDF viewer's bar, zoom and keys: the page's number typed and told
# with the scroll, the zoom buttons and keys with the place kept, a window too
# small for the bar, the arrows across, the last row of a document, a very long
# document's zoom, a page's own keys and a frame's with and without the focus.
# Last line: browser-pdf-toolbar-host-test: PASS or FAIL.
#   sh tests/browser-pdf-toolbar-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-toolbar
name=browser-pdf-toolbar-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-toolbar-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-toolbar" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import sys


def make_pdf(pages, width=612, height=792, band=0):
    """Pages of one size, each painted red, with a blue band down the left side when asked."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
    add(2, ("<< /Type /Pages /Count %d /Kids [ %s ] >>"
            % (pages, " ".join("%d 0 R" % (index + 4) for index in range(pages)))).encode())
    stream = b"1 0 0 rg 0 0 %d %d re f" % (width, height)
    if band:
        stream += b" 0 0 1 rg 0 0 %d %d re f" % (band, height)
    add(3, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(stream), stream))
    for index in range(pages):
        add(index + 4, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << >> /Contents 3 0 R >>" % (width, height))
    xref = len(out)
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % (pages + 4)).encode())
    for number in range(1, pages + 4):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (pages + 4, xref)).encode())
    return bytes(out)


ROUTES = {
    "/a.pdf": ("application/pdf", make_pdf(3)),
    "/band.pdf": ("application/pdf", make_pdf(3, band=24)),
    "/a4.pdf": ("application/pdf", make_pdf(3, 595, 842)),
    "/long.pdf": ("application/pdf", make_pdf(20000)),
    "/normal": ("text/html", b"<!DOCTYPE html><title>normal</title><script>"
                b"addEventListener('keydown', function (e) { console.log('key ' + e.key); });"
                b"console.log('ready');</script>"),
    "/framed": ("text/html", b"<!DOCTYPE html><body style='margin:0;background:#fff'>"
                b"<iframe style='border:0;width:390px;height:290px;display:block' src='/a.pdf'></iframe>"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind, body = ROUTES.get(self.path, ("text/plain", None))
        self.send_response(404 if body is None else 200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body or b"")))
        self.end_headers()
        self.wfile.write(body or b"")

    def log_message(self, *arguments):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
with open(sys.argv[1], "w") as out:
    out.write("%d\n" % server.server_address[1])
server.serve_forever()
PY
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	tries=$((tries + 1))
	sleep 0.1
done
port=$(cat "$work/port")
status=0
for mode in caller threads; do
	if [ -n "$port" ] && timeout 300 "$work/host-pdf-toolbar" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
		tail -n 1 "$work/$mode.log"
	else
		tail -n 30 "$work/$mode.log"
		status=1
	fi
done
kill "$server"
wait "$server" 2>/dev/null
if [ "$status" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
