#!/bin/sh
# Checks the files a page brings that are to be saved, with --downloads: an
# attachment, a type that cannot be shown, a blob:, the answer to a form and
# the first load of the program are written under their names, with the page
# shown left as it is; the same name is numbered; an error page, 204, a body
# cut short and a disk that takes no more leave no file; without a folder
# nothing is saved.  A response still coming is written as it comes and goes
# on after the page leaves it; one with no type is told by its first bytes; a
# response larger than the room left is refused at once.
# Last line: browser-download-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-download-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-download}
name=browser-download-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><form method=post action="/form"><input name=a value=b></form><script>
function stays() { setTimeout(function () { console.log('STAYS'); }, 1200); }
function go(path) { location = path; }
({
  attachment: function () { go('/report'); },
  unshown: function () { go('/archive.zip'); },
  missing: function () { go('/missing'); },
  none: function () { go('/none'); },
  blob: function () { location = URL.createObjectURL(new Blob(['blob bytes'], { type: 'application/octet-stream' })); },
  form: function () { document.forms[0].submit(); },
  short: function () { go('/short'); },
  chunked: function () { go('/chunked'); },
  big: function () { go('/big'); },
  slow: function () {
    go('/slow');
    fetch('/wait-head').then(function () { location = '/next'; });
  },
  cut: function () { go('/slow-cut'); },
  sniffed: function () { go('/mystery.zip'); },
  untyped: function () { go('/untyped'); },
  gzipped: function () { go('/gzipped'); },
  huge: function () { go('/huge'); },
  thrice: function () {
    setTimeout(function () { go('/report'); }, 100);
    setTimeout(function () { go('/report'); }, 400);
    setTimeout(function () { go('/report'); }, 700);
  }
})[location.search.slice(1)]();
stays();
</script>
EOT

cat > "$work/run.py" <<'PY'
import gzip, os, re, resource, signal, subprocess, sys, tempfile, threading, time, http.server

browser, work = sys.argv[1], sys.argv[2]
report = bytes(range(256)) * 40
archive = b'PK\x03\x04' + b'z' * 5000
big = b'b' * 100000
slow = bytes(range(256)) * 4096 * 5
mystery = b'PK\x03\x04' + bytes(range(256)) * 20
words = b''.join(b'line %d\n' % n for n in range(20000))
packed = gzip.compress(words)
started = threading.Event()
posts = []


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def answer(self, status, headers, body):
        self.send_response(status)
        for key, value in headers:
            self.send_header(key, value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def pieces(self, headers, parts, pause, length=None):
        # The head, then each part after a pause, with the connection closed at the end.
        self.send_response(200)
        for key, value in headers:
            self.send_header(key, value)
        if length is not None:
            self.send_header('Content-Length', str(length))
        self.send_header('Connection', 'close')
        self.end_headers()
        self.close_connection = True
        try:
            for index, part in enumerate(parts):
                time.sleep(pause)
                self.wfile.write(part)
                self.wfile.flush()
                if index == 0:
                    time.sleep(pause)
                    started.set()
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/index.html':
            with open(os.path.join(work, 'index.html'), 'rb') as page:
                self.answer(200, [('Content-Type', 'text/html; charset=utf-8')], page.read())
        elif path == '/report':
            self.answer(200, [('Content-Type', 'text/plain'), ('Content-Disposition',
                        "attachment; filename*=UTF-8''%E8%A1%A8.csv")], report)
        elif path == '/archive.zip':
            self.answer(200, [('Content-Type', 'application/zip')], archive)
        elif path == '/missing':
            self.answer(404, [('Content-Type', 'application/zip'), ('Content-Disposition', 'attachment; filename=m.zip')], archive)
        elif path == '/none':
            self.send_response(204)
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif path == '/big':
            self.answer(200, [('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=big.bin')], big)
        elif path == '/short':
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Disposition', 'attachment; filename=short.bin')
            self.send_header('Content-Length', '1000')
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(b'only this')
            self.close_connection = True
        elif path == '/chunked':
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Disposition', 'attachment; filename=chunked.bin')
            self.send_header('Transfer-Encoding', 'chunked')
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(b'5\r\nfirst\r\n10\r\ncut ')
            self.close_connection = True
        elif path == '/slow':
            size = len(slow) // 5
            self.pieces([('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=slow.bin')],
                        [slow[at:at + size] for at in range(0, len(slow), size)], 0.6, len(slow))
        elif path == '/slow-cut':
            self.pieces([('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=cut.bin')],
                        [slow[:100000], slow[100000:200000]], 0.5, len(slow))
        elif path == '/mystery.zip':
            self.pieces([], [mystery[:1000], mystery[1000:3000], mystery[3000:]], 0.4, len(mystery))
        elif path == '/untyped':
            body = b'<!DOCTYPE html><script>console.log("UNTYPED")</script>' + b' ' * 3000
            self.pieces([], [body[:20], body[20:2000], body[2000:]], 0.3, len(body))
        elif path == '/gzipped':
            self.pieces([('Content-Type', 'application/octet-stream'), ('Content-Encoding', 'gzip'),
                        ('Content-Disposition', 'attachment; filename=words.txt')],
                        [packed[:len(packed) // 2], packed[len(packed) // 2:]], 0.4, len(packed))
        elif path == '/huge':
            self.pieces([('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=huge.bin')],
                        [b'x' * 1000, b'y' * 1000], 1.5, 10 ** 15)
        elif path == '/wait-head':
            started.wait(30)
            time.sleep(0.5)
            self.answer(200, [('Content-Type', 'text/plain')], b'go')
        elif path == '/next':
            self.answer(200, [('Content-Type', 'text/html')], b'<script>console.log("NEXT")</script>')
        else:
            self.answer(404, [('Content-Type', 'text/plain')], b'no such page')

    def do_POST(self):
        self.rfile.read(int(self.headers.get('Content-Length', '0')))
        posts.append(self.path)
        self.pieces([('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=form.bin')],
                    [b'posted ', b'answer'], 0.3, 13)


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % server.server_address[1]
failed = 0


def small_files():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))


def run(url, folder, follow=1, limit=None):
    command = [browser, '--run', '--threads', '--follow=%d' % follow, '--settle-ms=2000']
    if folder is not None:
        command.append('--downloads=' + folder)
    command.append(url)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90, preexec_fn=limit)
    return result.returncode, result.stdout.decode('utf-8', 'replace').splitlines()


def check(label, holds, lines):
    global failed
    if not holds:
        print('FAIL %s: %r' % (label, lines))
        failed += 1


def contents(folder):
    found = {}
    for entry in sorted(os.listdir(folder)):
        with open(os.path.join(folder, entry), 'rb') as handle:
            found[entry] = handle.read()
    return found


def case(label, query, wanted_files, wanted_lines, follow=1, limit=None, stays=True):
    folder = tempfile.mkdtemp(prefix=label + '.', dir=work)
    status, lines = run(base + '/index.html?' + query, folder, follow, limit)
    check(label + ' status', status == 0, lines)
    check(label + ' files', contents(folder) == wanted_files, [(k, len(v)) for k, v in contents(folder).items()])
    # What a failed download wrote before it failed depends on how the bytes came.
    got = sorted(re.sub(r'^(DOWNLOAD state=failed) bytes=\d+ ', r'\1 bytes=* ', line) for line in lines if line.startswith('DOWNLOAD '))
    check(label + ' lines', got == sorted(wanted_lines), lines)
    if stays:
        check(label + ' page stays', 'STAYS' in lines, lines)
    check(label + ' is no failed load', not any('cannot load' in line for line in lines), lines)
    return lines


def done(name, size):
    return 'DOWNLOAD state=done bytes=%d error=- name=%s' % (size, name)


case('attachment', 'attachment', {'表.csv': report}, [done('表.csv', len(report))])
case('unshown', 'unshown', {'archive.zip': archive}, [done('archive.zip', len(archive))])
lines = case('missing', 'missing', {}, [])
check('missing says it is not saved', any('no file is saved' in line for line in lines), lines)
case('none', 'none', {}, [])
case('blob', 'blob', {'download': b'blob bytes'}, [done('download', 10)])
del posts[:]
case('form', 'form', {'form.bin': b'posted answer'}, [done('form.bin', 13)])
check('form posted once', posts == ['/form'], posts)
case('short', 'short', {}, ['DOWNLOAD state=failed bytes=* error=Software caused connection abort name=short.bin'])
case('chunked', 'chunked', {}, ['DOWNLOAD state=failed bytes=* error=Software caused connection abort name=chunked.bin'])
case('thrice', 'thrice', {'表.csv': report, '表 (1).csv': report, '表 (2).csv': report},
     [done('表.csv', len(report)), done('表 (1).csv', len(report)), done('表 (2).csv', len(report))], follow=3)

# A download goes on as the page that started it navigates away.
started.clear()
lines = case('slow', 'slow', {'slow.bin': slow}, [done('slow.bin', len(slow))], follow=2, stays=False)
check('slow left the page', 'NEXT' in lines, lines)
case('cut', 'cut', {}, ['DOWNLOAD state=failed bytes=* error=Software caused connection abort name=cut.bin'])
case('sniffed', 'sniffed', {'mystery.zip': mystery}, [done('mystery.zip', len(mystery))])
lines = case('untyped', 'untyped', {}, [], stays=False)
check('untyped is a page', 'UNTYPED' in lines, lines)
case('gzipped', 'gzipped', {'words.txt': words}, [done('words.txt', len(words))])
case('huge', 'huge', {}, ['DOWNLOAD state=failed bytes=* error=No space left on device name=huge.bin'])

# The first load of the program itself is a file to save.  The program's mode has
# no page to run then, so its exit status is not looked at.
folder = tempfile.mkdtemp(prefix='first.', dir=work)
status, lines = run(base + '/report', folder)
check('first load files', contents(folder) == {'表.csv': report}, lines)
check('first load line', done('表.csv', len(report)) in lines, lines)
check('first load is no failed load', not any('cannot load' in line for line in lines), lines)

# A file the disk cannot take leaves nothing.
folder = tempfile.mkdtemp(prefix='full.', dir=work)
status, lines = run(base + '/index.html?big', folder, limit=small_files)
check('full disk files', contents(folder) == {}, lines)
check('full disk line', any(line.startswith('DOWNLOAD state=failed ') and line.endswith(' name=big.bin') for line in lines), lines)

# Without a folder nothing is saved, and the console says so.
status, lines = run(base + '/index.html?attachment', None)
check('no folder line', any('no file is saved' in line for line in lines), lines)
check('no folder has no download', not any(line.startswith('DOWNLOAD ') for line in lines), lines)
check('no folder stays', 'STAYS' in lines, lines)

print('failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
