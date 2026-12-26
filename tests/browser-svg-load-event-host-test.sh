#!/bin/sh
# Checks the load event of svg elements (SVG 2 section 15.5): each outermost
# svg element of a document hears it once the document is complete and before
# the window's load, through its onload attribute, a listener of its own or a
# capturing one above it; it does not bubble, an element a script took away
# (before the load or in an earlier listener) hears none, a listener that
# throws or removes its frame stops nothing else, and the documents of frames
# (srcdoc and an SVG document) do the same.
# Last line: browser-svg-load-event-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-load-event-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-load-event}
name=browser-svg-load-event-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

MAIN = b'''<!DOCTYPE html><meta charset="utf-8"><script>
var L = (...a) => console.log('CHK', ...a);
document.addEventListener('DOMContentLoaded', () => L('DOMContentLoaded'));
document.addEventListener('load', () => L('BAD bubbled'));
addEventListener('load', () => L('window load'));
</script><body>
<svg onload="L('attribute', evt.type, this === evt.target, evt.bubbles, evt.isTrusted, document.readyState)"></svg>
<svg id="own"></svg>
<div id="above"><svg id="under"></svg></div>
<svg><foreignObject><svg style="display:none" onload="L('in foreignObject')"></svg></foreignObject></svg>
<svg onload="L('throws'); throw new Error('expected')"></svg>
<svg id="gone" onload="L('BAD removed by a script')"></svg>
<svg onload="L('removes'); next.remove()"></svg><svg id="next" onload="L('BAD removed by a listener')"></svg>
<svg onload="L('last')"></svg>
<script>
gone.remove();
own.addEventListener('load', () => L('listener'));
above.addEventListener('load', e => L('captured', e.target.id, e.eventPhase), true);
above.addEventListener('load', () => L('BAD bubbled'));
const made = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
made.setAttribute('onload', "L('made')");
document.body.append(made);
const frame = src => new Promise(done => {
  const f = document.createElement('iframe');
  f.onload = () => { L('frame load'); done(f); };
  if (src[0] === '/') f.src = src; else f.srcdoc = src;
  document.body.append(f);
});
addEventListener('load', () => setTimeout(async () => {
  await frame('<svg onload="parent.L(\\'srcdoc\\', document.readyState)"></svg>');
  await frame('/doc.svg');
  let heard;
  const left = new Promise(done => heard = done);
  window.leave = () => { L('leaves'); f.remove(); heard(); };
  const f = document.createElement('iframe');
  f.onload = () => L('BAD load of a removed frame');
  f.srcdoc = '<svg onload="parent.leave()"></svg><svg onload="parent.L(\\'BAD after removal\\')"></svg><body onload="parent.L(\\'BAD window after removal\\')">';
  document.body.append(f);
  await left;
  setTimeout(() => L('end'), 100);
}, 0));
</script>'''

SVG = b'''<svg xmlns="http://www.w3.org/2000/svg" onload="parent.L('svg document', evt.target === document.documentElement, this === window)"/>'''

WANT = '''DOMContentLoaded
attribute load true false true complete
listener
captured under 1
in foreignObject
throws
removes
last
made
window load
srcdoc complete
frame load
svg document true false
frame load
leaves
end'''.split('\n')


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/':
            code, kind, body = 200, 'text/html', MAIN
        elif path == '/doc.svg':
            code, kind, body = 200, 'image/svg+xml', SVG
        else:
            code, kind, body = 404, 'text/plain', b''
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
r = subprocess.run([sys.argv[1], '--run', '--async', '--settle-ms=2000', 'http://127.0.0.1:%d/' % srv.server_port],
                   capture_output=True, text=True, errors='replace', timeout=30)
got = [line[line.index('CHK ') + 4:].strip() for line in (r.stdout + r.stderr).splitlines() if 'CHK ' in line]
if r.returncode == 0 and got == WANT:
    sys.exit(0)
print('rc', r.returncode)
for i in range(max(len(got), len(WANT))):
    a = got[i] if i < len(got) else None
    b = WANT[i] if i < len(WANT) else None
    if a != b:
        print('got:', repr(a), '| want:', repr(b))
sys.exit(1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
