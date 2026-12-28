#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile), writes
# the pages, serves them on 127.0.0.1 (which the pages of localhost are
# another origin of) and runs tests/browser-view-blob-window-host-test.c
# against it, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/browser-view-blob-window-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-view-blob-window}
mkdir -p "$out"
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j4 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-view-blob-window-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

cat > "$out/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body style="margin:0"><script>
var kind = location.search.slice(1);
var html = '<!doctype html><title>BLOBDOC</title><p>BLOBDOC<script>' +
  'console.log("RAN " + self.origin + " " + document.referrer + " " + (window.opener === null))<\/script>';
function pdfOf(objects) {
  var text = '%PDF-1.4\n', at = [], i, xref;
  for (i = 0; i < objects.length; i++) {
    at.push(text.length);
    text += (i + 1) + ' 0 obj\n' + objects[i] + '\nendobj\n';
  }
  xref = text.length;
  text += 'xref\n0 ' + (objects.length + 1) + '\n0000000000 65535 f \n';
  for (i = 0; i < at.length; i++) text += ('000000000' + at[i]).slice(-10) + ' 00000 n \n';
  return text + 'trailer\n<</Size ' + (objects.length + 1) + ' /Root 1 0 R>>\nstartxref\n' + xref + '\n%%EOF\n';
}
var pdf = pdfOf(['<</Type/Catalog/Pages 2 0 R>>', '<</Type/Pages/Kids[3 0 R]/Count 1>>', '<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]>>']);
var png = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
function url(data, type) { return URL.createObjectURL(new Blob([data], { type: type })); }
function image() {
  var text = atob(png), bytes = new Uint8Array(text.length), i;
  for (i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i);
  return url(bytes, 'image/png');
}
var made = kind === 'pdf' ? url(pdf, 'application/pdf') : kind === 'image' ? image() : url(html, 'text/html');
var button = document.createElement(kind === 'link' ? 'a' : 'div');
button.textContent = 'open';
button.style.cssText = 'display:block;width:300px;height:100px';
if (kind === 'departed' || kind === 'pressed') {
  // The URL is revoked at once, after the window is asked for.
  button.onclick = function () {
    if (kind === 'departed') {
      window.open(made);
    } else {
      var a = document.createElement('a');
      a.href = made;
      a.target = '_blank';
      document.body.append(a);
      a.click();
    }
    URL.revokeObjectURL(made);
  };
} else if (kind === 'link') {
  button.href = made;
  button.target = '_blank';
} else {
  button.onclick = function () { window.open(made, '_blank', kind === 'noreferrer' ? 'noreferrer' : ''); };
}
if (kind === 'given') {
  var f = document.createElement('iframe');
  f.setAttribute('sandbox', 'allow-scripts allow-same-origin allow-popups');
  f.style.cssText = 'display:block;width:400px;height:200px;border:0';
  f.src = 'http://localhost:' + location.port + '/user.html';
  onmessage = function (e) {
    if (e.data === 'WAITING') f.contentWindow.postMessage(made, '*');
    else console.log(e.data);
  };
  document.body.append(f);
} else {
  document.body.append(button);
}
console.log('READY');
</script>
EOT
cat > "$out/user.html" <<'EOT'
<!doctype html><meta charset=utf-8><body style="margin:0">
<div id=b style="width:300px;height:100px">open</div><script>
var held;
onmessage = function (e) {
  held = e.data;
  parent.postMessage('GOT ' + held, '*');
};
document.getElementById('b').onclick = function () { window.open(held, '_blank'); };
parent.postMessage('WAITING', '*');
</script>
EOT
cat > "$out/plain.html" <<'EOT'
<!doctype html><p>plain<script>console.log('PLAIN');</script>
EOT
cat > "$out/go.html" <<'EOT'
<!doctype html><p>go<script>
var to = decodeURIComponent(location.search.slice(1));
console.log('GOING');
location.href = to;
</script>
EOT

cat > "$out/run.py" <<'PY'
import functools
import http.server
import subprocess
import sys
import threading


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


test, out = sys.argv[1], sys.argv[2]
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=out))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
port = server.server_address[1]
result = subprocess.run([test, out, 'http://127.0.0.1:%d' % port, 'http://localhost:%d' % port], timeout=600)
sys.exit(result.returncode)
PY
exec /usr/bin/python3 -I "$out/run.py" "$PWD/$out/test" "$out"
