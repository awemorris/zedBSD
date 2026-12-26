#!/bin/sh
# Checks an iframe whose src attribute is a javascript: URL, on the Linux host,
# with the frames on the page's thread and on their own (--threads): the script
# runs in the frame's window after the attribute is set, the element hears one
# load for its first document and none for a later one, and srcdoc, removal and
# a later source take its place.  The expected lines follow the HTML standard.
# Last line: browser-iframe-javascript-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-javascript-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-javascript-url}
[ -x "$browser" ] || { echo "browser-iframe-javascript-url-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
server=
failed=0

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys

PORT_FILE = sys.argv[1]

TOP = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var note = s => L(s);
var wait = ms => new Promise(r => setTimeout(r, ms));
// A new iframe that counts its load events.
function frame() {
  var f = document.createElement('iframe');
  f.loads = 0;
  f.onload = () => f.loads++;
  return f;
}
// Sets a source and connects the frame if it is not, then lets it settle.
async function go(f, src) {
  f.src = src;
  if (!f.isConnected) document.body.append(f);
  await wait(300);
}
(async () => {
  var f = frame();
  f.src = "javascript:parent.note('ran ' + location.href)";
  document.body.append(f);
  L('first sync loads', f.loads);
  await wait(300);
  L('first loads', f.loads);

  f = frame();
  await go(f, 'javascript:1 + 1');
  L('number loads', f.loads, 'nodes', f.contentDocument.body.childNodes.length);
  f = frame();
  await go(f, 'javascript:void 0');
  L('undefined loads', f.loads);
  f = frame();
  await go(f, "javascript:parent.note('throws'); throw new Error('boom')");
  L('exception loads', f.loads);

  f = frame();
  await go(f, "  JavaScript:parent.note('upper')");
  f = frame();
  await go(f, "java\nscript:parent.note('newline')");
  f = frame();
  await go(f, "javascript:var A = 'ok'; parent.note('percent ' + %41)");
  f = frame();
  await go(f, "javascript:parent.note('utf-8 ' + '%E3%81%82'.length + ' ' + '%E3%81%82'.charCodeAt(0))");
  f = frame();
  await go(f, "javascript:parent.note('literal ' + 'é'.charCodeAt(0))");

  f = frame();
  f.srcdoc = '<p>from srcdoc</p>';
  await go(f, "javascript:parent.note('src ran')");
  L('srcdoc loads', f.loads, 'text', f.contentDocument.body.textContent);

  f = frame();
  await go(f, 'child.html');
  var w = f.contentWindow, before = f.loads, left = 0;
  w.addEventListener('beforeunload', () => left++);
  w.navigation.addEventListener('navigate', () => left++);
  await go(f, "javascript:parent.note('in ' + location.pathname + ' ' + document.body.textContent)");
  L('shown loads', f.loads - before, 'same', f.contentWindow === w, 'text', f.contentDocument.body.textContent, 'left', left);

  f = frame();
  document.body.append(f);
  L('blank loads', f.loads);
  await go(f, "javascript:void parent.note('later')");
  L('blank then script loads', f.loads);

  f = frame();
  f.src = "javascript:parent.note('removed ran')";
  document.body.append(f);
  f.remove();
  await wait(300);
  L('removed loads', f.loads);

  f = frame();
  f.src = "javascript:parent.note('replaced ran')";
  document.body.append(f);
  await go(f, 'child.html');
  L('replaced loads', f.loads, 'text', f.contentDocument.body.textContent);

  f = frame();
  document.body.append(f);
  await go(f, "javascript:void parent.note('first')");
  await go(f, "javascript:void parent.note('second')");
  L('empty twice loads', f.loads);
  await go(f, "javascript:void parent.note('third')");
  L('empty thrice loads', f.loads);

  f = frame();
  document.body.append(f);
  f.src = 'javascript:void 0';
  await go(f, "javascript:void parent.note('at once')");
  L('empty at once loads', f.loads);

  f = frame();
  f.onload = () => { if (++f.loads === 1) f.src = "javascript:void parent.note('from load')"; };
  await go(f, "javascript:void parent.note('from source')");
  L('set on load loads', f.loads);
  L('end');
})();
</script>"""

CHILD = r"""<!DOCTYPE html><meta charset=utf-8><body>child</body>"""

PAGES = {"/top.html": TOP, "/child.html": CHILD}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        page = PAGES.get(self.path.split("?")[0])
        if page is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = page.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(PORT_FILE, "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!
port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	port=$(cat "$work/port")
	[ -n "$port" ] && break
	sleep 0.2
done
[ -n "$port" ] || { echo "browser-iframe-javascript-url-host-test: FAIL (server)"; exit 1; }

cat > "$work/expected" <<'EOF'
CHK first sync loads 0
CHK ran about:blank
CHK first loads 1
CHK number loads 1 nodes 0
CHK undefined loads 1
CHK throws
CHK exception loads 1
CHK upper
CHK newline
CHK percent ok
CHK utf-8 1 12354
CHK literal 233
CHK srcdoc loads 1 text from srcdoc
CHK in /child.html child
CHK shown loads 0 same true text child left 0
CHK blank loads 1
CHK later
CHK blank then script loads 1
CHK removed loads 0
CHK replaced loads 1 text child
CHK first
CHK second
CHK empty twice loads 1
CHK third
CHK empty thrice loads 1
CHK at once
CHK empty at once loads 1
CHK from source
CHK from load
CHK set on load loads 1
CHK end
EOF

# Runs the page once one way and compares its lines; the exception is told to the console.
run() {
	name=$1
	shift
	timeout 60 "$browser" --run --async --settle-ms=10000 "$@" "http://127.0.0.1:$port/top.html" > "$work/$name.out" 2>&1
	grep '^CHK ' "$work/$name.out" > "$work/$name.lines"
	if cmp -s "$work/expected" "$work/$name.lines" && grep -q 'Uncaught.*boom' "$work/$name.out"; then
		echo "$name: PASS"
	else
		echo "$name: FAIL"
		diff "$work/expected" "$work/$name.lines"
		failed=1
	fi
}
run one-thread
run threads --threads

if [ "$failed" -eq 0 ]; then
	echo "browser-iframe-javascript-url-host-test: PASS"
	exit 0
fi
echo "browser-iframe-javascript-url-host-test: FAIL"
exit 1
