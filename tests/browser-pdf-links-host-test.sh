#!/bin/sh
# Checks the links of the PDF viewer: a click and a finger's tap to a place of
# the document and to an http URL, the schemes not followed, a press moved
# away, the links after a zoom and a move across, and a viewer in a frame.
# Last line: browser-pdf-links-host-test: PASS or FAIL.
#   sh tests/browser-pdf-links-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-links
name=browser-pdf-links-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-links-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-links" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import sys

# The fills of the pages: red, green, blue over magenta from 400 points up, green, yellow.
FILLS = [b"1 0 0 rg 0 0 612 792 re f",
         b"0 1 0 rg 0 0 612 792 re f",
         b"0 0 1 rg 0 400 612 392 re f 1 0 1 rg 0 0 612 400 re f",
         b"0 1 0 rg 0 0 612 792 re f",
         b"1 1 0 rg 0 0 612 792 re f"]


def make_pdf(port):
    """Five letter pages; page 1 has five links, one a row of 40 points from the top, x 100 to 300."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    actions = [b"/Dest [6 0 R /XYZ 0 400 null]",
               b"/Dest [8 0 R /Fit]",
               b"/A << /S /URI /URI (http://127.0.0.1:%d/target) >>" % port,
               b"/A << /S /URI /URI (ftp://127.0.0.1:%d/target) >>" % port,
               b"/A << /S /JavaScript /JS (app.alert\\(1\\)) >>"]
    add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
    add(2, b"<< /Type /Pages /Count 5 /Kids [ 4 0 R 5 0 R 6 0 R 7 0 R 8 0 R ] >>")
    add(3, b"<< /Title (links) >>")
    for index in range(5):
        annots = b""
        if index == 0:
            annots = b"/Annots [ %s ]" % b" ".join(b"%d 0 R" % (14 + row) for row in range(len(actions)))
        add(4 + index, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> /Contents %d 0 R %s >>"
            % (9 + index, annots))
    for index, fill in enumerate(FILLS):
        add(9 + index, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(fill), fill))
    for row, action in enumerate(actions):
        top = 792 - 40 - 60 * row
        add(14 + row, b"<< /Type /Annot /Subtype /Link /Border [0 0 0] /Rect [100 %d 300 %d] %s >>"
            % (top - 40, top, action))
    count = 14 + len(actions)
    xref = len(out)
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % count).encode())
    for number in range(1, count):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (count, xref)).encode())
    return bytes(out)


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind, body = "text/plain", None
        if self.path == "/links.pdf":
            kind, body = "application/pdf", make_pdf(self.server.server_address[1])
        elif self.path == "/framed":
            kind, body = "text/html", (b"<!DOCTYPE html><body style='margin:0;background:#fff'>"
                                       b"<iframe style='border:0;width:700px;height:500px;display:block' src='/links.pdf'></iframe>")
        elif self.path == "/target":
            referrer = self.headers.get("Referer") or "none"
            kind, body = "text/html", ("<!DOCTYPE html><title>target</title><body style='background:#ffffff'>"
                                       "<script>console.log('target sent %s');</script>" % referrer).encode()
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
	if [ -n "$port" ] && timeout 300 "$work/host-pdf-links" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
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
