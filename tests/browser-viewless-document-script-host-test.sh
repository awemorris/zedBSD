#!/bin/sh
# Checks on the Linux host which scripts of a document without a window run
# once they are put into the page: those of an XML document and of its
# templates do not, those of an HTML document's template do, and a script that
# gained its src inside such a document, or in that of a removed frame, does not.
# Last line: browser-viewless-document-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-viewless-document-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-viewless-document-script}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-viewless-document-script-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0

XHTML = ('<html xmlns="http://www.w3.org/1999/xhtml"><body>'
         '<script id="tree">ran.push("tree " + name)</script>'
         '<template><p><script>ran.push("template " + name)</script></p>'
         '<template><script>ran.push("nested " + name)</script></template></template></body></html>')
PAGE = """<!DOCTYPE html><meta charset=utf-8><title>t</title><body><script>
var ran = [], name = '';
var X = %s;
var H = '<body><script id=tree>ran.push("tree " + name)<\\/script><template><p><script>ran.push("template " + name)<\\/script></p></template>';
function put(label, node) {
  name = label;
  document.body.appendChild(node);
}
function parsed(text, type) {
  return new DOMParser().parseFromString(text, type);
}
function each(label, make) {
  var t;
  put(label + ' tree', make().getElementById('tree'));
  put(label + ' moved', make().querySelector('template').content);
  put(label + ' cloned', make().querySelector('template').content.cloneNode(true));
  put(label + ' imported', document.importNode(make().querySelector('template').content, true));
  t = make().querySelector('template').content.querySelector('template');
  if (t)
    put(label + ' inner', document.importNode(t.content, true));
}
function read(path) {
  var x = new XMLHttpRequest();
  x.open('GET', path, false);
  x.send();
  return x.responseXML;
}
function gained(label, connect) {
  var d = document.implementation.createHTMLDocument('');
  var s = d.createElement('script');
  if (connect)
    d.body.appendChild(s);
  s.setAttribute('src', '/' + label + '.js');
  document.body.appendChild(s);
}
each('xhtml', function () { return parsed(X, 'application/xhtml+xml'); });
each('xml', function () { return parsed(X, 'text/xml'); });
each('response', function () { return read('/xml'); });
each('html', function () { return parsed(H, 'text/html'); });
function removed(label, parsed) {
  var f = document.body.appendChild(document.createElement('iframe'));
  var w = f.contentWindow, d = w.document, s;
  if (parsed)
    d = new w.DOMParser().parseFromString('<body>', 'text/html');
  s = d.body.appendChild(d.createElement('script'));
  f.remove();
  s.setAttribute('src', '/' + label + '.js');
  document.body.appendChild(s);
}
removed('frame', false);
removed('parsed', true);
gained('connected', true);
gained('apart', false);
var own = document.createElement('template');
own.innerHTML = '<script>ran.push("template " + name)<\\/script>';
put('own', document.importNode(own.content, true));
addEventListener('load', function () {
  setTimeout(function () {
    console.log('RAN ' + ran.join(', '));
    document.title = 'RAN ' + ran.join(', ');
  }, 200);
});
</script>""" % repr(XHTML).replace("</script>", "<\\/script>")
EXPECTED = "RAN template html moved, template html cloned, template html imported, src apart"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        kind = "text/javascript"
        if self.path == "/page":
            body, kind = PAGE, "text/html; charset=utf-8"
        elif self.path == "/xml":
            body, kind = XHTML, "application/xml"
        else:
            body = "ran.push('src %s')" % self.path[1:].split(".")[0]
        payload = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

try:
    url = "http://127.0.0.1:%d/page" % server.server_port
    result = subprocess.run([browser, "--run", "--settle-ms=1000", url], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
finally:
    server.shutdown()
    server.server_close()

line = next((text for text in result.stdout.splitlines() if text.startswith("RAN ")), None)
if result.returncode != 0 or line is None:
    print("the browser exits %d: %s %s" % (result.returncode, result.stdout[-800:], result.stderr[-800:]))
    failures += 1
elif line != EXPECTED:
    print("FAIL: got      %s" % line)
    print("      expected %s" % EXPECTED)
    failures += 1
else:
    print("ok: %s" % line)

print("browser-viewless-document-script-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
