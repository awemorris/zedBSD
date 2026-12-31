#!/bin/sh
# Checks text tracks on the Linux host: TextTrack, TextTrackList, VTTCue and the
# cues entered and left as a sound plays, <track> and the WebVTT files it reads
# (tests/browser-text-track/).  Each page
# prints TT lines on the console, served from a server on 127.0.0.1; they are
# compared with the page's .want file, run plainly and with --threads.  The play
# page runs with --threads alone: the plain run's clock leaps from timer to
# timer while the sound plays on the host's clock.
# Last line: browser-text-track-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-track-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-track}
name=browser-text-track-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages = sys.argv[1], sys.argv[2]

class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {'': 'application/octet-stream', '.html': 'text/html; charset=utf-8',
                      '.js': 'text/javascript; charset=utf-8', '.vtt': 'text/vtt'}
    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d/' % server.server_address[1]

def lines(text):
    out = []
    for line in text.splitlines():
        at = line.find('TT ')
        if at >= 0:
            out.append(line[at:])
    return out

failed = 0
plain = ('plain', [])
threads = ('threads', ['--threads'])
for page, modes in [('cue', [plain, threads]), ('mark', [plain, threads]), ('play', [threads]),
                    ('track', [plain, threads]), ('vtt', [plain, threads])]:
    with open('%s/%s.want' % (pages, page), encoding='utf-8') as stream:
        want = stream.read().splitlines()
    for mode, extra in modes:
        try:
            run = subprocess.run([browser, '--run', '--settle-ms=16000'] + extra + [home + page + '.html'],
                                 capture_output=True, text=True, errors='replace', timeout=120)
            got = lines(run.stdout)
        except subprocess.TimeoutExpired:
            got = []
        wrong = ['line %d: got %r want %r' % (i + 1, got[i] if i < len(got) else None, want[i] if i < len(want) else None)
                 for i in range(max(len(got), len(want))) if (got[i] if i < len(got) else None) != (want[i] if i < len(want) else None)]
        if wrong:
            failed += 1
            print('FAIL %s (%s): %d of %d lines differ' % (page, mode, len(wrong), len(want)))
            for w in wrong[:8]:
                print('    ' + w)
        else:
            print('ok: %s (%s, %d lines)' % (page, mode, len(want)))
server.shutdown()
sys.exit(1 if failed else 0)
PY

if timeout 900 /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-text-track"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
