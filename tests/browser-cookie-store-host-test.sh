#!/bin/sh
# Checks navigator.userActivation and cookieStore against a server on
# 127.0.0.1: the lines the pages of tests/browser-cookie-store/ print are
# those a desktop browser prints (the .want files), with and without threads,
# and a click makes the activation live.
# Last line: browser-cookie-store-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cookie-store-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-cookie-store}
name=browser-cookie-store-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
cp "$root"/tests/browser-cookie-store/* "$work/pages"/ || exit 1

# A page whose click listener tells what the user's activation says.
cat > "$work/pages/click.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style><body>
<div style="height:100px">text</div>
<script>
document.addEventListener('click', function () {
	console.log('TT click = ' + navigator.userActivation.isActive + ',' + navigator.userActivation.hasBeenActive);
});
</script></body>
HTML

cat > "$work/run.py" <<'PY'
import http.server, os, subprocess, sys, threading, urllib.parse

browser = sys.argv[1]
pages = sys.argv[2]

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'
    def log_message(self, *args):
        pass
    def do_GET(self):
        path, _, query = self.path.partition('?')
        name = os.path.basename(path)
        # setcookie?...: the query, decoded, is the Set-Cookie of an empty answer.
        if name == 'setcookie':
            self.send_response(200)
            self.send_header('Set-Cookie', urllib.parse.unquote(query))
            self.send_header('Content-Type', 'text/plain')
            self.end_headers()
            return
        full = os.path.join(pages, name)
        if not os.path.isfile(full):
            self.send_response(404)
            self.end_headers()
            return
        with open(full, 'rb') as stream:
            body = stream.read()
        self.send_response(200)
        kind = 'text/javascript' if name.endswith('.js') else 'text/html'
        self.send_header('Content-Type', kind + '; charset=utf-8')
        self.end_headers()
        self.wfile.write(body)

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
HOME = 'http://127.0.0.1:%d' % server.server_address[1]

def run(page, extra):
    result = subprocess.run([browser, '--run'] + extra + [HOME + '/' + page], capture_output=True, text=True, errors='replace', timeout=90)
    return [line[line.index('TT '):] for line in result.stdout.splitlines() if 'TT ' in line]

def compare(label, got, want):
    wrong = ['line %d: got %r want %r' % (i, got[i] if i < len(got) else None, want[i] if i < len(want) else None)
             for i in range(max(len(got), len(want))) if (got[i] if i < len(got) else None) != (want[i] if i < len(want) else None)]
    if wrong:
        print('FAIL: %s (%d of %d)%s' % (label, len(want) - len(wrong), len(want), ''.join('\n    ' + w for w in wrong[:10])))
        return 1
    print('ok: %s (%d)' % (label, len(want)))
    return 0

def wanted(page):
    with open(os.path.join(pages, page + '.want'), encoding='utf-8') as stream:
        return stream.read().splitlines()

failed = compare('activation', run('activation.html', ['--settle-ms=1000']), wanted('activation'))
failed += compare('click', run('click.html', ['--settle-ms=500', '--click=20,20']), ['TT click = true,true'])
for mode, extra in [('sync', []), ('threads', ['--threads'])]:
    label = 'store' if mode == 'sync' else 'store with threads'
    failed += compare(label, run('store.html', ['--settle-ms=6000'] + extra), wanted('store'))
    # The change page has a frame, which only the asynchronous loader loads on the page's thread.
    label = 'change' if mode == 'sync' else 'change with threads'
    failed += compare(label, run('change.html', ['--settle-ms=12000'] + (extra or ['--async'])), wanted('change'))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work/pages"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
