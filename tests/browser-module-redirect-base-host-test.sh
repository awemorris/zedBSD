#!/bin/sh
# Checks a module script whose fetch is redirected, in the page's origin and to
# another one that allows it: it runs, import.meta.url, its imports and its
# import() go by the URL the response came from, two URLs that lead to one are
# two modules, and a response that does not allow the page still fails.
# Last line: browser-module-redirect-base-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-redirect-base-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-module-redirect-base}
name=browser-module-redirect-base-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# /r/PATH leads to /PATH here, /to/PATH to /PATH at the other origin; what does not start with /shut/ may be read by any origin.
cat > "$work/server.py" <<'PY'
import http.server
import sys
import threading

PAGE = b"""<!DOCTYPE html><meta charset=utf-8><script>
const say = (...words) => console.log('T ' + words.join(' ').replace(/127\\.0\\.0\\.1:\\d+/g, (host) => host === location.host ? 'A' : 'B'));
const load = (url) => new Promise((done) => {
  const script = document.createElement('script');
  script.type = 'module';
  script.onload = () => { say('load', url); done(); };
  script.onerror = () => { say('error', url); done(); };
  script.src = url;
  document.head.append(script);
});
const take = (url, options) => import(url, options).then((m) => say('import', url, JSON.stringify(m)), (e) => say('import', url, e.name));
(async () => {
  await load('/r/one/mod.js');
  await take('/r/one/mod.js');
  await load('/r/r/two/mod.js');
  await take('/r/three/mod.js');
  await take('/three/mod.js');
  await load('/to/far/mod.js');
  await take('/to/far2/mod.js');
  await take('/r/one/mod.js#part');
  await load('/to/shut/mod.js');
  await load('/r/missing');
  await take('/r/data.json', { with: { type: 'json' } });
  await take('/r/four/throw.js');
  console.log('T end');
})();
</script>"""
MODULE = b"""import { at } from './dep.js';
say('run', import.meta.url, import.meta.resolve('./x.js'), at, (await import('./dep.js?later')).at);
export const v = 1;
"""
ports = {}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def answer(self, code, body, kind, location=None):
        self.send_response(code)
        if location is not None:
            self.send_header('Location', location)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        if not self.path.startswith('/shut/'):
            self.send_header('Access-Control-Allow-Origin', '*')
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/page.html':
            self.answer(200, PAGE, 'text/html')
        elif path.startswith('/r/'):
            self.answer(302, b'', 'text/plain', path[2:])
        elif path.startswith('/to/'):
            self.answer(302, b'', 'text/plain', 'http://127.0.0.1:%d%s' % (ports['B'], path[3:]))
        elif path.endswith('/dep.js'):
            self.answer(200, b'export const at = import.meta.url;', 'text/javascript')
        elif path.endswith('/mod.js'):
            self.answer(200, MODULE, 'text/javascript')
        elif path.endswith('/throw.js'):
            self.answer(200, b'throw new RangeError("thrown");', 'text/javascript')
        elif path == '/data.json':
            self.answer(200, b'{"j":1}', 'application/json')
        else:
            self.answer(404, b'', 'text/javascript')


servers = {}
for role in 'AB':
    servers[role] = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    ports[role] = servers[role].server_address[1]
threading.Thread(target=servers['B'].serve_forever, daemon=True).start()
with open(sys.argv[1], 'w') as out:
    out.write(str(ports['A']))
servers['A'].serve_forever()
PY

cat > "$work/expected" <<'TEXT'
T run http://A/one/mod.js http://A/one/x.js http://A/one/dep.js http://A/one/dep.js?later
T load /r/one/mod.js
T import /r/one/mod.js {"v":1}
T run http://A/two/mod.js http://A/two/x.js http://A/two/dep.js http://A/two/dep.js?later
T load /r/r/two/mod.js
T run http://A/three/mod.js http://A/three/x.js http://A/three/dep.js http://A/three/dep.js?later
T import /r/three/mod.js {"v":1}
T run http://A/three/mod.js http://A/three/x.js http://A/three/dep.js http://A/three/dep.js?later
T import /three/mod.js {"v":1}
T run http://B/far/mod.js http://B/far/x.js http://B/far/dep.js http://B/far/dep.js?later
T load /to/far/mod.js
T run http://B/far2/mod.js http://B/far2/x.js http://B/far2/dep.js http://B/far2/dep.js?later
T import /to/far2/mod.js {"v":1}
T run http://A/one/mod.js#part http://A/one/x.js http://A/one/dep.js http://A/one/dep.js?later
T import /r/one/mod.js#part {"v":1}
T error /to/shut/mod.js
T error /r/missing
T import /r/data.json {"default":{"j":1}}
T import /r/four/throw.js RangeError
T end
TEXT

: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

# The lines sorted: load comes before or after what an await in the module holds back.
failed=0
sort "$work/expected" > "$work/wanted"
for mode in "" "--async" "--async --threads"; do
	timeout 60 "$browser" --run $mode --settle-ms=1500 "http://127.0.0.1:$port/page.html" > "$work/out.txt" 2>&1
	grep '^T ' "$work/out.txt" | sort > "$work/got"
	diff "$work/wanted" "$work/got" || { echo "$name: differs ($mode)"; failed=1; }
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
