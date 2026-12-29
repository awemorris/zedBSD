#!/bin/sh
# Checks that iframes load text/plain and application/json responses (including
# 404 JSON) as plain-text documents with load events and accurate contentType,
# while scripts inside text documents do not run, an <object> shows text as a
# document too, and unshown binary responses with nosniff are refused.
# Last line: browser-iframe-text-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-text-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-text-document-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-iframe-text-document.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'PY'
import http.server, socketserver, sys

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass
    def do_GET(self):
        if self.path == "/index.html":
            body = b"""<!DOCTYPE html><meta charset="utf-8"><title>iframe text doc</title>
<body>
<iframe id="f_txt" src="/plain.txt"></iframe>
<iframe id="f_json" src="/notfound.json"></iframe>
<iframe id="f_bin" src="/bin.dat"></iframe>
<iframe id="f_gif" src="/image.gif"></iframe>
<object id="o_txt" data="/plain.txt" type="text/plain">fallback</object>
<script>
var failed = 0;
var txtLoaded = false, jsonLoaded = false, binLoaded = false;
function check(label, got, want) {
    if (got === want) console.log("PASS " + label);
    else { console.log("FAIL " + label + ": got " + JSON.stringify(got) + " want " + JSON.stringify(want)); failed = 1; }
}
document.getElementById("f_txt").addEventListener("load", function () { txtLoaded = true; });
document.getElementById("f_json").addEventListener("load", function () { jsonLoaded = true; });
document.getElementById("f_bin").addEventListener("load", function () { binLoaded = true; });
setTimeout(function () {
    var ft = document.getElementById("f_txt");
    var fj = document.getElementById("f_json");
    var fb = document.getElementById("f_bin");
    var ot = document.getElementById("o_txt");
    check("txt-loaded", String(txtLoaded), "true");
    check("txt-ctype", ft.contentDocument ? ft.contentDocument.contentType : "", "text/plain");
    check("txt-body", ft.contentDocument && ft.contentDocument.body ? ft.contentDocument.body.textContent : "", "<script>window.ran=1;<" + "/script>hello");
    check("neg1-txt-script-not-run", String(ft.contentWindow && ft.contentWindow.ran), "undefined");
    check("json-404-loaded", String(jsonLoaded), "true");
    check("json-404-ctype", fj.contentDocument ? fj.contentDocument.contentType : "", "application/json");
    check("json-404-body", fj.contentDocument && fj.contentDocument.body ? fj.contentDocument.body.textContent : "", "{\\"ok\\":true}");
    check("json-404-loc", fj.contentWindow ? fj.contentWindow.location.pathname : "", "/notfound.json");
    check("object-text", ot.contentDocument ? ot.contentDocument.contentType : "", "text/plain");
    check("neg3-bin-nosniff-refused", String(binLoaded), "false");
    check("neg4-image-not-text", document.getElementById("f_gif").contentDocument.body.textContent, "");
    console.log("DONE " + (failed === 0 ? "PASS" : "FAIL"));
}, 600);
</script>
</body>"""
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/plain.txt":
            body = b"<script>window.ran=1;</script>hello"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/notfound.json":
            body = b'{"ok":true}'
            self.send_response(404)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/image.gif":
            body = b"GIF89a\x01\x00\x01\x00\x00\x00\x00;"
            self.send_response(200)
            self.send_header("Content-Type", "image/gif")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/bin.dat":
            body = b"\x00\x01\x02\x03binary"
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler) as httpd:
    port = httpd.server_address[1]
    with open(sys.argv[1], "w") as f:
        f.write(str(port))
    httpd.serve_forever()
PY

/usr/bin/python3 "$work/server.py" "$work/port" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

timeout 60 "$browser" --run --threads --settle-ms=1000 --width=600 --height=400 "http://127.0.0.1:$port/index.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
