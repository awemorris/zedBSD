#!/bin/sh
# Checks a PDF in an object or embed: the same and another origin show the
# viewer, take the user's input, and the page reaches nothing of it; what
# cannot be shown is error for an object, whose fallback content shows, and an
# embed keeps its box, hearing load of a load that failed and nothing of data
# of a type that is not shown; the page's policies and the response's headers
# refuse it; changing or removing the element lets the viewer go.
# Last line: browser-pdf-object-host-test: PASS or FAIL.
#   sh tests/browser-pdf-object-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-object
name=browser-pdf-object-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-object-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-object" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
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
def routes(port):
    other = "http://localhost:%d" % port
    pdf_type = ("Content-Type", "application/pdf")
    head = b"<!DOCTYPE html><meta charset=utf-8><body style='margin:0;background:#fff'>"
    style = b"<style>object,embed{position:absolute;width:390px;height:290px}</style>"
    at = {"a": "left:0;top:0", "b": "left:400px;top:0", "c": "left:0;top:300px", "d": "left:400px;top:300px"}
    report = b"""<script>
function ev(name, event, e) {
  var cd = 'none', gs = 'none';
  if (e && e.tagName == 'OBJECT') {
    try { cd = String(e.contentDocument); } catch (x) { cd = x.name; }
    try { gs = String(e.getSVGDocument()); } catch (x) { gs = x.name; }
  }
  console.log(name + ' ' + event + ' ' + cd + ' ' + gs);
}
function box(name) {
  var e = document.getElementById(name), f = document.getElementById(name + '-fallback');
  console.log(name + ' box ' + e.offsetWidth + 'x' + e.offsetHeight + (f ? ' fallback ' + (f.offsetHeight > 0) : ''));
}
</script>"""

    def element(tag, name, url, place=None, extra=""):
        attribute = "data" if tag == "object" else "src"
        style_attribute = ' style="%s"' % at[place] if place else ""
        fallback = "<p id=%s-fallback>fallback</p></object>" % name if tag == "object" else ""
        handlers = 'onload="ev(\'%s\', \'load\', this)" onerror="ev(\'%s\', \'error\', this)"' % (name, name)
        source = '%s="%s"' % (attribute, url) if url is not None else ""
        return ('<%s id=%s %s %s%s %s>%s' % (tag, name, handlers, source, style_attribute, extra, fallback)).encode()

    def html(body, extra=()):
        return (200, [("Content-Type", "text/html")] + list(extra), head + report + body)

    def shown(tag, name, url, place):
        return style + element(tag, name, url, place)

    # Each of these is another origin's answer that shows nothing.
    failing = [("zip", other + "/zip"), ("missing", other + "/nothing"), ("attach", other + "/attach"),
               ("octet", other + "/octet"), ("refused", "http://127.0.0.1:1/a.pdf"),
               ("xfo", other + "/xfo"), ("ancestors", other + "/ancestors")]
    failures = b"".join(element(tag, "%s-%s" % (tag, name), url) for tag in ("object", "embed") for name, url in failing)
    failures += (b"<script>setTimeout(function () {" +
                 "".join("box('%s-%s');" % (tag, name) for tag in ("object", "embed") for name, url in failing).encode() +
                 b"console.log('done'); }, 4000);</script>")
    pair = (style + element("object", "a", "/a.pdf", "a") + element("embed", "b", "/a.pdf", "b")
            + element("object", "c", other + "/a.pdf", "c")
            + b"<script>setTimeout(function () { console.log('done'); }, 3000);</script>")
    return {
        "/a.pdf": (200, [pdf_type], PDF),
        "/go.pdf": (302, [("Location", other + "/a.pdf")], b""),
        "/back.pdf": (302, [("Location", "http://127.0.0.1:%d/a.pdf" % port)], b""),
        "/attach": (200, [pdf_type, ("Content-Disposition", "attachment; filename=a.pdf")], PDF),
        "/octet": (200, [("Content-Type", "application/octet-stream")], PDF),
        "/xfo": (200, [pdf_type, ("X-Frame-Options", "DENY")], PDF),
        "/ancestors": (200, [pdf_type, ("Content-Security-Policy", "frame-ancestors 'none'")], PDF),
        "/zip": (200, [("Content-Type", "application/zip")], b"PK\x05\x06" + b"\0" * 18),
        "/green": (200, [("Content-Type", "text/html")], b"<!DOCTYPE html><body style='background:#008000'>"),
        "/shown": html(pair),
        "/click-object": html(shown("object", "a", "/a.pdf", "a")),
        "/click-embed": html(shown("embed", "a", other + "/a.pdf", "a")),
        "/redirect": html(shown("object", "a", "/go.pdf", "a") + element("embed", "b", other + "/back.pdf", "b")),
        "/failures": html(failures),
        "/same-refused": html(style + element("object", "a", "/attach", "a") + element("embed", "b", "/xfo", "b")
                              + element("object", "c", "/ancestors", "c") + element("embed", "d", "/zip", "d")
                              + b"<script>setTimeout(function () { console.log('done'); }, 3000);</script>"),
        "/object-none": html(pair, [("Content-Security-Policy", "object-src 'none'")]),
        "/default-none": html(pair, [("Content-Security-Policy",
                              "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'")]),
        "/hop": html(style + element("object", "a", "/go.pdf", "a") + element("embed", "b", "/go.pdf", "b")
                     + b"<script>setTimeout(function () { console.log('done'); }, 3000);</script>",
                     [("Content-Security-Policy", "object-src 'self'")]),
        "/frame-none": html(shown("object", "a", "/a.pdf", "a") + element("embed", "b", other + "/a.pdf", "b"),
                            [("Content-Security-Policy", "frame-src 'none'")]),
        "/change": html(style + element("object", "a", "/a.pdf", "a") + element("embed", "b", "/a.pdf", "b")
                        + ("<script>setTimeout(function () {"
                           "document.getElementById('a').data = '/green';"
                           "document.getElementById('b').src = '%s/zip';" % other +
                           "}, 3000); setTimeout(function () {"
                           "document.getElementById('a').remove(); console.log('removed'); }, 5000);</script>").encode()),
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
for mode in caller threads; do
	if [ -n "$port" ] && timeout 300 "$work/host-pdf-object" "$root/$build/libexec/keiland-pdf" "$port" "$mode" > "$work/$mode.log" 2>&1; then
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
