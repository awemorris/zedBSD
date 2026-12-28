#!/bin/sh
# Checks the @import rules of <style> elements in the documents of iframes
# (from a src, a srcdoc, a script's document.write, and elements a script puts
# into a frame without a src) on the Linux host, with the frames on the page's
# thread and on their own (--threads): the imported rules apply before the
# importing sheet's own, nested imports, media and layers hold, a URL is
# resolved against the frame's document, a sheet that cannot be fetched keeps
# nothing back, and the frame's load waits for the sheets.  The lines are those
# of Chromium 156.
# Last line: browser-iframe-style-import-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-style-import-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-style-import}
name=browser-iframe-style-import-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/expected.txt" <<'EOF'
CHK src load: a=rgb(1, 0, 0) b=rgb(0, 2, 0) c=rgb(0, 0, 3) d=rgb(0, 0, 0) e=rgb(5, 0, 0) f=rgb(0, 0, 0)
CHK srcdoc load: a=rgb(1, 0, 0) b=rgb(0, 2, 0) c=rgb(0, 0, 3) d=rgb(0, 0, 0) e=rgb(5, 0, 0) f=rgb(0, 0, 0)
CHK write load: a=rgb(1, 0, 0) b=rgb(0, 2, 0) c=rgb(0, 0, 3) d=rgb(0, 0, 0) e=rgb(5, 0, 0) f=rgb(0, 0, 0)
CHK blank first: a=rgb(0, 0, 0) b=rgb(0, 2, 0)
CHK blank load: a=rgb(1, 0, 0) b=rgb(0, 2, 0) c=rgb(0, 0, 3) d=rgb(0, 0, 0) e=rgb(5, 0, 0) f=rgb(0, 0, 0)
CHK blank edited: a=rgb(9, 0, 0) b=rgb(0, 8, 0)
CHK blank removed: a=rgb(0, 0, 0) b=rgb(0, 0, 0)
CHK base: a=rgb(7, 0, 0)
CHK shadow: s=rgb(1, 0, 0)
END
EOF

cat > "$work/run.py" <<'PY'
import http.server
import subprocess
import sys
import threading
import time

STYLE = ('<style>@import "slow.css?NAME"; @import url(print.css) print; @import "layered.css" layer(x);'
         ' .b{color:rgb(0,2,0)} .f{color:rgb(0,0,0)}</style>')
MISSING = '<style>@IMPORT "missing.css";</style>'
BODY = '<p class=a>a<p class=b>b<p class=c>c<p class=d>d<p class=e>e<p class=f>f'
FRAME = '<!DOCTYPE html>' + STYLE + MISSING + BODY

PAGE = '''<!DOCTYPE html><meta charset=utf-8><body><script>
var FRAME = %r, STYLE = %r, MISSING = %r, BODY = %r;
var wait = ms => new Promise(r => setTimeout(r, ms));
function frame() { var f = document.createElement('iframe'); f.style.cssText = 'width:300px;height:200px'; return f; }
function colors(f, names) {
  return names.map(n => n + '=' + f.contentWindow.getComputedStyle(f.contentDocument.querySelector('.' + n)).color).join(' ');
}
var all = ['a', 'b', 'c', 'd', 'e', 'f'];
function heard(f) { return new Promise(r => { f.onload = r; }); }
async function loaded(name, start) {
  var f = frame();
  await start(f);
  console.log('CHK ' + name + ' load: ' + colors(f, all));
  f.remove();
}
(async () => {
  await loaded('src', f => { f.src = 'frame.html?src'; document.body.append(f); return heard(f); });
  await loaded('srcdoc', f => { f.srcdoc = FRAME.replace('NAME', 'srcdoc'); document.body.append(f); return heard(f); });
  await loaded('write', async f => {
    document.body.append(f);
    await wait(50);
    f.contentDocument.open();
    f.contentDocument.write(FRAME.replace('NAME', 'write'));
    f.contentDocument.close();
    await heard(f);
  });

  var f = frame();
  document.body.append(f);
  await wait(50);
  var d = f.contentDocument, w = f.contentWindow;
  d.body.innerHTML = BODY;
  var s = d.createElement('style');
  s.textContent = /<style[^>]*>(.*?)<\\/style>/.exec(STYLE)[1].replace('NAME', 'blank');
  d.head.append(s);
  var m = d.createElement('style');
  m.textContent = /<style[^>]*>(.*?)<\\/style>/.exec(MISSING)[1];
  d.head.append(m);
  console.log('CHK blank first: ' + colors(f, ['a', 'b']));
  for (var i = 0; i < 60 && !colors(f, ['c']).includes('3)'); i++)
    await wait(50);
  console.log('CHK blank load: ' + colors(f, all));

  s.sheet.cssRules[0].styleSheet.insertRule('.a{color:rgb(9,0,0)}', s.sheet.cssRules[0].styleSheet.cssRules.length);
  s.sheet.insertRule('.b{color:rgb(0,8,0)}', s.sheet.cssRules.length);
  console.log('CHK blank edited: ' + colors(f, ['a', 'b']));
  s.remove();
  console.log('CHK blank removed: ' + colors(f, ['a', 'b']));

  var g = frame();
  await new Promise(r => { g.onload = r; g.src = 'sub/base.html'; document.body.append(g); });
  console.log('CHK base: ' + colors(g, ['a']));

  var h = d.createElement('div');
  d.body.append(h);
  var root = h.attachShadow({ mode: 'open' });
  root.innerHTML = '<style>@import "slow.css?shadow";</style><p class=a>s';
  var p = root.querySelector('p');
  w.getComputedStyle(p).color;
  await wait(600);
  console.log('CHK shadow: s=' + w.getComputedStyle(p).color);
  console.log('END');
})();
</script>''' % (FRAME.replace('</', '<\\/'), STYLE.replace('</', '<\\/'), MISSING.replace('</', '<\\/'), BODY)
PAGE = PAGE.replace('<\\\\/', '<\\/')

FILES = {
    '/frame.html': ('text/html', FRAME),
    '/sub/base.html': ('text/html', '<!DOCTYPE html><style>@import "own.css";</style><p class=a>a'),
    '/sub/own.css': ('text/css', '.a{color:rgb(7,0,0)}'),
    '/slow.css': ('text/css', '@import "nested.css"; .a{color:rgb(1,0,0)} .b{color:rgb(1,1,1)}'),
    '/nested.css': ('text/css', '.a{color:rgb(3,3,3)} .c{color:rgb(0,0,3)}'),
    '/print.css': ('text/css', '.d{color:rgb(4,4,4)}'),
    '/layered.css': ('text/css', '.e{color:rgb(5,0,0)} .f{color:rgb(6,6,6)}'),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition('?')
        kind, text = FILES.get(path, (None, ''))
        if path in ('/slow.css', '/nested.css'):
            time.sleep(0.2)
        body = text.replace('NAME', query).encode()
        if path == '/':
            kind, body = 'text/html', PAGE.encode()
        self.send_response(200 if kind else 404)
        self.send_header('Content-Type', (kind or 'text/plain') + '; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
done = subprocess.run(sys.argv[2:] + ['http://127.0.0.1:%d/' % server.server_port],
                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
lines = []
for line in done.stdout.decode('utf-8', 'replace').splitlines():
    at = line.find('CHK ')
    if at >= 0:
        lines.append(line[at:].split('", source:')[0])
    elif line.strip() == 'END' or '"END"' in line:
        lines.append('END')
with open(sys.argv[1], 'w') as out:
    out.write('\n'.join(lines) + '\n')
if done.returncode != 0:
    print(done.stdout.decode('utf-8', 'replace')[-2000:])
    sys.exit(1)
PY

failed=0
for threads in "" --threads; do
	out="$work/result$threads.txt"
	/usr/bin/python3 -I "$work/run.py" "$out" "$browser" --run --async $threads --settle-ms=9000 || failed=1
	diff "$work/expected.txt" "$out" || { echo "$name: the lines differ ($threads)"; failed=1; }
done
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
