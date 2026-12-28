#!/bin/sh
# Checks which sheets the load of an iframe waits for on the Linux host, with
# the frames on the page's thread and on their own (--threads): an @import of
# a fragment alone or of a file: URL (in a <style> or a linked sheet, in a
# frame that is shown or not) keeps no load back, a relative @import in a
# data: document asks for nothing, and an @import that a script puts in while
# the frame loads (an element, its text, a new base) is waited for.  The lines
# are those of Chromium 156.
# Last line: browser-iframe-import-location-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-import-location-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-import-location}
name=browser-iframe-import-location-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/expected.txt" <<'EOF'
CHK parent: load
CHK style fragment hidden: load
CHK style fragment shown: load
CHK style file hidden: load
CHK style file shown: load
CHK style after hidden: load
CHK style after shown: load
CHK link fragment hidden: load
CHK link fragment shown: load
CHK link file hidden: load
CHK link file shown: load
CHK link after hidden: load
CHK link after shown: load
CHK data hidden: load
CHK data shown: load
CHK edit none: rgb(0, 0, 0)
CHK edit text: rgb(1, 2, 3)
CHK edit element: rgb(1, 2, 3)
CHK edit deleted: rgb(0, 0, 0)
CHK edit removed: rgb(0, 0, 0)
CHK edit base: rgb(4, 5, 6)
END
asked in data: 0
EOF

cat > "$work/run.py" <<'PY'
import http.server
import subprocess
import sys
import threading
import time

SHEETS = {
    'fragment': '@import "#x"; p{color:rgb(9,9,9)}',
    'file': '@import "file:///nothing/there.css"; p{color:rgb(9,9,9)}',
    'after': '@import "ok.css"; @import "#y"; p{color:rgb(9,9,9)}',
}

PAGE = '''<!DOCTYPE html><meta charset=utf-8><body>
<iframe style="display:none" srcdoc="<style>@import '#z';</style><p>x"></iframe>
<script>
var wait = ms => new Promise(r => setTimeout(r, ms));
var heard = new Promise(r => { window.onload = () => r('load'); });
function frame(hidden) {
  var f = document.createElement('iframe');
  f.style.cssText = hidden ? 'display:none' : 'width:300px;height:100px';
  return f;
}
async function one(name, hidden, src) {
  var f = frame(hidden);
  var load = new Promise(r => { f.onload = () => r('load'); });
  f.src = src;
  document.body.append(f);
  console.log('CHK ' + name + (hidden ? ' hidden: ' : ' shown: ') + await Promise.race([load, wait(2500).then(() => 'none')]));
  f.remove();
}
var edits = {
  none: (d, s) => {},
  text: (d, s) => { s.textContent = '@import "late.css?text";'; },
  element: (d, s) => { var n = d.createElement('style'); n.textContent = '@import "late.css?element";'; d.head.append(n); },
  deleted: (d, s) => { s.textContent = '@import "late.css?deleted";'; s.sheet.deleteRule(0); },
  removed: (d, s) => { s.textContent = '@import "late.css?removed";'; s.remove(); },
  base: (d, s) => { var b = d.createElement('base'); b.href = '/sub/'; d.head.prepend(b); s.textContent = '@import "late.css?base";'; },
};
async function edit(name) {
  var f = frame(false);
  var load = new Promise(r => { f.onload = r; });
  f.src = 'edit.html?' + name;
  document.body.append(f);
  while (!f.contentDocument || !f.contentDocument.querySelector('.last'))
    await wait(20);
  await wait(100);
  edits[name](f.contentDocument, f.contentDocument.querySelector('style'));
  await Promise.race([load, wait(4000)]);
  console.log('CHK edit ' + name + ': ' + f.contentWindow.getComputedStyle(f.contentDocument.querySelector('p')).color);
  f.remove();
}
(async () => {
  console.log('CHK parent: ' + await Promise.race([heard, wait(2500).then(() => 'none')]));
  for (var kind of ['style', 'link'])
    for (var sheet of ['fragment', 'file', 'after'])
      for (var hidden of [1, 0])
        await one(kind + ' ' + sheet, hidden, kind + '.html?' + sheet + hidden);
  for (var hidden of [1, 0])
    await one('data', hidden, 'data:text/html,' + encodeURIComponent('<style>@import "asked.css?' + hidden + '";</style><p>x'));
  for (var name in edits)
    await edit(name);
  console.log('END');
})();
</script>'''

EDIT = '<!DOCTYPE html><style>i{color:red}</style><img src="slow.svg?%s"><p class=last>x'
asked = [0]


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition('?')
        kind, body, status = 'text/css', 'i{margin:1px}', 200
        if path == '/':
            kind, body = 'text/html', PAGE
        elif path == '/style.html':
            kind, body = 'text/html', '<!DOCTYPE html><style>' + SHEETS[query[:-1]] + '</style><p>x'
        elif path == '/link.html':
            kind, body = 'text/html', '<!DOCTYPE html><link rel=stylesheet href="link.css?' + query + '"><p>x'
        elif path == '/link.css':
            body = SHEETS[query[:-1]]
        elif path == '/edit.html':
            kind, body = 'text/html', EDIT % query
        elif path == '/slow.svg':
            time.sleep(0.6)
            kind, body = 'image/svg+xml', '<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"/>'
        elif path in ('/late.css', '/sub/late.css'):
            time.sleep(1.2)
            body = 'p{color:rgb(1,2,3)}' if path == '/late.css' else 'p{color:rgb(4,5,6)}'
        elif path == '/asked.css':
            asked[0] += 1
        elif path != '/ok.css':
            kind, body, status = 'text/plain', '', 404
        body = body.encode()
        self.send_response(status)
        self.send_header('Content-Type', kind + '; charset=utf-8')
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
                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=110)
lines = []
for line in done.stdout.decode('utf-8', 'replace').splitlines():
    at = line.find('CHK ')
    if at >= 0:
        lines.append(line[at:].split('", source:')[0])
    elif line.strip() == 'END' or '"END"' in line:
        lines.append('END')
lines.append('asked in data: %d' % asked[0])
with open(sys.argv[1], 'w') as out:
    out.write('\n'.join(lines) + '\n')
if done.returncode != 0:
    print(done.stdout.decode('utf-8', 'replace')[-2000:])
    sys.exit(1)
PY

failed=0
for threads in "" --threads; do
	out="$work/result$threads.txt"
	/usr/bin/python3 -I "$work/run.py" "$out" "$browser" --run --async $threads --settle-ms=60000 || failed=1
	diff "$work/expected.txt" "$out" || { echo "$name: the lines differ ($threads)"; failed=1; }
done
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
