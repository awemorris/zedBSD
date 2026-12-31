#!/bin/sh
# Checks, on the Linux host, that a document's base-uri decides whether its
# <base href> sets the base URL: a refused base leaves the document's URL (a
# later base does not take its place), with one violation at the document; a
# report-only policy lets it in and tells of it; a <meta> policy after the
# base leaves it, one before it judges it; a base a script points elsewhere
# is judged again; nothing is fetched from a refused base.  Two servers of the
# test's own on 127.0.0.1.  Run without the loader and with --threads.
# Last line: browser-csp-base-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-base-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-csp-base-host-test
work=${1:-$root/build/tmp/browser-csp-base}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0
server=0

# Ends the server this script started.
stop() {
	if [ "$server" -gt 0 ] && kill -0 "$server" 2>/dev/null; then
		kill "$server"
	fi
}
trap stop EXIT

cat > "$work/server.py" <<'SERVER'
import http.server
import sys
import threading
import urllib.parse

port_file, other_log = sys.argv[1], sys.argv[2]

HEAD = r"""<!doctype html><head><meta charset=utf-8><script>
var L = (...a) => console.log('CHK ' + a.join(' '));
var SELF = location.origin, OTHER = 'http://127.0.0.1:OTHERPORT';
var told = [];
var strip = u => u.replace(SELF, '').replace(OTHER, 'O').split('?')[0];
document.addEventListener('securitypolicyviolation', e => told.push('viol ' + e.effectiveDirective + ' ' + strip(e.blockedURI) + ' ' + e.target.nodeName));
var wait = ms => new Promise(r => setTimeout(r, ms));
async function report(name) {
	await wait(500);
	var a = document.createElement('a');
	a.href = 'x';
	L(name, 'base=' + strip(document.baseURI), 'a=' + strip(a.href), told.join(' '));
	told.length = 0;
}
</script>
"""

TAIL = "</script></body>"

META = "<meta http-equiv=Content-Security-Policy content=\"base-uri 'none'\">"
BASE = "<base href=\"OTHER/dir/\">"


def page(kind, other):
    base = BASE.replace("OTHER", other)
    if kind == "simple":
        head, script = base, "report('simple')"
    elif kind == "own":
        head, script = "<base href=\"/sub/\">", "report('own')"
    elif kind == "two":
        head, script = base + "<base href=\"/sub/\">", "report('two')"
    elif kind == "meta-after":
        head, script = base + META, "report('meta-after')"
    elif kind == "meta-before":
        head, script = META + base, "report('meta-before')"
    elif kind == "change":
        head = "<base href=\"/sub/\">"
        script = ("(async function () { await report('change-before');"
                  "document.querySelector('base').href = OTHER + '/dir/'; await report('change-after') })()")
    elif kind == "loads":
        return (HEAD + base + "</head><body><script src=\"s.js\"></script><img src=\"p.png\"><script>"
                "report('loads')" + TAIL)
    return HEAD + head + "</head><body><script>" + script + TAIL


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, code, kind, data, extra):
        try:
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            for key, value in extra:
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            pass

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(parsed.query)
        if self.server is other:
            with open(other_log, "a") as out:
                out.write("%s\n" % self.path)
        if parsed.path == "/index.html":
            text = page(query["kind"][0], "http://127.0.0.1:%d" % other.server_port)
            text = text.replace("OTHERPORT", str(other.server_port))
            extra = []
            for value in query.get("csp", []):
                extra.append(("Content-Security-Policy", value))
            for value in query.get("ro", []):
                extra.append(("Content-Security-Policy-Report-Only", value))
            self.answer(200, "text/html; charset=utf-8", text.encode(), extra)
            return
        if parsed.path.endswith("/s.js"):
            self.answer(200, "text/javascript", b"console.log('CHK script ' + document.currentScript.src.replace(location.origin, ''));", [])
            return
        self.answer(404, "text/plain", b"", [])


main = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
main.daemon_threads = other.daemon_threads = True
threading.Thread(target=other.serve_forever, daemon=True).start()
with open(port_file, "w") as out:
    out.write("%d\n" % main.server_port)
main.serve_forever()
SERVER
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/other.log" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$work/port")/index.html"

none='&csp=base-uri%20%27none%27'
self='&csp=base-uri%20%27self%27'
# One line per case: name, page kind, policy query, expected lines ('|' between them), whether the other server is
# asked for nothing.
cat > "$work/cases" <<'EXPECTED'
none;simple;none;CHK simple base=/index.html a=/x viol base-uri O/dir/ #document;quiet
self;simple;self;CHK simple base=/index.html a=/x viol base-uri O/dir/ #document;quiet
own;own;self;CHK own base=/sub/ a=/sub/x;quiet
two;two;none;CHK two base=/index.html a=/x viol base-uri O/dir/ #document;quiet
meta-after;meta-after;;CHK meta-after base=O/dir/ a=O/dir/x;
meta-before;meta-before;;CHK meta-before base=/index.html a=/x viol base-uri O/dir/ #document;quiet
change;change;self;CHK change-before base=/sub/ a=/sub/x|CHK change-after base=/index.html a=/x viol base-uri O/dir/ #document;quiet
report-only;simple;ro;CHK simple base=O/dir/ a=O/dir/x viol base-uri O/dir/ #document;
loads;loads;self;CHK script /s.js|CHK loads base=/index.html a=/x viol base-uri O/dir/ #document;quiet
no-policy;simple;;CHK simple base=O/dir/ a=O/dir/x;
EXPECTED

for mode in plain threads; do
	options=
	[ "$mode" = threads ] && options=--threads
	while IFS=';' read -r case kind policy expected quiet; do
		case $policy in
			none) query=$none ;;
			self) query=$self ;;
			ro) query='&ro=base-uri%20%27none%27' ;;
			*) query= ;;
		esac
		printf '%s\n' "$expected" | tr '|' '\n' > "$work/$case.$mode.expected"
		out=$work/$case.$mode
		: > "$work/other.log"
		timeout 90 "$browser" --run --settle-ms=20000 $options "$url?kind=$kind$query" > "$out.out" 2>&1 < /dev/null
		grep '^CHK ' "$out.out" | sed 's/ *$//' > "$out.lines"
		if cmp -s "$out.expected" "$out.lines"; then
			echo "$mode $case: PASS"
		else
			echo "$mode $case: FAIL"
			diff "$out.expected" "$out.lines"
			failed=1
		fi
		if [ "$quiet" = quiet ] && [ -s "$work/other.log" ]; then
			echo "$mode $case: FAIL (the other server was asked)"
			cat "$work/other.log"
			failed=1
		fi
	done < "$work/cases"
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
