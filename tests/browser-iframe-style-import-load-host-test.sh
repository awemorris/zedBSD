#!/bin/sh
# Checks the load and error events of <style> elements that @import others in a
# frame's document: ones a script adds (in the document and in a shadow tree)
# fire once their imports are in, a missing import is an error of the style or
# link that names it and not of what imports that one, a style taken out fires
# nothing, and the events of the frame's own styles and links come before its
# load, with the engine on the caller's thread and on threads of its own.
# Last line: browser-iframe-style-import-load-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-style-import-load-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-style-import-load}
name=browser-iframe-style-import-load-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, time

PAGE = b'''<!DOCTYPE html><meta charset="utf-8">
<script>var log = []; function say(what) { log.push(what); }</script>
<iframe id="own" src="/frame.html"></iframe>
<iframe id="added" src="/plain.html"></iframe>
<script>
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
window.onload = async function () {
  console.log('RES own ' + log.join(' '));
  var view = document.getElementById('added').contentWindow, inside = view.document;
  function add(name, css, where, link) {
    var made = inside.createElement(link ? 'link' : 'style');
    if (link) { made.rel = 'stylesheet'; made.href = css; } else made.textContent = css;
    made.onload = function () { say(name + ':load:' + view.getComputedStyle(inside.body).color); };
    made.onerror = function () { say(name + ':error'); };
    (where || inside.head).append(made);
    return made;
  }
  async function one(name, css, where, link) {
    log = [];
    var made = add(name, css, where, link);
    await wait(500);
    console.log('RES ' + (log.join(' ') || name + ':none'));
    return made;
  }
  var kept = await one('slow', '@import "/slow.css?1";');
  await one('chain', '@import "/chain.css";');
  await one('missing', '@import "/missing.css"; p {}');
  await one('below', '@import "/broken.css";');
  await one('link', '/broken.css', null, true);
  await one('linkbelow', '/below.css', null, true);
  var host = inside.createElement('div');
  inside.body.append(host);
  await one('shadow', '@import "/slow.css?2";', host.attachShadow({ mode: 'open' }));
  log = [];
  add('removed', '@import "/slow.css?3";').remove();
  await wait(500);
  console.log('RES removed:' + log.length);
  log = [];
  kept.textContent = '@import "/slow.css?4";';
  await wait(500);
  console.log('RES again:' + log.length);
  console.log('RES done');
};
</script>'''

FRAME = b'''<!DOCTYPE html>
<style onload="parent.say('style')">@import "/slow.css?5";</style>
<link rel="stylesheet" href="/slow.css?6" onload="parent.say('link')">
<body onload="parent.say('frame')">'''

GREEN = b'body{color:rgb(0,128,0)}'
SHEETS = {
    '/slow.css': GREEN,
    '/chain.css': b'@import "/slow.css?7";',
    '/broken.css': b'@import "/missing.css";',
    '/below.css': b'@import "/broken.css";',
}

WANT = [
    'own link style frame', 'slow:load:rgb(0, 128, 0)', 'chain:load:rgb(0, 128, 0)', 'missing:error',
    'below:load:rgb(0, 128, 0)', 'link:error', 'linkbelow:load:rgb(0, 128, 0)', 'shadow:load:rgb(0, 128, 0)',
    'removed:0', 'again:2', 'done',
]

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split('?')[0]
        code, kind = 200, 'text/html'
        if path == '/':
            body = PAGE
        elif path == '/frame.html':
            body = FRAME
        elif path == '/plain.html':
            body = b'<!DOCTYPE html><body>'
        elif path in SHEETS:
            kind, body = 'text/css', SHEETS[path]
        else:
            code, body = 404, b''
        if path == '/slow.css':
            time.sleep(0.1)
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
if len(sys.argv) > 2:
    print('http://127.0.0.1:%d/' % srv.server_port, flush=True)
    time.sleep(float(sys.argv[2]))
    sys.exit(0)
wrong = 0
for mode in ([], ['--threads']):
    r = subprocess.run([sys.argv[1], '--run', '--async'] + mode + ['--settle-ms=9000', 'http://127.0.0.1:%d/' % srv.server_port],
                       capture_output=True, text=True, errors='replace', timeout=60)
    got = [line[4:] for line in (r.stdout + r.stderr).splitlines() if line.startswith('RES ')]
    if got and got[0].startswith('own '):
        # The two arrive together: only that both come before the frame's load is checked.
        got[0] = 'own ' + ' '.join(sorted(got[0].split()[1:3])) + ''.join(' ' + w for w in got[0].split()[3:])
    if r.returncode != 0 or got != WANT:
        wrong = 1
        print('FAIL', mode, 'rc', r.returncode)
        for line in got:
            print('  ' + ('  ' if line in WANT else '! ') + line)
sys.exit(wrong)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
