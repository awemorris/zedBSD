#!/bin/sh
# Checks load/error events on external and inline module scripts (both parser-inserted
# and dynamically inserted) for missing dependencies, syntax errors, bare specifiers,
# runtime throws, and successful execution.
# Last line: browser-module-script-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-script-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-module-script-events}
name=browser-module-script-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

JS = 'text/javascript'
FILES = {
    '/dep-missing.js': (JS, b'import "/nofile.js"; globalThis.L.push("dep ran");'),
    '/syntax.js': (JS, b'let 1 = ;'),
    '/throws.js': (JS, b'throw new Error("t");'),
    '/ok.js': (JS, b'globalThis.L.push("ok ran");'),
}

HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
globalThis.L = [];
globalThis.P = [];
window.addEventListener('error', function(e) {
  if (e.target === window) L.push('window ' + (e.error && e.error.name));
});
</script>
<script type="module" onerror="P.push('p-inline-err')" onload="P.push('p-inline-load')">import "/nofile.js";</script>
<script type="module" src="/syntax.js" onerror="P.push('p-ext-syn-err')" onload="P.push('p-ext-syn-load')"></script>
<script>
function mod(src, text) {
  return new Promise(function(resolve) {
    var s = document.createElement('script'), o = [];
    s.type = 'module';
    s.onload = function() { o.push('load'); setTimeout(done, 50); };
    s.onerror = function() { o.push('error'); setTimeout(done, 50); };
    function done() {
      if (resolve) {
        var r = resolve;
        resolve = null;
        r(o.concat(L.splice(0)).join());
      }
    }
    if (src) s.src = src;
    else s.textContent = text;
    document.head.append(s);
    setTimeout(done, 700);
  });
}
window.onload = async function() {
  L.splice(0);
  console.log('RES parser=' + P.join(','));
  var cases = [
    ['inline dep missing', null, 'import "/nofile.js"', 'error'],
    ['inline dep of dep', null, 'import "/dep-missing.js"', 'error'],
    ['inline syntax', null, 'let 1 =', 'window SyntaxError'],
    ['inline dep syntax', null, 'import "/syntax.js"', 'window SyntaxError'],
    ['inline throws', null, 'throw new Error("a")', 'window Error'],
    ['inline ok', null, 'L.push("ran")', 'ran'],
    ['inline bare', null, 'import "bare"', 'window TypeError'],
    ['ext syntax', '/syntax.js', null, 'load,window SyntaxError'],
    ['ext missing', '/nofile.js', null, 'error'],
    ['ext dep missing', '/dep-missing.js', null, 'error'],
    ['ext throws', '/throws.js', null, 'load,window Error'],
    ['ext ok', '/ok.js', null, 'load,ok ran'],
  ];
  var bad = 0;
  for (var i = 0; i < cases.length; i++) {
    var got = await mod(cases[i][1], cases[i][2]);
    if (got !== cases[i][3]) {
      console.log('MISMATCH ' + cases[i][0] + ' got=' + JSON.stringify(got) + ' want=' + JSON.stringify(cases[i][3]));
      bad++;
    }
  }
  console.log('DONE bad=' + bad);
};
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        if p == '/':
            code, ct, body = 200, 'text/html', HTML
        elif p in FILES:
            code, (ct, body) = 200, FILES[p]
        else:
            code, ct, body = 404, 'text/plain', b''
        self.send_response(code)
        self.send_header('Content-Type', ct)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
r = subprocess.run(
    [sys.argv[1], '--run', '--async', '--settle-ms=8000', 'http://127.0.0.1:%d/' % srv.server_port],
    capture_output=True, text=True, errors='replace', timeout=30
)
out = r.stdout + r.stderr
if r.returncode != 0 or 'RES parser=p-inline-err,p-ext-syn-load' not in out or 'DONE bad=0' not in out:
    print(out)
    sys.exit(1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
