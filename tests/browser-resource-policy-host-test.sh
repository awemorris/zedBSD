#!/bin/sh
# Checks what Cross-Origin-Resource-Policy keeps from a document of another
# origin: a picture, a script, a style sheet and a script's no-cors request
# fail, also from the cache and through a redirect; CORS requests, the same
# origin, a policy of cross-origin and responses without the header load.
# The lines are Chromium 156's.
# Last line: browser-resource-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-resource-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-resource-policy-host-test
if [ -n "${1:-}" ]; then
	mkdir -p "$1" || exit 1
	work=$(cd "$1" && pwd)
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-resource-policy.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body><script>
const other = "http://localhost:" + (+location.port + 1), own = location.origin;
function put(tag, set) {
  return new Promise(done => {
    const e = document.createElement(tag);
    e.onload = () => done("load");
    e.onerror = () => done("error");
    for (const k in set) e[k] = set[k];
    document.body.append(e);
  });
}
const lines = [];
async function say(n, p) { lines.push(n + "=" + await p); }
const got = p => p.then(r => "ok " + r.type, () => "failed");
(async () => {
  for (const [n, q] of [["none", ""], ["same-origin", "p=same-origin"], ["same-site", "p=same-site"], ["cross-origin", "p=cross-origin"], ["unknown", "p=Same-Origin"], ["two", "p=same-origin&twice"]]) {
    const u = other + "/r?" + q + "&";
    await say(n, Promise.all([put("img", { src: u + "t=png" }), put("script", { src: u + "t=js" }), put("link", { rel: "stylesheet", href: u + "t=css" }), got(fetch(u + "t=js", { mode: "no-cors" })), got(fetch(u + "t=js"))]));
  }
  await say("crossorigin", Promise.all([put("img", { crossOrigin: "", src: other + "/r?p=same-origin&t=png&c" }), put("script", { crossOrigin: "", src: other + "/r?p=same-origin&t=js&c" })]));
  await say("own", Promise.all([put("img", { src: own + "/r?p=same-origin&t=png" }), put("script", { src: own + "/r?p=same-origin&t=js" })]));
  await say("again", Promise.all([put("img", { src: other + "/r?p=same-origin&t=png&k" }), got(fetch(other + "/r?p=same-origin&t=png&k"))]));
  await say("kept", got(fetch(other + "/r?p=same-origin&t=js&k&f")).then(async a => a + "," + await put("script", { src: other + "/r?p=same-origin&t=js&k&f" })));
  await say("redirect", Promise.all([put("img", { src: other + "/go?p=same-origin&to=" + encodeURIComponent(own + "/r?t=png") }), put("img", { src: other + "/go?to=" + encodeURIComponent(own + "/r?t=png") })]));
  for (const l of lines) console.log("RES " + l);
  console.log("RES end");
})();
</script>
HTML
cat > "$work/server.py" <<'PY'
# Serves the page, and responses with the policy their query names, at two ports.
import base64, http.server, sys, threading, urllib.parse
PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")
BODY = {"png": ("image/png", PNG), "js": ("text/javascript", b"window.ran = 1;"), "css": ("text/css", b"b { color: red }")}
page = open(sys.argv[1], "rb").read()
class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a):
        pass
    def do_GET(self):
        path, _, query = self.path.partition("?")
        q = dict(urllib.parse.parse_qsl(query, keep_blank_values=True))
        status, kind, body = 200, "text/html", page
        if path == "/r":
            kind, body = BODY[q["t"]]
        elif path == "/go":
            status, kind, body = 302, "text/plain", b""
        elif path != "/":
            status, kind, body = 404, "text/plain", b""
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Cache-Control", "max-age=600" if "k" in q else "no-store")
        if "to" in q:
            self.send_header("Location", q["to"])
        for _ in range(2 if "twice" in q else 1):
            if "p" in q:
                self.send_header("Cross-Origin-Resource-Policy", q["p"])
        self.end_headers()
        self.wfile.write(body)
for port in range(20000 + int(sys.argv[2]) % 20000, 65000, 2):
    try:
        first = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
        second = http.server.ThreadingHTTPServer(("127.0.0.1", port + 1), Handler)
        break
    except OSError:
        continue
threading.Thread(target=second.serve_forever, daemon=True).start()
print(port, flush=True)
first.serve_forever()
PY
cat > "$work/want" <<'WANT'
RES none=load,load,load,ok opaque,ok cors
RES same-origin=error,error,error,failed,ok cors
RES same-site=error,error,error,failed,ok cors
RES cross-origin=load,load,load,ok opaque,ok cors
RES unknown=load,load,load,ok opaque,ok cors
RES two=load,load,load,ok opaque,ok cors
RES crossorigin=load,load
RES own=load,load
RES again=error,ok cors
RES kept=ok cors,error
RES redirect=error,load
RES end
WANT
/usr/bin/python3 "$work/server.py" "$work/page.html" $$ > "$work/port" 2>/dev/null &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")

# Runs the page one way and compares its lines.
failed=0
run() {
	way=$1
	shift
	timeout 100 "$browser" --run --settle-ms=4000 --width=400 --height=300 "$@" "http://127.0.0.1:$port/" 2>&1 | grep -o 'RES .*' > "$work/$way"
	if cmp -s "$work/want" "$work/$way"; then
		echo "$way: PASS"
	else
		echo "$way: FAIL"
		diff "$work/want" "$work/$way" | sed -n '1,40p'
		failed=1
	fi
}
run async --async
run threads --threads
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$failed"
