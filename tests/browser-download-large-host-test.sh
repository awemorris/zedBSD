#!/bin/sh
# Checks downloads larger than what a page's response may be, with
# --downloads: 600 MB told by its length, sent in chunks and compressed with
# gzip are saved whole, with the browser's memory growing no more than a
# little past a small download's; a body cut short and a broken gzip stream
# fail; a page's response of 300 MB is still refused.  The saved files are
# emptied after they are checked.
# Last line: browser-download-large-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-download-large-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-download-large}
name=browser-download-large-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -x /usr/bin/time ] || { echo "$name: FAIL (no /usr/bin/time)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import hashlib, os, re, subprocess, sys, tempfile, threading, zlib, http.server

browser, work = sys.argv[1], sys.argv[2]
MEGA = 1024 * 1024
LARGE = 600 * MEGA
block = bytes(range(256)) * 4096
# The most a large download's memory may grow past a small one's, in KiB.
GROWTH = 100 * 1024


def pieces(size):
    at = 0
    while at < size:
        piece = block[:min(len(block), size - at)]
        at += len(piece)
        yield piece


def digest(size):
    total = hashlib.sha256()
    for piece in pieces(size):
        total.update(piece)
    return total.hexdigest()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def head(self, headers):
        self.send_response(200)
        for key, value in headers:
            self.send_header(key, value)
        self.send_header('Connection', 'close')
        self.end_headers()
        self.close_connection = True

    def chunk(self, piece):
        if piece:
            self.wfile.write(b'%x\r\n' % len(piece) + piece + b'\r\n')

    def do_GET(self):
        path, _, query = self.path.partition('?')
        size = int(query) if query else LARGE
        attached = ('Content-Disposition', 'attachment; filename=big.bin')
        try:
            if path == '/length':
                self.head([('Content-Type', 'application/octet-stream'), attached, ('Content-Length', str(size))])
                for piece in pieces(size):
                    self.wfile.write(piece)
            elif path == '/chunked':
                self.head([('Content-Type', 'application/octet-stream'), attached, ('Transfer-Encoding', 'chunked')])
                for piece in pieces(size):
                    self.chunk(piece)
                self.wfile.write(b'0\r\n\r\n')
            elif path in ('/gzip', '/broken'):
                self.head([('Content-Type', 'application/octet-stream'), attached, ('Content-Encoding', 'gzip'),
                           ('Transfer-Encoding', 'chunked')])
                packer = zlib.compressobj(1, zlib.DEFLATED, 31)
                count = 0
                for piece in pieces(size):
                    packed = packer.compress(piece)
                    count += 1
                    if path == '/broken' and count == 20:
                        packed = b'\xff' * 1000
                    self.chunk(packed)
                self.chunk(packer.flush())
                self.wfile.write(b'0\r\n\r\n')
            elif path == '/cut':
                self.head([('Content-Type', 'application/octet-stream'), attached, ('Content-Length', str(size))])
                for piece in pieces(size // 4):
                    self.wfile.write(piece)
            elif path == '/page':
                self.head([('Content-Type', 'text/html'), ('Content-Length', str(size))])
                for piece in pieces(size):
                    self.wfile.write(piece)
            else:
                self.send_error(404)
        except (BrokenPipeError, ConnectionResetError):
            pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % server.server_address[1]
failed = 0


def check(label, holds, told):
    global failed
    if not holds:
        print('FAIL %s: %r' % (label, told))
        failed += 1


def run(url):
    folder = tempfile.mkdtemp(prefix='run.', dir=work)
    report = os.path.join(folder + '.time')
    command = ['/usr/bin/time', '-v', '-o', report, browser, '--run', '--threads', '--settle-ms=2000', '--downloads=' + folder, url]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
    lines = result.stdout.decode('utf-8', 'replace').splitlines()
    with open(report) as handle:
        most = int(re.search(r'Maximum resident set size \(kbytes\): (\d+)', handle.read()).group(1))
    return folder, lines, most


# The saved file's size and digest; it is emptied afterwards.
def saved(folder):
    found = {}
    for entry in sorted(os.listdir(folder)):
        path = os.path.join(folder, entry)
        total = hashlib.sha256()
        with open(path, 'rb') as handle:
            while True:
                piece = handle.read(MEGA)
                if not piece:
                    break
                total.update(piece)
        found[entry] = (os.path.getsize(path), total.hexdigest())
        os.truncate(path, 0)
    return found


folder, lines, small = run(base + '/length?%d' % MEGA)
check('small saved', saved(folder) == {'big.bin': (MEGA, digest(MEGA))}, lines)
whole = digest(LARGE)
for label in ('length', 'chunked', 'gzip'):
    folder, lines, most = run(base + '/' + label)
    files = saved(folder)
    check(label + ' saved', files == {'big.bin': (LARGE, whole)}, [files, lines])
    check(label + ' memory', most - small <= GROWTH, (small, most))
    print('%s: %d KiB more than a small download' % (label, most - small))

for label in ('cut', 'broken'):
    folder, lines, most = run(base + '/' + label + '?%d' % (64 * MEGA))
    check(label + ' left no file', os.listdir(folder) == [], lines)
    check(label + ' failed', any(line.startswith('DOWNLOAD state=failed ') for line in lines), lines)

folder, lines, most = run(base + '/page?%d' % (300 * MEGA))
check('large page refused', any('File too large' in line for line in lines), lines)
check('large page saves nothing', os.listdir(folder) == [], lines)

print('failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
