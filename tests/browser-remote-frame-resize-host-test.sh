#!/bin/sh
# Checks dragging the resize grip of a textarea in an iframe of another origin, which runs in an agent of its own
# (--threads): the textarea takes the new size and keeps the focus off, as in the page itself.
# Last line: browser-remote-frame-resize-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-remote-frame-resize-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-remote-frame-resize}
name=browser-remote-frame-resize-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/in.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0}textarea{position:absolute;left:10px;top:10px;box-sizing:border-box;margin:0;width:150px;height:60px}</style>
<textarea id=a>x</textarea>
<script>
addEventListener('pointerup', () => console.log('RESIZE ' + a.offsetWidth + 'x' + a.offsetHeight + ' ' + a.style.width + ',' + a.style.height + ' ' + document.activeElement.tagName));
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

want = ['190x90 190px,90px BODY']
ok = True
for path in ('in.html', 'out.html'):
	result = subprocess.run([browser, '--run', '--threads', '--settle-ms=2000',
		'--steps=move:156,66;down:156,66;move:176,81;move:196,96;up:196,96',
		'http://127.0.0.1:%d/%s' % (page, path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
	text = result.stdout.decode('utf-8', 'replace')
	got = [line[line.index('RESIZE ') + 7:].strip() for line in text.splitlines() if 'RESIZE ' in line]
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
