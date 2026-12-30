#!/bin/sh
# Checks requestVideoFrameCallback on the Linux host: the page
# tests/browser-video-frame-callback/frame.html waits for the pictures of a
# video made with the host's ffmpeg (paused, sought and playing) and prints TT
# lines on the console, served from a server on 127.0.0.1; they are compared
# with frame.want.  It runs with --threads alone: the plain run's clock leaps
# from timer to timer while the video seeks and plays on the host's clock.
# Last line: browser-video-frame-callback-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-video-frame-callback-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-video-frame-callback}
name=browser-video-frame-callback-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/www" || exit 1
work=$(cd "$work" && pwd)
cp "$root/tests/browser-video-frame-callback/frame.html" "$root/tests/browser-video-frame-callback/frame.want" \
	"$root/tests/browser-video-frame-callback/lib.js" "$work/www/" || exit 1

# Four seconds of a moving picture, ten a second, a key frame each second.
ffmpeg -hide_banner -loglevel error -nostdin -y -f lavfi -i testsrc=s=160x120:r=10:d=4 -c:v libx264 \
	-profile:v baseline -pix_fmt yuv420p -g 10 -movflags +faststart "$work/www/move.mp4" || { echo "$name: FAIL (ffmpeg)"; exit 1; }

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages = sys.argv[1], sys.argv[2]

class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {'': 'application/octet-stream', '.html': 'text/html; charset=utf-8',
                      '.js': 'text/javascript; charset=utf-8', '.mp4': 'video/mp4'}
    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d/' % server.server_address[1]

with open(pages + '/frame.want', encoding='utf-8') as stream:
    want = stream.read().splitlines()
failed = 0
for mode, extra in [('threads', ['--threads'])]:
    try:
        run = subprocess.run([browser, '--run', '--settle-ms=12000'] + extra + [home + 'frame.html'],
                             capture_output=True, text=True, errors='replace', timeout=120)
        got = [line[line.find('TT '):] for line in run.stdout.splitlines() if 'TT ' in line]
    except subprocess.TimeoutExpired:
        got = []
    wrong = ['line %d: got %r want %r' % (i + 1, got[i] if i < len(got) else None, want[i] if i < len(want) else None)
             for i in range(max(len(got), len(want))) if (got[i] if i < len(got) else None) != (want[i] if i < len(want) else None)]
    if wrong:
        failed += 1
        print('FAIL frame (%s): %d of %d lines differ' % (mode, len(wrong), len(want)))
        for w in wrong[:8]:
            print('    ' + w)
    else:
        print('ok: frame (%s, %d lines)' % (mode, len(want)))
server.shutdown()
sys.exit(1 if failed else 0)
PY

if timeout 300 /usr/bin/python3 -I "$work/run.py" "$browser" "$work/www"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
