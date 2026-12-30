#!/bin/sh
# Checks the faces a script makes from the bytes of a font (new FontFace(name, buffer)):
# they load whatever the page's font-src says and whatever the script then does with its
# buffer, in the document and in a frame's, and what they hold is given back.
# Last line: browser-font-face-bytes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-bytes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-font-face-bytes-host-test
export BROWSER_UNDER_TEST=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$BROWSER_UNDER_TEST" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
font=$root/build/browser-linux/share/fonts/keiland-math.ttf
[ -f "$font" ] || { echo "$name: FAIL (font)"; exit 1; }
cp "$font" "$work/font.ttf" || exit 1

# The behaviour: a text of the face is as wide as one of the same font fetched by a rule.
cat > "$work/show.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><meta http-equiv=Content-Security-Policy content="font-src 'none'">
<body><span id=s style="font:40px monospace">Wide text iii</span><iframe id=f srcdoc="<body><span style='font:40px monospace'>Wide text iii</span>"></iframe><script>
const width = e => { e.ownerDocument.body.offsetHeight; return e.getBoundingClientRect().width.toFixed(1); };
const wait = t => new Promise(r => setTimeout(r, t));
const check = (n, ok) => console.log((ok ? 'ok: ' : 'FAIL: ') + n);
onload = async () => {
  const bytes = await (await fetch('font.ttf')).arrayBuffer(), plain = width(s), copy = bytes.slice(0);
  const a = new FontFace('A', copy);
  new Uint8Array(copy).fill(0);
  await a.load().catch(() => {});
  check('loads with font-src none and the buffer written over', a.status === 'loaded');
  document.fonts.add(a); s.style.fontFamily = 'A,monospace'; await document.fonts.ready; await wait(100);
  const shown = width(s);
  check('shown', shown !== plain);
  document.fonts.delete(a); await wait(100);
  check('deleted', width(s) === plain);
  document.fonts.add(a); await wait(100);
  check('added again', width(s) === shown);
  const doc = f.contentDocument, t = doc.querySelector('span');
  doc.fonts.add(a); t.style.fontFamily = 'A,monospace'; await doc.fonts.ready; await wait(100);
  check('shown in a frame', width(t) === shown);
  const bad = new FontFace('X', bytes.slice(0, 5000));
  check('broken', await bad.load().then(() => '', e => e.name) === 'SyntaxError' && bad.status === 'error');
  check('a url is refused', await new FontFace('U', 'url(font.ttf)').load().then(() => 0, e => 1) === 1);
  console.log('done');
};
</script>
HTML

# The memory: faces made and let go.
cat > "$work/hold.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body><p>text<script>
(async () => {
  const count = +new URLSearchParams(location.search).get('n'), bytes = await (await fetch('font.ttf')).arrayBuffer();
  for (let i = 0; i < count; i++) await new FontFace('F' + i, bytes.slice(0)).load();
  console.log('done');
})();
</script>
HTML
/usr/bin/python3 - "$work" <<'PY'
import functools, http.server, os, subprocess, sys, threading
class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=sys.argv[1]))
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d/' % server.server_address[1]
def run(page):
    p = subprocess.Popen([os.environ['BROWSER_UNDER_TEST'], '--run', '--threads', '--settle-ms=6000', base + page],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    out = p.stdout.read()
    use = os.wait4(p.pid, 0)[2]
    return [l for l in out.splitlines() if l.startswith(('ok:', 'FAIL:', 'done'))], use.ru_maxrss // 1024
failed = 0
lines, _ = run('show.html')
print('\n'.join(l for l in lines if l != 'done'))
if lines.count('done') != 1 or len(lines) != 8 or any(l.startswith('FAIL') for l in lines): failed += 1
none, few = run('hold.html?n=0')
all_, many = run('hold.html?n=60')
ok = none == ['done'] and all_ == ['done'] and many - few < 60
print('%s: 60 faces let go take %d MB at most (the font is 0.6 MB)' % ('ok' if ok else 'FAIL', many - few))
sys.exit(1 if failed or not ok else 0)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
