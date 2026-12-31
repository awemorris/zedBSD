#!/bin/sh
# Checks document.location = url on the Linux host: it navigates the page, an
# iframe's first blank document (its contentDocument set from the page above)
# and a blank document that was written; a document that no window shows has a
# null location and refuses a value.  The lines are those of Chromium 156.
# Last line: browser-document-location-set-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-location-set-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-document-location-set}
name=browser-document-location-set-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/child.html" <<'HTML'
<!DOCTYPE html><p>child</p><script>parent.postMessage(location.search, '*')</script>
HTML
cat > "$work/top.html" <<'HTML'
<!DOCTYPE html><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var seen = [];
function frame(set) {
	var element = document.body.appendChild(document.createElement('iframe'));
	set(element.contentDocument);
}
function own(d) {
	var p = Object.getOwnPropertyDescriptor(d, 'location');
	return [p.set.name, p.set.length, p.enumerable, p.configurable].join(' ');
}
if (location.search) {
	L('page', location.search);
} else {
	addEventListener('message', function (e) {
		seen.push(e.data);
		if (seen.length < 3) return;
		L('frames', seen.sort().join(' '));
		document.location = 'top.html?moved';
	});
	L('own', own(document));
	var inert = document.implementation.createHTMLDocument('');
	L('inert', inert.location);
	try { inert.location = 'child.html?inert'; L('taken'); } catch (e) { L(e.name, e.message); }
	frame(d => { L('blank', own(d), d.location === d.defaultView.location); d.location = 'child.html?set'; });
	frame(d => { d.location.href = 'child.html?href'; });
	frame(d => { d.open(); d.write('<p>w'); d.close(); d.location = 'child.html?written'; });
}
</script>
HTML
cat > "$work/expected" <<'EOF2'
CHK own set location 1 true false
CHK inert null
CHK TypeError Failed to set the 'location' property on 'HTMLDocument': The attribute value is not an object
CHK blank set location 1 true false true
CHK frames ?href ?set ?written
CHK page ?moved
EOF2

/usr/bin/python3 -I - "$browser" "$work" <<'PY'
import http.server, subprocess, sys, threading

browser, work = sys.argv[1:3]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
page = 'http://127.0.0.1:%d/top.html' % server.server_port
for mode, options in (('threads', ['--threads']), ('one', [])):
	with open('%s/%s.out' % (work, mode), 'wb') as out:
		subprocess.run([browser, '--run', '--async', '--follow=1', '--settle-ms=1500'] + options + [page],
		    stdout=out, stderr=subprocess.STDOUT, timeout=90)
PY
failed=0
for mode in threads one; do
	grep -a '^CHK' "$work/$mode.out" > "$work/$mode.actual"
	diff -u "$work/expected" "$work/$mode.actual" || failed=1
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
