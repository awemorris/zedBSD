#!/bin/sh
# Checks links with the download attribute, with --downloads: a person's click
# and a script's click save blob:, data: and URLs of the page's own origin
# under the name the response or the attribute gives, with the page left as it
# is; an error page saves nothing; a redirect to another origin is named from
# its URL; a link to another origin, and every link without a folder, is
# followed as any link; a cancelled navigate event saves nothing; an iframe's
# attachment or unshowable response is saved; a sandbox without
# 'allow-downloads' saves nothing.
# Last line: browser-download-link-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-download-link-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-download-link}
name=browser-download-link-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><style>body{margin:0}a{display:block;width:200px;height:40px}</style><body><script>
var other = '__OTHER__';
function stays() { setTimeout(function () { console.log('STAYS'); }, 1500); }
function link(href, name) {
  var a = document.createElement('a');
  a.href = href;
  if (name !== null) a.download = name;
  a.textContent = 'link';
  return a;
}
function blob(text) { return URL.createObjectURL(new Blob([text], { type: 'application/octet-stream' })); }
if (window.navigation) navigation.addEventListener('navigate', function (e) {
  console.log('NAV ' + String(e.downloadRequest));
  if (location.search === '?cancel') e.preventDefault();
});
function frame(path, sandbox) {
  var f = document.createElement('iframe');
  if (sandbox !== null) f.setAttribute('sandbox', sandbox);
  f.onload = function () { console.log('FRAME LOAD'); };
  f.src = path;
  document.body.appendChild(f);
  setTimeout(function () {
    var shown = 'unreachable';
    try { shown = f.contentDocument.URL; } catch (e) {}
    console.log('FRAME ' + shown.replace(/^.*\//, '/'));
  }, 1000);
}
({
  click: function () { document.body.appendChild(link(blob('a,b'), 'a.csv')); },
  script: function () { link(blob('c,d'), 'b.csv').click(); },
  data: function () { link('data:text/csv,e%2Cf', '').click(); },
  same: function () { link('/page.txt', 'x.txt').click(); },
  named: function () { link('/named', 'y.txt').click(); },
  plain: function () { link('/page.txt', '').click(); },
  missing: function () { link('/missing', 'm.txt').click(); },
  moved: function () { link('/moved', 'mine.txt').click(); },
  cross: function () { link(other + '/other.txt', 'theirs.txt').click(); },
  cancel: function () { link(blob('no'), 'no.csv').click(); },
  script_url: function () { link('javascript:console.log("RAN")', 'r.csv').click(); },
  attachment: function () { frame('/report', null); },
  unshown: function () { frame('/archive.zip', null); },
  refused: function () { frame('/blob.html', 'allow-scripts allow-same-origin'); },
  allowed: function () { frame('/blob.html', 'allow-scripts allow-same-origin allow-downloads'); },
  refused_frame: function () { frame('/report', 'allow-scripts allow-same-origin'); },
  other_unshown: function () { frame(other + '/archive.zip', null); },
  other_script: function () { frame(other + '/blob.html', null); },
  five: function () { for (var i = 0; i < 5; i++) link(blob('n' + i), 'n.csv').click(); }
})[location.search.slice(1)]();
stays();
</script>
EOT

cat > "$work/run.py" <<'PY'
import os, subprocess, sys, tempfile, threading, http.server

browser, work = sys.argv[1], sys.argv[2]
report = bytes(range(256)) * 40
archive = b'PK\x03\x04' + b'z' * 5000
framed = (b'<!doctype html><script>var a = document.createElement("a"); a.href = URL.createObjectURL(new Blob(["in frame"]));'
          b' a.download = "frame.csv"; a.click();</script>')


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

    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/index.html':
            with open(os.path.join(work, 'index.html'), 'rb') as page:
                body = page.read().replace(b'__OTHER__', other.encode())
            headers = [('Content-Type', 'text/html; charset=utf-8')]
            if self.path.endswith('?sandboxed'):
                headers.append(('Content-Security-Policy', 'sandbox allow-scripts allow-same-origin'))
                body = b'<!doctype html><script>location = "/report";setTimeout(function () { console.log("STAYS"); }, 1500);</script>'
            self.answer(200, headers, body)
        elif path == '/page.txt':
            self.answer(200, [('Content-Type', 'text/plain')], b'plain words')
        elif path == '/named':
            self.answer(200, [('Content-Type', 'text/plain'), ('Content-Disposition', 'attachment; filename=server.txt')], b'named')
        elif path == '/report':
            self.answer(200, [('Content-Type', 'text/plain'), ('Content-Disposition', 'attachment; filename=report.csv')], report)
        elif path == '/archive.zip':
            self.answer(200, [('Content-Type', 'application/zip')], archive)
        elif path == '/blob.html':
            self.answer(200, [('Content-Type', 'text/html')], framed)
        elif path == '/moved':
            self.send_response(302)
            self.send_header('Location', other + '/other.txt')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif path == '/other.txt':
            self.answer(200, [('Content-Type', 'text/plain')], b'<p>theirs')
        else:
            self.answer(404, [('Content-Type', 'text/plain')], b'no such page')


def serve():
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return 'http://127.0.0.1:%d' % server.server_address[1]


base = serve()
other = serve()
failed = 0


def run(url, folder, extra=()):
    command = [browser, '--run', '--threads', '--follow=2', '--settle-ms=2500'] + list(extra)
    if folder is not None:
        command.append('--downloads=' + folder)
    command.append(url)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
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


def case(label, wanted, says=(), extra=(), stays=True):
    folder = tempfile.mkdtemp(prefix=label + '.', dir=work)
    status, lines = run(base + '/index.html?' + label, folder, extra)
    check(label + ' status', status == 0, lines)
    check(label + ' files', contents(folder) == wanted, [sorted(contents(folder).items())[:6], lines])
    for text in says:
        check(label + ' says ' + text, any(text in line for line in lines), lines)
    if stays:
        check(label + ' page stays', 'STAYS' in lines, lines)
    return lines


case('click', {'a.csv': b'a,b'}, ['NAV a.csv'], ['--click=20,10'])
case('script', {'b.csv': b'c,d'}, ['NAV b.csv'])
case('data', {'download.csv': b'e,f'})
case('same', {'x.txt': b'plain words'})
case('named', {'server.txt': b'named'})
case('plain', {'page.txt': b'plain words'})
case('missing', {}, ['the server answered with status 404'])
case('moved', {'other.txt': b'<p>theirs'})
lines = case('cross', {}, ['NAV null'], stays=False)
check('cross navigates', 'STAYS' not in lines, lines)
case('cancel', {}, ['NAV no.csv'])
case('script_url', {}, ['RAN'])
case('attachment', {'report.csv': report}, ['FRAME about:blank'])
case('unshown', {'archive.zip': archive}, ['FRAME about:blank'])
case('refused', {}, ["sandboxed without 'allow-downloads'"])
case('allowed', {'frame.csv': b'in frame'})
case('refused_frame', {}, ["sandboxed without 'allow-downloads'"])
case('five', {'n.csv': b'n0', 'n (1).csv': b'n1', 'n (2).csv': b'n2', 'n (3).csv': b'n3', 'n (4).csv': b'n4'})
case('other_unshown', {'archive.zip': archive})
case('other_script', {'frame.csv': b'in frame'})
case('sandboxed', {}, ["sandboxed without 'allow-downloads'"])

# Without a folder a download link is followed as any link.
status, lines = run(base + '/index.html?plain', None)
check('no folder navigates', 'NAV null' in lines and 'STAYS' not in lines, lines)
check('no folder has no download', not any(line.startswith('DOWNLOAD ') for line in lines), lines)

print('failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
