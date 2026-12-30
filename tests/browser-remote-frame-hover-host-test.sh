#!/bin/sh
# Checks what a layout and a scroll bring under a mouse that stays, in an iframe of another origin, which runs in an
# agent of its own (--threads): the element there gets :hover and the crossing's events, as in the page itself.
# Last line: browser-remote-frame-hover-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-remote-frame-hover-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-remote-frame-hover}
name=browser-remote-frame-hover-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/in.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;height:1400px}div{height:100px}</style>
<div id=a></div><div id=b></div><div id=c></div>
<script>
const say = (...words) => console.log('HOVER ' + words.join(' '));
const over = () => [...document.querySelectorAll('div')].filter((e) => e.matches(':hover')).map((e) => e.id).join();
const wait = (ms) => new Promise((done) => setTimeout(done, ms));
document.addEventListener('mouseover', (event) => say('over', event.target.id));
document.addEventListener('mousemove', async () => {
	await wait(100);
	say('at', over());
	a.style.display = 'none';
	await wait(600);
	say('laid out', over());
	scrollTo(0, 100);
	await wait(600);
	say('scrolled', over());
}, { once: true });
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

want = ['over a', 'at a', 'over b', 'laid out b', 'over c', 'scrolled c']
ok = True
for path in ('in.html', 'out.html'):
	result = subprocess.run([browser, '--run', '--threads', '--settle-ms=4000', '--steps=move:50,50',
		'http://127.0.0.1:%d/%s' % (page, path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
	text = result.stdout.decode('utf-8', 'replace')
	got = [line[line.index('HOVER ') + 6:].strip() for line in text.splitlines() if 'HOVER ' in line]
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
