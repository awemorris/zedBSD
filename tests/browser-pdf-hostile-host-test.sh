#!/bin/sh
# Opens broken and hostile PDFs in the browser's view and checks that the
# page stays usable, that one line says what happened, that the next PDF is
# shown, and that nothing is left behind, also when the browser is killed.
# Last line: browser-pdf-hostile-host-test: PASS or FAIL.
#   sh tests/browser-pdf-hostile-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-hostile
name=browser-pdf-hostile-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j3 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-hostile-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-hostile" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import sys
import zlib

MIB = 1 << 20
RED = b"1 0 0 rg 0 0 612 792 re f"
CATALOG = b"<< /Type /Catalog /Pages 2 0 R >>"


def pdf(objects, prev=False):
    """A PDF of the numbered objects; prev makes the trailer's /Prev point at its own table."""
    out = bytearray(b"%PDF-1.7\n")
    at = {}
    for number, body in sorted(objects.items()):
        at[number] = len(out)
        out += b"%d 0 obj\n" % number + body + b"\nendobj\n"
    xref = len(out)
    top = max(objects) + 1
    out += b"xref\n0 %d\n0000000000 65535 f \n" % top
    for number in range(1, top):
        out += b"%010d 00000 n \n" % at.get(number, 0)
    again = b" /Prev %d" % xref if prev else b""
    out += b"trailer\n<< /Size %d /Root 1 0 R%s >>\nstartxref\n%d\n%%%%EOF\n" % (top, again, xref)
    return bytes(out)


def stream(data, extra=b""):
    return b"<< /Length %d %s >>\nstream\n" % (len(data), extra) + data + b"\nendstream"


def one(content, box=b"0 0 612 792", count=1, resources=b"<< >>", more=None, prev=False):
    """A document of one page with the given content."""
    objects = {1: CATALOG, 2: b"<< /Type /Pages /Count %d /Kids [4 0 R] >>" % count, 3: content,
               4: b"<< /Type /Page /Parent 2 0 R /MediaBox [%s] /Resources %s /Contents 3 0 R >>" % (box, resources)}
    objects.update(more or {})
    return pdf(objects, prev)


def deflated(chunk, count, level):
    """chunk, count times over, compressed without ever holding the whole."""
    packer = zlib.compressobj(level)
    parts = [packer.compress(chunk) for _ in range(count)]
    parts.append(packer.flush())
    return b"".join(parts)


def deep_pages(depth):
    objects = {1: CATALOG, 3: stream(RED)}
    ids = [2] + list(range(4, 4 + depth))
    for index, number in enumerate(ids[:-1]):
        objects[number] = b"<< /Type /Pages /Count 1 /Kids [%d 0 R] >>" % ids[index + 1]
    objects[ids[-1]] = b"<< /Type /Page /MediaBox [0 0 612 792] /Contents 3 0 R /Resources << >> >>"
    return pdf(objects)


def forms(levels, width):
    """Forms each drawing the next one width times."""
    objects = {}
    for level in range(levels):
        body = b"/F Do " * width if level < levels - 1 else RED
        inner = b"/Resources << /XObject << /F %d 0 R >> >>" % (6 + level) if level < levels - 1 else b""
        objects[5 + level] = stream(body, b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] " + inner)
    return one(stream(b"/F Do"), resources=b"<< /XObject << /F 5 0 R >> >>", more=objects)


def build_documents():
    good = one(stream(RED))
    paint = b"0 0 m 612 792 l 0 792 l 612 0 l h f "
    spaces = b" " * MIB
    return {
        "good": good,
        "count": one(stream(RED), count=1000000000),
        "xrefloop": one(stream(RED), prev=True),
        "deeparray": one(stream(b"[" * 10000 + RED)),
        "bomb": one(stream(zlib.compress(deflated(spaces, 2048, 9), 9), b"/Filter [/FlateDecode /FlateDecode]")),
        "ops": one(stream(deflated(paint * (MIB // len(paint)), 300, 1), b"/Filter /FlateDecode")),
        "forms": forms(12, 10),
        "huge": one(stream(RED), box=b"0 0 1000000000 1000000000"),
        "zero": one(stream(RED), box=b"0 0 0 0"),
        "deepdict": one(stream(RED), resources=b"<< /A " + b"<< /A " * 10000 + b"1" + b" >>" * 10000 + b" >>"),
        "deeppages": deep_pages(10000),
        "empty": b"",
        "cut": good[:len(good) // 2],
        "junk": b"%PDF-1.7\n" + bytes(range(256)) * 64,
        "loop": pdf({1: CATALOG, 2: b"<< /Type /Pages /Count 5 /Kids [2 0 R 2 0 R] >>"}),
    }


DOCUMENTS = build_documents()
COMMENT = b"%" + b"x" * (MIB - 2) + b"\n"
PAGE = (b"<!DOCTYPE html><body style='margin:0;background:#fff'>"
        b"<script>console.log('ready');</script>"
        b"<button id=b style='position:absolute;left:0;top:500px;width:200px;height:50px' "
        b"onclick=\"console.log('clicked')\">b</button>")


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind = "application/pdf"
        pad = 0
        last = self.path.split("/")[-1]
        if self.path.startswith("/in/"):
            kind = "text/html"
            body = PAGE + b"<iframe style='border:0;width:600px;height:480px' src='/pdf/%s'></iframe>" % last.encode()
        elif self.path == "/many":
            kind = "text/html"
            body = PAGE + b"".join(b"<iframe style='border:0;width:150px;height:110px' src='/pdf/pad%d'></iframe>" % index
                                   for index in range(20))
        elif self.path == "/pdf/big":
            body = DOCUMENTS["good"]
            pad = 300
        elif self.path.startswith("/pdf/pad"):
            body = DOCUMENTS["good"]
            pad = 8
        elif self.path.startswith("/pdf/") and last in DOCUMENTS:
            body = DOCUMENTS[last]
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body) + pad * MIB))
        self.end_headers()
        try:
            if pad:
                cut = body.rindex(b"startxref")
                self.wfile.write(body[:cut])
                for _ in range(pad):
                    self.wfile.write(COMMENT)
                self.wfile.write(body[cut:])
            else:
                self.wfile.write(body)
        except OSError:
            pass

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
while [ ! -s "$work/port" ] && [ "$tries" -lt 600 ]; do
	tries=$((tries + 1))
	sleep 0.1
done
port=$(cat "$work/port")
status=0
for mode in caller threads; do
	if [ -n "$port" ] && timeout 500 "$work/host-pdf-hostile" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
		tail -n 1 "$work/$mode.log"
	else
		tail -n 40 "$work/$mode.log"
		status=1
	fi
done

# The browser killed while a reader runs: every process it started ends.  The
# browser is started here directly, so that its number is its own, and only it
# is killed.
: > "$work/hold.log"
"$work/host-pdf-hostile" "$root/$build/libexec/keiland-pdf" "${port:-0}" hold > "$work/hold.log" 2>&1 &
browser=$!
tries=0
while ! grep -q '^hold$' "$work/hold.log" && [ "$tries" -lt 300 ] && kill -0 "$browser" 2>/dev/null; do
	tries=$((tries + 1))
	sleep 0.1
done
children=$(cat /proc/"$browser"/task/*/children 2>/dev/null)
kill -9 "$browser" 2>/dev/null
wait "$browser" 2>/dev/null
if [ -z "$children" ]; then
	cat "$work/hold.log"
	echo "hold: 1 failed (no reader was running)"
	status=1
else
	tries=0
	left=$children
	while [ -n "$left" ] && [ "$tries" -lt 50 ]; do
		tries=$((tries + 1))
		sleep 0.1
		left=
		for child in $children; do
			state=$(sed -n 's/^State:[[:space:]]*\(.\).*/\1/p' "/proc/$child/status" 2>/dev/null)
			if [ -n "$state" ] && [ "$state" != Z ]; then
				left="$left $child"
			fi
		done
	done
	if [ -n "$left" ]; then
		echo "hold: 1 failed (still running after 5 s:$left)"
		status=1
	else
		echo "hold: 0 failed (readers$(printf ' %s' $children) ended with the browser)"
	fi
fi
kill "$server"
wait "$server" 2>/dev/null
if [ "$status" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
