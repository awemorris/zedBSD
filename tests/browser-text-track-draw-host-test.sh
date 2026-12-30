#!/bin/sh
# Checks the captions drawn over a video on the Linux host: the page
# tests/browser-text-track/shot.html, served from a server on 127.0.0.1, is
# drawn into a picture once for each case of shot.want, and each line's ground
# must stand where Chromium drew it (rows within 3 pixels, the columns as the
# case's alignment says).  A <track default>'s cues are drawn as added ones
# are; a hidden track must draw nothing.
# Last line: browser-text-track-draw-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-track-draw-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-track-draw}
name=browser-text-track-draw-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import ast, functools, http.server, subprocess, sys, threading

browser, pages, work = sys.argv[1], sys.argv[2], sys.argv[3]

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
home = 'http://127.0.0.1:%d/shot.html?' % server.server_address[1]

# The video's box, at the top left of the page, and its background.
width, height, ground = 640, 360, b'\x00\x00\xff'

def picture(case):
    path = '%s/%s.ppm' % (work, case)
    run = subprocess.run([browser, '--render', '--settle-ms=1500', '--output=' + path,
                          '--width=%d' % width, '--height=%d' % height, home + case],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if run.returncode != 0:
        return None
    with open(path, 'rb') as file:
        data = file.read()
    fields = data.split(b'\n', 3)
    if fields[0] != b'P6' or fields[1].split() != [b'%d' % width, b'%d' % height]:
        return None
    return fields[3]

# The boxes of rows that hold anything but the video's background: [first row, last row, first column, last column].
def boxes(pixels):
    found, inside = [], False
    for row in range(height):
        line = pixels[row * width * 3:(row + 1) * width * 3]
        columns = [column for column in range(width) if line[column * 3:column * 3 + 3] != ground]
        if not columns:
            inside = False
            continue
        if not inside:
            found.append([row, row, columns[0], columns[-1]])
            inside = True
        else:
            box = found[-1]
            box[1], box[2], box[3] = row, min(box[2], columns[0]), max(box[3], columns[-1])
    return found

def judge(case, want, got):
    if got is None or len(got) != len(want):
        return False
    for theirs, ours in zip(want, got):
        if abs(ours[0] - theirs[0]) > 3 or abs(ours[1] - theirs[1]) > 3:
            return False
        if case == 'start' and ours[2] != 0:
            return False
        if case == 'end' and ours[3] != width - 1:
            return False
        if case == 'pos' and abs(ours[2] - 64) > 2:
            return False
        if case not in ('start', 'end', 'pos') and abs(ours[2] - (width - 1 - ours[3])) > 2:
            return False
    return True

failed = 0
with open(pages + '/shot.want') as file:
    for line in file:
        if line.startswith('#') or not line.strip():
            continue
        case, text = line.split(' ', 1)
        want = ast.literal_eval(text.strip())
        pixels = picture(case)
        got = None if pixels is None else boxes(pixels)
        good = judge(case, want, got)
        print('%s: %s %s want %s' % ('ok' if good else 'FAIL', case, got, want))
        failed |= not good
pixels = picture('hidden')
got = None if pixels is None else boxes(pixels)
good = got == []
print('%s: hidden %s' % ('ok' if good else 'FAIL', got))
failed |= not good
sys.exit(failed)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$root/tests/browser-text-track" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
