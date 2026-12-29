#!/bin/sh
# Checks that a page opened from a file shows web pages in its iframe, object
# and embed, with their load events and sizes, also after a script gives an
# object that showed an SVG picture's document another source, and that the
# page and the web page cannot reach into each other.
# The sizes and what each page reaches are Chromium's.
# Last line: browser-file-page-web-frame-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-file-page-web-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-file-page-web-frame-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

cat > "$work/page.in" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0">
<object id="o" data="x.svg"></object><embed id="e" src="OTHER/h.html"><iframe id="f" src="OTHER/h.html"></iframe><script>
var o = document.getElementById('o'), e = document.getElementById('e'), f = document.getElementById('f');
var sources = ['OTHER/h.html', 'OTHER/x.svg', 'x.svg'], at = 0, loads = 0;
o.onload = e.onload = f.onload = function(event) { loads++; };
onmessage = function(event) { console.log('SAID ' + event.data); };
function size(element) {
	var r = element.getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height);
}
function next() {
	console.log('STEP ' + at + ' ' + size(o) + ' ' + size(e) + ' ' + size(f) + ' loads ' + loads);
	if (at === sources.length) {
		var reach = 'thrown';
		try { f.contentWindow.document; reach = 'reached'; } catch (x) {}
		console.log('DOWN ' + f.contentDocument + ' ' + reach);
		return;
	}
	o.data = sources[at++];
	setTimeout(next, 500);
}
addEventListener('load', function() { setTimeout(next, 300); });
</script>
HTML
cat > "$work/h.html" <<'HTML'
<!DOCTYPE html><body>web<script>
var up = 'thrown';
try { parent.document.body; up = 'reached'; } catch (x) {}
parent.postMessage('up ' + up + ' frame ' + window.frameElement + ' ' + (location.origin === self.origin), '*');
</script>
HTML
echo '<svg xmlns="http://www.w3.org/2000/svg" width="80" height="50"><rect width="9" height="9" fill="red"/></svg>' > "$work/x.svg"

/usr/bin/python3 -I - "$browser" "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import functools
import http.server
import subprocess
import sys
import threading

browser, work = sys.argv[1:3]


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
with open(f'{work}/page.in', encoding='utf-8') as file:
    page = file.read()
with open(f'{work}/page.html', 'w', encoding='utf-8') as file:
    file.write(page.replace('OTHER', f'http://127.0.0.1:{server.server_port}'))
result = subprocess.run([browser, '--run', '--threads', '--settle-ms=3500', f'file://{work}/page.html'],
                        capture_output=True, text=True, timeout=60)
server.shutdown()
lines = [line for line in (result.stdout + result.stderr).splitlines() if line.startswith(('STEP ', 'SAID ', 'DOWN '))]
expected = ['STEP 0 80x50 300x150 304x154 loads 3', 'STEP 1 300x150 300x150 304x154 loads 4',
            'STEP 2 80x50 300x150 304x154 loads 5', 'STEP 3 80x50 300x150 304x154 loads 6', 'DOWN null thrown']
expected += ['SAID up thrown frame null true'] * 3
print('\n'.join(lines))
missing = sorted(expected) != sorted(lines)
if missing:
    print('expected:', *expected, sep='\n')
sys.exit(1 if missing else 0)
PY
echo "$name: PASS"
