#!/bin/sh
# Checks that an <object> or <embed> whose HTML document has loaded is a
# replaced box, 300 by 150 unless its attributes or its style size it, and
# shows the document: also when the page was laid out before the document
# came, when scripts insert the element or give it other data, and inside an
# iframe.  One whose document cannot be loaded keeps its fallback content.
# The expected sizes are Chromium's.
# Last line: browser-object-embed-document-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-embed-document-box-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-object-embed-document-box-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body{margin:0}.c{height:160px;overflow:hidden}</style>
<div class="c"><object class="t" id="attr" data="doc.html" width="100" height="50">fallback</object></div>
<div class="c"><embed class="t" id="embed-attr" src="doc.html" width="100" height="50"></div>
<div class="c"><object class="t" id="auto" data="doc.html">fallback</object></div>
<div class="c"><embed class="t" id="embed-auto" src="doc.html"></div>
<div class="c"><object class="t" id="css" data="doc.html" width="10" height="10" style="width:120px;height:44px">fallback</object></div>
<div class="c"><embed class="t" id="embed-css" src="doc.html" style="width:120px;height:44px"></div>
<div class="c" style="width:200px;height:60px"><object class="t" id="percent" data="doc.html" width="50%" height="100%">fallback</object></div>
<div class="c"><object class="t" id="block" data="doc.html" style="display:block;border:2px solid;padding:3px">fallback</object></div>
<div class="c"><object class="t" id="none" data="doc.html" style="display:none">fallback</object></div>
<div class="c"><object data="missing.html" width="90" height="30"><object class="t" id="inner" data="doc.html" width="70" height="20">fallback</object></object></div>
<div class="c"><object data="missing.html" width="90" height="30"><b class="t" id="kept" style="display:inline-block;width:33px;height:22px"></b></object></div>
<div class="c" id="room"></div>
<iframe id="frame" src="nested.html"></iframe>
<script>
function size(e) {
	var r = e.getBoundingClientRect();
	return r.width + 'x' + r.height;
}
function tell(when) {
	document.querySelectorAll('.t').forEach(function(e) {
		console.log('SIZE ' + when + ' ' + e.id + ' ' + size(e));
	});
	console.log('SIZE ' + when + ' nested ' + size(document.getElementById('frame').contentDocument.getElementById('nested')));
}
addEventListener('load', function() {
	tell('load');
	document.getElementById('room').innerHTML = '<object class="t" id="late" data="doc.html" width="70" height="33">fallback</object>';
	var late = document.getElementById('late');
	size(late);
	late.addEventListener('load', function() {
		tell('late');
	});
});
</script>
HTML

cat > "$work/doc.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;background:rgb(255,0,0)"><div style="height:2000px"></div>
HTML

cat > "$work/nested.html" <<'HTML'
<!DOCTYPE html><body style="margin:0"><object id="nested" data="doc.html" width="80" height="40">fallback</object>
HTML

/usr/bin/python3 -I - "$browser" "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import functools
import http.server
import subprocess
import sys
import threading

browser, work = sys.argv[1:3]
expected = {
    'attr': '100x50', 'embed-attr': '100x50', 'auto': '300x150', 'embed-auto': '300x150', 'css': '120x44',
    'embed-css': '120x44', 'percent': '100x60', 'block': '310x160', 'none': '0x0', 'inner': '70x20', 'kept': '33x22',
    'nested': '80x40',
}
# The top of each row of the page, and a width its document covers.
painted = {0: 99, 160: 99, 320: 299, 480: 299, 640: 119, 800: 119, 960: 99}


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def run(options, where):
    command = [browser, *options, '--threads', '--settle-ms=1200', '--width=400', '--height=1000', where]
    return subprocess.run(command, capture_output=True, text=True, timeout=60)


def pixels(path):
    with open(path, 'rb') as file:
        assert file.readline().strip() == b'P6'
        width, height = map(int, file.readline().split())
        file.readline()
        data = file.read()
    return lambda x, y: tuple(data[(y * width + x) * 3:(y * width + x) * 3 + 3])


failed = []
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
for scheme, where in (('http', f'http://127.0.0.1:{server.server_port}/page.html'), ('file', f'{work}/page.html')):
    result = run(['--run'], where)
    lines = (result.stdout + result.stderr).splitlines()
    sizes = {tuple(line.split()[1:3]): line.split()[3] for line in lines if line.startswith('SIZE ')}
    for when in ('load', 'late'):
        for name, size in expected.items():
            if sizes.get((when, name)) != size:
                failed.append(f'{scheme} {when} {name}: {sizes.get((when, name))}, not {size}')
    if sizes.get(('late', 'late')) != '70x33':
        failed.append(f"{scheme} late: {sizes.get(('late', 'late'))}, not 70x33")

    # The red of the document fills each box to its last column.
    picture = f'{work}/{scheme}.ppm'
    run(['--render', '--async', f'--output={picture}'], where)
    pixel = pixels(picture)
    for top, column in painted.items():
        if pixel(column, top + 5) != (255, 0, 0) or pixel(column + 1, top + 5) == (255, 0, 0):
            failed.append(f'{scheme} row at {top}: {pixel(column, top + 5)} {pixel(column + 1, top + 5)}')
server.shutdown()
print('\n'.join(failed) or 'all sizes and pictures are as expected')
sys.exit(1 if failed else 0)
PY
echo "$name: PASS"
