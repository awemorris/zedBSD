#!/bin/sh
# Checks selecting and copying text in the PDF viewer: the characters' helpers,
# then the mouse's drags and clicks, the edge scroll, Control A and C, the menu
# and a finger's long press, a zoom, a frame, the page field, a blank page, a
# selection too long and no focus ring round the pages.
# Last line: browser-pdf-select-host-test: PASS or FAIL.
#   sh tests/browser-pdf-select-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-select
name=browser-pdf-select-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-select-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-select" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import sys

LINES = [["one two three", "four five six", "seven eight nine"],
         ["red green blue", "gold grey pink", "brown black white"],
         ["cat dog fox", "ant bee owl", "elk yak emu"]]


def make_pdf(contents, pages):
    # Letter pages, each with the content stream contents[pages[n]] and Helvetica as F1.
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    first_content = 4 + len(pages)
    count = first_content + len(contents)
    add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
    add(2, b"<< /Type /Pages /Count %d /Kids [ %s ] >>"
        % (len(pages), b" ".join(b"%d 0 R" % (4 + index) for index in range(len(pages)))))
    add(3, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    for index, content in enumerate(pages):
        add(4 + index, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
            b"/Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % (first_content + content))
    for index, content in enumerate(contents):
        add(first_content + index, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
    xref = len(out)
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % count).encode())
    for number in range(1, count):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (count, xref)).encode())
    return bytes(out)


def text_pdf():
    contents = []
    for page in LINES:
        content = b""
        for row, line in enumerate(page):
            content += b"BT /F1 24 Tf 72 %d Td (%s) Tj ET\n" % (700 - 40 * row, line.encode())
        contents.append(content)
    return make_pdf(contents, [0, 1, 2])


def blank_pdf():
    return make_pdf([b"1 1 1 rg 0 0 612 792 re f"], [0])


def long_pdf():
    content = b"BT /F1 2 Tf 20 780 Td\n" + (b"(" + b"a" * 100 + b") Tj 0 -1.7 Td\n") * 450 + b"ET"
    return make_pdf([content], [0] * 150)


PDFS = {"/text.pdf": text_pdf, "/blank.pdf": blank_pdf, "/long.pdf": long_pdf}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind, body = "text/plain", None
        if self.path in PDFS:
            kind, body = "application/pdf", PDFS[self.path]()
        elif self.path == "/framed":
            kind, body = "text/html", (b"<!DOCTYPE html><body style='margin:0;background:#fff'>"
                                       b"<iframe style='border:0;width:700px;height:500px;display:block' src='/text.pdf'></iframe>")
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
status=0
if timeout 300 "$work/host-pdf-select" unit > "$work/unit.log" 2>&1; then
	tail -n 1 "$work/unit.log"
else
	tail -n 30 "$work/unit.log"
	status=1
fi
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	tries=$((tries + 1))
	sleep 0.1
done
port=$(cat "$work/port")
for mode in caller threads; do
	if [ -n "$port" ] && timeout 600 "$work/host-pdf-select" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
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
