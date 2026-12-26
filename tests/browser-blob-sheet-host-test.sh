#!/bin/sh
# Checks the style sheets object URLs (blob:...) name: in a link, an @import, a
# frame and with a crossorigin attribute; revoked after the load event; of other
# types; unknown URLs; the CSSOM of the link's sheet; and a long chain of them,
# each importing the next, which must not need a deep stack.
# Last line: browser-blob-sheet-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blob-sheet-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-blob-sheet}
name=browser-blob-sheet-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8>
<body><iframe id=f src="frame.html"></iframe>
<script>
function chk(name, got, want) { console.log('CHK ' + name + (got === want ? ' OK' : ' FAIL got=' + JSON.stringify(got) + ' want=' + JSON.stringify(want))); }
function url(text, type) { return URL.createObjectURL(new Blob([text], type === null ? {} : { type: type || 'text/css' })); }
function color(cls, doc) {
  var e = (doc || document).createElement('div');
  e.className = cls;
  (doc || document).body.appendChild(e);
  return (doc || document).defaultView.getComputedStyle(e).color;
}
function link(href, doc, cors) {
  return new Promise(function (resolve) {
    var l = (doc || document).createElement('link');
    l.rel = 'stylesheet';
    l.href = href;
    if (cors) l.crossOrigin = 'anonymous';
    l.onload = function () { resolve([ 'load', l ]); };
    l.onerror = function () { resolve([ 'error', l ]); };
    (doc || document).head.appendChild(l);
  });
}
function rules(l) { try { return String(l.sheet.cssRules.length); } catch (e) { return '!' + e.name; } }
onload = async function () {
  var r, u, inner, s;
  u = url('.a{color:rgb(1,0,0)}');
  r = await link(u);
  URL.revokeObjectURL(u);
  chk('link', r[0], 'load');
  chk('link style', color('a'), 'rgb(1, 0, 0)');
  chk('href', r[1].sheet && r[1].sheet.href, u);
  chk('rules', rules(r[1]), '1');
  try { r[1].sheet.insertRule('.b{color:rgb(2,0,0)}', 1); } catch (e) { }
  chk('inserted', color('b'), 'rgb(2, 0, 0)');
  chk('after the edit', color('a'), 'rgb(1, 0, 0)');

  // A sheet that imports another Blob's.
  inner = url('.c{color:rgb(3,0,0)}');
  r = await link(url('@import "' + inner + '"; .d{color:rgb(4,0,0)}'));
  chk('importing', r[0], 'load');
  chk('imported style', color('c'), 'rgb(3, 0, 0)');
  chk('importing style', color('d'), 'rgb(4, 0, 0)');
  s = document.createElement('style');
  s.textContent = '@import "' + url('.e{color:rgb(5,0,0)}') + '";';
  document.head.appendChild(s);
  await new Promise(function (go) { s.onload = go; setTimeout(go, 500); });
  chk('style import', color('e'), 'rgb(5, 0, 0)');

  // A frame's Blob that imports another of its own.
  s = document.getElementById('f').contentWindow;
  inner = s.eval("URL.createObjectURL(new Blob(['.m{color:rgb(12,0,0)}'], {type: 'text/css'}))");
  r = await link(s.eval("URL.createObjectURL(new Blob(['@import \"" + inner + "\";'], {type: 'text/css'}))"), s.document);
  chk('frame import', r[0] + color('m', s.document), 'loadrgb(12, 0, 0)');

  // The types: none is taken, another is refused.
  r = await link(url('.g{color:rgb(6,0,0)}', null));
  chk('no type', r[0] + color('g'), 'loadrgb(6, 0, 0)');
  r = await link(url('.h{color:rgb(7,0,0)}', 'text/plain'));
  chk('another type', r[0] + color('h'), 'errorrgb(0, 0, 0)');

  // A URL that names nothing.
  u = url('.i{color:rgb(8,0,0)}');
  URL.revokeObjectURL(u);
  r = await link(u);
  chk('revoked', r[0] + color('i'), 'errorrgb(0, 0, 0)');

  // With CORS, and a frame's document.
  r = await link(url('.j{color:rgb(9,0,0)}'), null, true);
  chk('crossorigin', r[0] + color('j') + rules(r[1]), 'loadrgb(9, 0, 0)1');
  s = document.getElementById('f').contentDocument;
  r = await link(url('.k{color:rgb(10,0,0)}'), s);
  chk('frame', r[0] + color('k', s), 'loadrgb(10, 0, 0)');

  // The computed style is asked for before the sheet is in.
  s = document.createElement('link');
  s.rel = 'stylesheet';
  s.href = url('.l{color:rgb(11,0,0)}');
  document.head.appendChild(s);
  color('l');
  await new Promise(function (go) { s.onload = go; setTimeout(go, 1000); });
  chk('asked at once', color('l'), 'rgb(11, 0, 0)');
  console.log('DONE');
};
</script>
EOT
cat > "$work/chain.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
var u = null, i, l;
for (i = 0; i < 6000; i++) u = URL.createObjectURL(new Blob([(u ? '@import "' + u + '";' : '') + '.n{top:1px}'], { type: 'text/css' }));
l = document.createElement('link');
l.rel = 'stylesheet';
l.href = u;
l.onload = l.onerror = function (e) { console.log('CHAIN ' + e.type); };
document.head.appendChild(l);
</script>
EOT
printf '<!doctype html><body>frame' > "$work/frame.html"

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([browser, '--run', '--settle-ms=4000', 'http://127.0.0.1:%d/index.html' % server.server_address[1]],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
lines = result.stdout.decode('utf-8', 'replace').splitlines()
checks = [line for line in lines if line.startswith('CHK ')]
bad = [line for line in checks if not line.endswith(' OK')]
for line in bad:
    print(line)
print('checks', len(checks))
small = subprocess.run(['sh', '-c', 'ulimit -s 256; exec "$@"', 'sh', browser, '--run', '--settle-ms=6000', 'http://127.0.0.1:%d/chain.html' % server.server_address[1]],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
chain = small.returncode == 0 and 'CHAIN load' in small.stdout.decode('utf-8', 'replace').splitlines()
if not chain:
    print('FAIL chain', small.returncode, small.stdout.decode('utf-8', 'replace')[-300:])
sys.exit(0 if chain and result.returncode == 0 and 'DONE' in lines and not bad and len(checks) == 17 else 1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
