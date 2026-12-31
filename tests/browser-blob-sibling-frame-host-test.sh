#!/bin/sh
# Checks that a frame reads the object URL (blob:...) of its parent's or its
# sibling's window of the same origin, also when that origin is not the page's:
# frames of another host, sandboxed with allow-scripts allow-same-origin,
# stand in the page's own tree.  A frame of the page's origin, or a sandboxed
# frame of an opaque one, still reads nothing of theirs.
# Last line: browser-blob-sibling-frame-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blob-sibling-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-blob-sibling-frame}
name=browser-blob-sibling-frame-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
var other = 'http://localhost:' + location.port + '/';
function frame(src, sandbox) {
  var f = document.createElement('iframe');
  if (sandbox !== null) f.setAttribute('sandbox', sandbox);
  f.src = src;
  document.body.append(f);
  return f;
}
var cases = {
  // The maker tells its URL to the page, which gives it to the reader.
  sibling: function (reader, readerSandbox) {
    var maker = frame(other + 'maker.html', 'allow-scripts allow-same-origin');
    var second = frame(reader, readerSandbox);
    var url = null, ready = false;
    function give() { if (url !== null && ready) second.contentWindow.postMessage(url, '*'); }
    onmessage = function (e) {
      if (e.data === 'reader ready') { ready = true; give(); return; }
      if (e.data.indexOf('blob:') === 0) { url = e.data; give(); return; }
      console.log('SAW ' + e.data);
    };
  },
  nested: function () {
    onmessage = function (e) { console.log('SAW ' + e.data); };
    frame(other + 'outer.html', 'allow-scripts allow-same-origin');
  }
};
var which = location.search.slice(1);
if (which === 'sibling') cases.sibling(other + 'reader.html', 'allow-scripts allow-same-origin');
else if (which === 'page') cases.sibling(location.origin + '/reader.html', null);
else if (which === 'opaque') cases.sibling(other + 'reader.html', 'allow-scripts');
else cases.nested();
</script>
EOT
cat > "$work/png.js" <<'EOT'
function blobUrl() {
  var png = atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==');
  var bytes = new Uint8Array(png.length);
  for (var i = 0; i < png.length; i++) bytes[i] = png.charCodeAt(i);
  return URL.createObjectURL(new Blob([bytes], { type: 'image/png' }));
}
function shows(src, say) {
  var i = new Image();
  i.onload = function () { say('load ' + i.width); };
  i.onerror = function () { say('error'); };
  i.src = src;
  document.body.append(i);
}
EOT
cat > "$work/maker.html" <<'EOT'
<!doctype html><script src="png.js"></script><script>parent.postMessage(blobUrl(), '*');</script>
EOT
cat > "$work/reader.html" <<'EOT'
<!doctype html><body><script src="png.js"></script><script>
onmessage = function (e) { shows(e.data, function (said) { parent.postMessage(said, '*'); }); };
parent.postMessage('reader ready', '*');
</script>
EOT
cat > "$work/outer.html" <<'EOT'
<!doctype html><body><script src="png.js"></script><script>
var url = blobUrl();
var inner = document.createElement('iframe');
inner.src = 'inner.html';
onmessage = function (e) {
  if (e.data === 'inner ready') { inner.contentWindow.postMessage(url, '*'); return; }
  parent.postMessage(e.data, '*');
};
document.body.append(inner);
</script>
EOT
cat > "$work/inner.html" <<'EOT'
<!doctype html><body><script src="png.js"></script><script>
onmessage = function (e) { shows(e.data, function (said) { parent.postMessage(said, '*'); }); };
parent.postMessage('inner ready', '*');
</script>
EOT

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
port = server.server_address[1]

wanted = {'sibling': ['SAW load 1'], 'nested': ['SAW load 1'], 'page': ['SAW error'], 'opaque': ['SAW error']}
failed = 0
for case, want in wanted.items():
    result = subprocess.run([browser, '--run', '--threads', '--settle-ms=3000', 'http://127.0.0.1:%d/index.html?%s' % (port, case)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    got = [line for line in result.stdout.decode('utf-8', 'replace').splitlines() if line.startswith('SAW ')]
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
