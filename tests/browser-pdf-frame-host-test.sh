#!/bin/sh
# Checks a PDF shown in an iframe: the same origin, another origin, sandboxed,
# inside a srcdoc or a frame of another origin, redirected and with a 404 status show the viewer; refused
# framing, attachments, 204 and other types do not; the page reaches nothing
# of it; a narrowed frame arranges the pages again; leaving lets it go; and
# frames off the screen take no place from those on it.
# Last line: browser-pdf-frame-host-test: PASS or FAIL.
#   sh tests/browser-pdf-frame-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-frame
name=browser-pdf-frame-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-frame-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-frame" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }

cat > "$work/server.py" <<'PY'
import http.server
import sys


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


PDF = make_pdf(3)
HEAD = b"<!DOCTYPE html><meta charset=utf-8><body style='margin:0;background:#fff'>"
STYLE = b"<style>iframe{position:absolute;border:0;width:390px;height:290px}</style>"
REPORT = b"""<script>
function report(name, f) {
  var cd, gs, win;
  try { cd = String(f.contentDocument); } catch (e) { cd = e.name; }
  try { gs = String(f.getSVGDocument()); } catch (e) { gs = e.name; }
  try { win = String(f.contentWindow.document); } catch (e) { win = e.name; }
  console.log(name + ' load ' + cd + ' ' + gs + ' ' + win);
}
</script>"""
AT = {"a": "left:0;top:0", "b": "left:400px;top:0", "c": "left:0;top:300px", "d": "left:400px;top:300px"}


def frame(at, attributes):
    return ('<iframe style="%s" %s></iframe>' % (AT[at], attributes)).encode()


def html(body):
    return (200, [("Content-Type", "text/html")], HEAD + STYLE + body)


def routes(port):
    other = "http://localhost:%d" % port
    pdf_type = ("Content-Type", "application/pdf")
    done = b"<script>onload = function () { console.log('done'); };</script>"
    return {
        "/navigator": html(b"<script>function tell(who, n) { console.log(who + ' ' + n.pdfViewerEnabled + ' '"
                           b" + n.plugins.length + ' ' + n.mimeTypes.length); }"
                           b"tell('page', navigator);</script>"
                           b"<iframe src='/teller'></iframe>"),
        "/teller": html(b"<script>var n = navigator; parent.console.log('frame ' + n.pdfViewerEnabled + ' '"
                        b" + n.plugins.length + ' ' + n.mimeTypes.length);</script>"),
        "/plain": html(done + frame("a", 'src="/a.pdf"')),
        "/a.pdf": (200, [pdf_type], PDF),
        "/404.pdf": (404, [pdf_type], PDF),
        "/go.pdf": (302, [("Location", "/a.pdf")], b""),
        "/204": (204, [pdf_type], b""),
        "/xfo": (200, [pdf_type, ("X-Frame-Options", "DENY")], PDF),
        "/same": (200, [pdf_type, ("X-Frame-Options", "SAMEORIGIN")], PDF),
        "/ancestors": (200, [pdf_type, ("Content-Security-Policy", "frame-ancestors 'none'")], PDF),
        "/attach": (200, [pdf_type, ("Content-Disposition", "attachment; filename=a.pdf")], PDF),
        "/zip": (200, [("Content-Type", "application/zip")], b"PK\x05\x06" + b"\0" * 18),
        "/green": (200, [("Content-Type", "text/html")],
                   b"<!DOCTYPE html><body style='background:#008000'><script>parent.console.log('other load')</script>"),
        "/shown": html(REPORT
                       + frame("a", 'src="/a.pdf" onload="report(\'same\', this)"')
                       + frame("b", 'src="%s/a.pdf" onload="report(\'cross\', this)"' % other)
                       + frame("c", 'sandbox="" src="/a.pdf" onload="report(\'sandbox\', this)"')),
        "/inner": html(REPORT
                       + frame("a", 'srcdoc="<body style=\'margin:0\'><iframe src=\'/a.pdf\' '
                                    'style=\'border:0;width:390px;height:290px;display:block\'></iframe>"')
                       + frame("b", 'src="/go.pdf" onload="report(\'redirect\', this)"')
                       + frame("c", 'src="/404.pdf"')),
        "/refused": html(done
                         + frame("a", 'src="/xfo"') + frame("b", 'src="/attach"')
                         + frame("c", 'src="/204"') + frame("d", 'src="/zip"')),
        "/policies": html(done + frame("a", 'src="/ancestors"') + frame("b", 'src="%s/same"' % other)),
        "/framesrc": (200, [("Content-Type", "text/html"), ("Content-Security-Policy", "frame-src 'none'")],
                      HEAD + STYLE + done + frame("a", 'src="/a.pdf"')),
        "/remote": html(frame("a", 'src="%s/holder"' % other)),
        "/holder": html(frame("a", 'src="/a.pdf"')),
        "/width": html(b'<iframe id=f style="border:0;width:700px;height:500px" src="/a.pdf"></iframe>'
                       b"<script>setTimeout(function () { document.getElementById('f').style.width = '300px';"
                       b"console.log('narrow'); }, 2500);</script>"),
        "/leave": html(frame("a", 'id=f src="/a.pdf"')
                       + b"<script>var f = document.getElementById('f');"
                       b"setTimeout(function () { f.src = '/green'; }, 2500);"
                       b"setTimeout(function () { f.remove(); console.log('removed'); }, 4500);</script>"),
        "/many": html(b"<div style='height:3000px'></div>"
                      + b"".join(('<iframe style="left:%dpx;top:%dpx" src="/a.pdf"></iframe>' % place).encode()
                                 for place in ((0, 2000), (400, 2000), (0, 2400)))
                      + frame("a", 'src="/a.pdf"') + frame("b", 'src="/a.pdf"') + frame("c", 'src="/a.pdf"')),
    }


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        status, headers, body = routes(self.server.server_address[1]).get(
            self.path, (404, [("Content-Type", "text/plain")], b"not found"))
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        if status != 204:
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if status != 204:
            self.wfile.write(body)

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
for mode in caller threads absent; do
	helper=$root/$build/libexec/keiland-pdf
	if [ "$mode" = absent ]; then
		helper=$work/no-such-helper
	fi
	if [ -n "$port" ] && timeout 300 "$work/host-pdf-frame" "$helper" "$port" "$mode" > "$work/$mode.log" 2>&1; then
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
