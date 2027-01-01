#!/bin/sh
# Checks that a view transition of a document in an iframe runs as one of the
# page does: its picture goes from the old state to the new one and it finishes;
# of a document of the page's own origin and of another's, with the view's
# threads and without.
# Last line: browser-iframe-view-transition-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-view-transition-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-view-transition-host-test
work=${1:-$root/build/tmp/browser-iframe-view-transition}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
if BROWSER="$browser" timeout 900 /usr/bin/python3 -I - "$work" <<'PY'
import html, os, subprocess, sys
import urllib.parse

work = sys.argv[1]
browser = os.environ['BROWSER']

# The document in the iframe: a red page turns lime, and a box with a name of its own moves from the left to the right.
INNER = '''<!doctype html><style>html { background: red } body { margin: 0 } html::view-transition-group(*) { animation-duration: 2s; animation-timing-function: linear }
#a { position: absolute; top: 20px; left: 0; width: 20px; height: 20px; background: blue; view-transition-name: a }</style><div id=a></div><script>
const say = text => parent.postMessage(text, '*');
setTimeout(() => {
    const t = document.startViewTransition(() => { document.documentElement.style.background = 'lime'; a.style.left = '80px'; });
    t.ready.then(() => say('ready'));
    t.finished.then(() => say('finished ' + document.getAnimations().length));
}, 300)</script>'''
OUTER = '''<!doctype html><style>body { margin: 0 } iframe { border: 0; width: 100px; height: 60px; display: block }</style><iframe %s></iframe>
<script>onmessage = e => console.log(e.data); setInterval(() => 0, 50)</script>'''
pages = {
    'same': 'srcdoc="%s"' % html.escape(INNER),
    'other': 'src="data:text/html,%s"' % urllib.parse.quote(INNER),
}
failed = 0

def check(what, got, good):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', what, got))
    failed += not good

def drawn(path, at, ways):
    """The colors of the ground and of the middle of the box's row after a time."""
    out = os.path.join(work, 'page.ppm')
    subprocess.run([browser, '--render', *ways, '--settle-ms=%d' % at, '--width=100', '--height=60', '--output=' + out, path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
    data = open(out, 'rb').read().split(b'\n', 3)[3]
    pixel = lambda x, y: tuple(data[(y * 100 + x) * 3:][:3])
    row = [x for x in range(100) if pixel(x, 30)[2] > 200]
    return pixel(50, 55), (row[0], row[-1]) if row else None

for page, source in pages.items():
    path = os.path.join(work, page + '.html')
    open(path, 'w').write(OUTER % source)
    for ways in ([], ['--threads']):
        what = ' '.join([page, *ways])

        # The script's side, once it is over.
        if not ways:
            run = subprocess.run([browser, '--run', path, '--settle-ms=4000'], capture_output=True, text=True, timeout=60)
            lines = run.stdout.splitlines()
            check(what + ' script', lines, lines == ['ready', 'finished 0'])

        # The pictures before it, in the middle of the two seconds and after them.
        ground, box = drawn(path, 200, ways)
        check(what + ' before', (ground, box), ground == (255, 0, 0) and box == (0, 19))
        ground, box = drawn(path, 1300, ways)
        check(what + ' middle', (ground, box), 60 < ground[0] < 200 and 60 < ground[1] < 200 and box is not None and 20 < box[0] < 60 and box[1] - box[0] == 19)
        ground, box = drawn(path, 3500, ways)
        check(what + ' after', (ground, box), ground == (0, 255, 0) and box == (80, 99))
sys.exit(1 if failed else 0)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
