#!/bin/sh
# Checks a PDF with a password: the user's and the owner's, wrong, empty, a
# Japanese one and the longest, both encryptions, a helper killed, going back,
# no request from the form, and that no password reaches any output or file.
# Needs qpdf to encrypt the documents.
# Last line: browser-pdf-password-host-test: PASS or FAIL.
#   sh tests/browser-pdf-password-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-password
name=browser-pdf-password-host-test
mkdir -p "$work" || exit 1
command -v qpdf > /dev/null || { echo "$name: FAIL (no qpdf)"; exit 1; }
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-password-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-password" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import subprocess
import sys


def make_pdf(pages):
    """Letter pages painted red."""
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


work = sys.argv[2]
with open(work + "/plain.pdf", "wb") as out:
    out.write(make_pdf(3))


def locked(name, user, owner, bits):
    extra = ["--use-aes=y"] if bits == 128 else []
    path = work + "/" + name
    subprocess.run(["qpdf", "--encrypt", user, owner, str(bits)] + extra + ["--", work + "/plain.pdf", path], check=True)
    with open(path, "rb") as data:
        return ("application/pdf", data.read())


ROUTES = {
    "/r6.pdf": locked("r6.pdf", "zq-mark-user", "zq-mark-owner", 256),
    "/r4.pdf": locked("r4.pdf", "zq-mark-r4u", "zq-mark-r4o", 128),
    "/japanese.pdf": locked("japanese.pdf", "zq-mark-\u9375\u306e\u3053\u3068\u3070", "zq-mark-o", 256),
    "/long.pdf": locked("long.pdf", "zq-mark-" + "a" * 119, "zq-mark-o", 256),
    "/normal": ("text/html", b"<!DOCTYPE html><title>normal</title>"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with open(work + "/requests.log", "a") as log:
            log.write("GET %s\n" % self.path)
        kind, body = ROUTES.get(self.path, ("text/plain", None))
        self.send_response(404 if body is None else 200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body or b"")))
        self.end_headers()
        self.wfile.write(body or b"")

    def do_POST(self):
        with open(work + "/requests.log", "a") as log:
            log.write("POST %s\n" % self.path)
        self.send_response(404)
        self.end_headers()

    def log_message(self, *arguments):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
with open(sys.argv[1], "w") as out:
    out.write("%d\n" % server.server_address[1])
server.serve_forever()
PY
: > "$work/port"
mkdir -p "$work/home" || exit 1
: > "$work/requests.log"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	tries=$((tries + 1))
	sleep 0.1
done
port=$(cat "$work/port")
status=0
for mode in caller threads; do
	if [ -n "$port" ] && HOME="$work/home" timeout 600 "$work/host-pdf-password" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
		tail -n 1 "$work/$mode.log"
	else
		tail -n 30 "$work/$mode.log"
		status=1
	fi
done
kill "$server"
wait "$server" 2>/dev/null
# No request but the documents' and no password anywhere the run wrote (the sources and the encrypted files hold none).
if grep -Ev '^GET /(r6|r4|japanese|long)\.pdf$|^GET /normal$|^GET /favicon.ico$' "$work/requests.log"; then
	echo "  an unexpected request"
	status=1
fi
if grep -rl 'zq-mark' "$work/home" "$work/caller.log" "$work/threads.log" "$work/server.log" "$work/make.log" "$work/requests.log"; then
	echo "  a password was written"
	status=1
fi
if [ "$status" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
