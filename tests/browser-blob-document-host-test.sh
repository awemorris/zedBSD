#!/bin/sh
# Checks the documents that object URLs (blob:...) open in the page's own
# window: a script's location and location.replace, a link's click, an SVG
# document with a script and a Blob a frame of the page made run at the Blob's
# URL with their maker's origin, storage and referrer; the maker's Content
# Security Policy holds there; markup without a type is text; a URL revoked
# just after the page asked for it still opens; a Blob that is no document, a
# URL revoked before and the URL of another origin's frame leave the page shown.
# Last line: browser-blob-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blob-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-blob-document}
name=browser-blob-document-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
var probe = 'console.log("RAN " + [document.URL.replace(/[0-9a-f-]{36}/, "ID") === "blob:" + ORIGIN + "/ID", self.origin === ORIGIN, document.contentType, ' +
  'document.referrer === REFERRER, sessionStorage.mark].join(" "));';
probe = 'var ORIGIN = ' + JSON.stringify(location.origin) + ', REFERRER = ' + JSON.stringify(location.href) + ';' + probe;
var html = '<!doctype html><script>' + probe + '<\/script>';
var svg = '<svg xmlns="http://www.w3.org/2000/svg"><script>' + probe + '<\/script></svg>';
function url(text, type) { return URL.createObjectURL(new Blob([text], { type: type || 'text/html' })); }
function stays() { setTimeout(function () { console.log('STAYS'); }, 700); }
function frame(src, use) {
  var f = document.createElement('iframe');
  f.src = src;
  f.onload = function () { use(f.contentWindow); };
  document.body.append(f);
}
sessionStorage.mark = 'kept';
({
  location: function () { location = url(html); },
  replace: function () { location.replace(url(html)); },
  click: function () { var a = document.createElement('a'); a.href = url(html); document.body.append(a); a.click(); },
  svg: function () { location = url(svg, 'image/svg+xml'); },
  frame: function () { frame('empty.html', function (w) { location = w.URL.createObjectURL(new w.Blob([html], { type: 'text/html' })); }); },
  policy: function () {
    var m = document.createElement('meta');
    m.httpEquiv = 'Content-Security-Policy';
    m.content = "script-src 'nonce-x'";
    document.head.append(m);
    location = url('<!doctype html><script nonce="x">console.log("NONCE")<\/script><script>console.log("INLINE")<\/script>');
  },
  untyped: function () { stays(); location = URL.createObjectURL(new Blob([html])); },
  other: function () { stays(); location = url('bytes', 'application/octet-stream'); },
  revoked: function () { var u = url(html); URL.revokeObjectURL(u); stays(); location = u; },
  departing: function () { var u = url(html); location = u; URL.revokeObjectURL(u); },
  replaced: function () { var u = url(html); location.replace(u); URL.revokeObjectURL(u); },
  pressed: function () { var u = url(html), a = document.createElement('a'); a.href = u; document.body.append(a); a.click(); URL.revokeObjectURL(u); },
  made: function () {
    frame('empty.html', function (w) {
      var u = w.URL.createObjectURL(new w.Blob([html], { type: 'text/html' }));
      location = u;
      w.URL.revokeObjectURL(u);
    });
  },
  foreign: function () {
    onmessage = function (e) { console.log('GOT ' + e.data.slice(0, 5)); stays(); location = e.data; };
    frame('http://localhost:' + location.port + '/maker.html', function () { });
  }
})[location.search.slice(1)]();
</script>
EOT
printf '<!doctype html><body>empty' > "$work/empty.html"
cat > "$work/maker.html" <<'EOT'
<!doctype html><script>
parent.postMessage(URL.createObjectURL(new Blob(['<!doctype html><script>console.log("FOREIGN RAN")<\/script>'], { type: 'text/html' })), '*');
</script>
EOT

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]
html = ['RAN true true text/html true kept']
wanted = {
    'location': html,
    'replace': html,
    'click': html,
    'svg': ['RAN true true image/svg+xml true kept'],
    'frame': html,
    'policy': ['NONCE'],
    'untyped': [],
    'other': ['STAYS'],
    'revoked': ['STAYS'],
    'departing': html,
    'replaced': html,
    'pressed': html,
    'made': html,
    'foreign': ['GOT blob:', 'STAYS'],
}


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
failed = 0
for case, want in wanted.items():
    result = subprocess.run([browser, '--run', '--threads', '--follow=1', '--settle-ms=2000',
                             'http://127.0.0.1:%d/index.html?%s' % (server.server_address[1], case)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    lines = result.stdout.decode('utf-8', 'replace').splitlines()
    got = [line for line in lines if line.split(' ')[0] in ('RAN', 'NONCE', 'INLINE', 'STAYS', 'GOT', 'FOREIGN')]
    if got != want:
        print('FAIL %s: got %r want %r' % (case, got, want))
        failed += 1
print('cases', len(wanted), 'failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
