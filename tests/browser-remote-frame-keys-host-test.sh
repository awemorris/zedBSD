#!/bin/sh
# Checks the keys' default actions in an iframe of another origin, which runs
# in an agent of its own (--threads): a slider, a closed select, a check box,
# a radio button, a button, a details, a scroller and the document take the
# keys as they do when the same document is the page itself.
# Last line: browser-remote-frame-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-remote-frame-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-remote-frame-keys}
name=browser-remote-frame-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/in.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body style="margin:0;height:1400px">
<input type=range id=r value=50>
<select id=s><option>a<option>b<option>c<option>dog</select>
<input type=checkbox id=c>
<input type=radio id=g>
<button id=b>x</button>
<details id=d><summary id=m>sum</summary>body</details>
<div id=o tabindex=0 style="overflow:auto;width:100px;height:40px"><div style="height:300px"></div></div>
<a id=a href="#t">link</a>
<script>
function say() { console.log('KEYS ' + [].join.call(arguments, ' ')); }
['change', 'click', 'toggle'].forEach(function (type) {
	document.addEventListener(type, function (event) {
		var x = event.target;
		say(type, x.id, x.type === 'checkbox' || x.type === 'radio' ? x.checked : x.id === 'd' ? x.open : x.id === 'r' || x.id === 's' ? x.value : '');
	}, true);
});
document.addEventListener('focusin', function (event) { say('focus', event.target.id); });
document.addEventListener('keyup', function (event) {
	if (event.key === 'End' || event.key === 'PageDown')
		requestAnimationFrame(function () { say('at', event.target.id, document.getElementById('o').scrollTop > 0, scrollY > 0); });
});
</script>
HTML

/usr/bin/python3 - "$browser" "$work" <<'PY'
import http.server, subprocess, sys, threading

browser, work = sys.argv[1:3]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

# Two origins: the page's, and the frame's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)
with open(work + '/out.html', 'w') as out:
	out.write('<!DOCTYPE html><body style="margin:0"><iframe src="http://127.0.0.1:%d/in.html" style="width:500px;height:400px;border:0"></iframe>' % frame)

keys = ('Tab,ArrowRight,Home,PageUp,Tab,ArrowDown,d,Home,Tab,Space,Tab,Space,Tab,Space,Enter,Tab,Space,Enter,'
	'Tab,End,Tab,PageDown')

# The settle's budget is of the page's whole life, not of each key: past it an animation frame is not waited for.
def run(path):
	result = subprocess.run([browser, '--run', '--threads', '--settle-ms=5000', '--key=' + keys,
		'http://127.0.0.1:%d/%s' % (page, path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
	text = result.stdout.decode('utf-8', 'replace')
	return [line[line.index('KEYS ') + 5:].strip() for line in text.splitlines() if 'KEYS ' in line]

want = [
	'focus r', 'change r 51', 'change r 0', 'change r 10',
	'focus s', 'change s b', 'change s dog', 'change s a',
	'focus c', 'click c true', 'change c true',
	'focus g', 'click g true', 'change g true',
	'focus b', 'click b', 'click b',
	'focus m', 'click m', 'toggle d true', 'click m', 'toggle d false',
	'focus o', 'at o true false',
	'focus a', 'at a true true',
]
ok = True
for path in ('in.html', 'out.html'):
	got = run(path)
	if got != want:
		ok = False
		print(path)
		print(' got ', got)
		print(' want', want)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
