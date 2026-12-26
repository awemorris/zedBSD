#!/bin/sh
# Checks on the Linux host that local (file:) and data: asynchronous fetch()
# and XMLHttpRequest responses carry a single Content-Type header derived from
# the existing file extension table (omitted for unknown extensions) or the
# data: URL's MIME type, while web (http:) response headers and error/guard
# paths remain unchanged.
# Last line: browser-local-fetch-content-type-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-local-fetch-content-type-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}
[ -x "$BROWSER" ] || { echo "browser-local-fetch-content-type-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	WORK=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	WORK=$(mktemp -d "$ROOT/build/tmp/browser-local-fetch-content-type.XXXXXX") || exit 1
fi

"$PYTHON" -I - "$WORK" "$BROWSER" <<'PY'
import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


# --- Part 1: file: and data: async fetch() + async XMLHttpRequest ---
local_dir = os.path.join(work, "local")
os.makedirs(local_dir, exist_ok=True)
fixtures = {
    "sample.html": "<!DOCTYPE html><title>Doc</title><p id=p>hello</p>",
    "sample.txt": "plain text\n",
    "sample.json": '{"ok":1}',
    "sample.xml": "<a><b>1</b></a>",
    "sample.svg": '<svg xmlns="http://www.w3.org/2000/svg"></svg>',
    "sample.css": "body{color:red}",
    "sample.js": "1+1;",
    "sample.unknown": "rawbytes",
    "noext": "rawbytes",
}
for name, body in fixtures.items():
    with open(os.path.join(local_dir, name), "w", encoding="utf-8") as fh:
        fh.write(body)

local_page = os.path.join(local_dir, "index.html")
with open(local_page, "w", encoding="utf-8") as fh:
    fh.write("""<!DOCTYPE html><meta charset="utf-8"><script>
var out = {};
var pending = 1;
function doneOne(k, v) {
  out[k] = v;
  pending--;
  if (pending === 0) console.log('LOCAL_RESULT ' + JSON.stringify(out));
}
function runAsync(k, fn) {
  pending++;
  fn(function(v) { doneOne(k, v); });
}

// 1. file: HTML responseType='document' + single Content-Type header line
runAsync('doc_html', function(fin) {
  var x = new XMLHttpRequest();
  x.open('GET', 'sample.html');
  x.responseType = 'document';
  x.onloadend = function() {
    fin({
      status: x.status,
      ct: x.getResponseHeader('Content-Type'),
      all: x.getAllResponseHeaders(),
      docType: x.response ? x.response.contentType : null,
      text: x.response && x.response.getElementById('p') ? x.response.getElementById('p').textContent : null
    });
  };
  x.send();
});

// 2. file: known extensions via fetch() and async XHR
['sample.txt', 'sample.json', 'sample.css', 'sample.js', 'sample.xml', 'sample.svg'].forEach(function(n) {
  runAsync('fetch_' + n, function(fin) {
    fetch(n).then(function(r) {
      fin({ status: r.status, ct: r.headers.get('content-type') });
    }, function(e) {
      fin({ err: e.name });
    });
  });
  runAsync('xhr_' + n, function(fin) {
    var x = new XMLHttpRequest();
    x.open('GET', n);
    x.onloadend = function() {
      fin({
        status: x.status,
        ct: x.getResponseHeader('Content-Type'),
        all: x.getAllResponseHeaders(),
        xml: x.responseXML ? x.responseXML.documentElement.nodeName : null
      });
    };
    x.send();
  });
});

// 3. file: unknown and missing extensions omit Content-Type header
['sample.unknown', 'noext'].forEach(function(n) {
  runAsync('fetch_' + n, function(fin) {
    fetch(n).then(function(r) {
      fin({ status: r.status, ct: r.headers.get('content-type') });
    }, function(e) {
      fin({ err: e.name });
    });
  });
  runAsync('xhr_' + n, function(fin) {
    var x = new XMLHttpRequest();
    x.open('GET', n);
    x.onloadend = function() {
      fin({
        status: x.status,
        ct: x.getResponseHeader('Content-Type'),
        all: x.getAllResponseHeaders()
      });
    };
    x.send();
  });
});

// 4. data: URLs use their parsed MIME type (including explicit application/octet-stream)
[
  ['default', 'data:,hello'],
  ['html', 'data:text/html;charset=utf-8,<p>hi</p>'],
  ['json', 'data:application/json,{"a":1}'],
  ['octet', 'data:application/octet-stream,abc']
].forEach(function(pair) {
  runAsync('fetch_data_' + pair[0], function(fin) {
    fetch(pair[1]).then(function(r) {
      fin({ status: r.status, ct: r.headers.get('content-type') });
    }, function(e) {
      fin({ err: e.name });
    });
  });
  runAsync('xhr_data_' + pair[0], function(fin) {
    var x = new XMLHttpRequest();
    x.open('GET', pair[1]);
    x.onloadend = function() {
      fin({
        status: x.status,
        ct: x.getResponseHeader('Content-Type'),
        all: x.getAllResponseHeaders()
      });
    };
    x.send();
  });
});

// Guard 1: non-GET method on file: and data: still fails without 200 or Content-Type
runAsync('guard_post_file', function(fin) {
  fetch('sample.txt', { method: 'POST', body: 'x' }).then(function(r) {
    fin({ status: r.status, ct: r.headers.get('content-type') });
  }, function(e) {
    fin({ rejected: true, err: e.name });
  });
});
runAsync('guard_post_data', function(fin) {
  var x = new XMLHttpRequest();
  x.open('POST', 'data:text/plain,hi');
  x.onloadend = function() {
    fin({ status: x.status, ct: x.getResponseHeader('Content-Type'), all: x.getAllResponseHeaders() });
  };
  x.send('x');
});

// Guard 2: missing local file still fails without 200 or fabricated Content-Type
runAsync('guard_missing_fetch', function(fin) {
  fetch('missing.html').then(function(r) {
    fin({ status: r.status, ct: r.headers.get('content-type') });
  }, function(e) {
    fin({ rejected: true, err: e.name });
  });
});
runAsync('guard_missing_xhr', function(fin) {
  var x = new XMLHttpRequest();
  x.open('GET', 'missing.html');
  x.onloadend = function() {
    fin({ status: x.status, ct: x.getResponseHeader('Content-Type'), all: x.getAllResponseHeaders() });
  };
  x.send();
});

// Guard 3: overrideMimeType still governs document parsing while Content-Type header reflects file type
runAsync('guard_override_mime', function(fin) {
  var x = new XMLHttpRequest();
  x.open('GET', 'sample.html');
  x.overrideMimeType('text/plain');
  x.responseType = 'document';
  x.onloadend = function() {
    fin({
      status: x.status,
      ct: x.getResponseHeader('Content-Type'),
      hasDoc: x.response !== null
    });
  };
  x.send();
});

// Post-load dynamic fetch triggered after window load
window.addEventListener('load', function() {
  fetch('sample.txt').then(function(r) {
    doneOne('post_load_fetch', { status: r.status, ct: r.headers.get('content-type') });
  }, function(e) {
    doneOne('post_load_fetch', { err: e.name });
  });
});
</script>""")

res_local = subprocess.run(
    [browser, "--run", "--settle-ms=800", local_page],
    cwd=work, capture_output=True, text=True, errors="replace", timeout=30
)
if res_local.returncode != 0:
    print("local browser exit %d: %s" % (res_local.returncode, res_local.stderr[-600:]))

local_data = None
for line in res_local.stdout.splitlines():
    if line.startswith("LOCAL_RESULT "):
        local_data = json.loads(line[len("LOCAL_RESULT "):])
        break

check(local_data is not None, "local page printed LOCAL_RESULT")
if local_data is not None:
    doc = local_data.get("doc_html", {})
    check(
        doc.get("status") == 200
        and doc.get("ct") == "text/html"
        and doc.get("all") == "content-type: text/html\r\n"
        and doc.get("docType") == "text/html"
        and doc.get("text") == "hello",
        "file: HTML responseType='document' + 1 Content-Type line (got %r)" % (doc,)
    )

    expected_types = [
        ("sample.txt", "text/plain", None),
        ("sample.json", "application/json", None),
        ("sample.css", "text/css", None),
        ("sample.js", "text/javascript", None),
        ("sample.xml", "application/xml", "a"),
        ("sample.svg", "image/svg+xml", "svg"),
    ]
    for name, mime, xml_root in expected_types:
        fd = local_data.get("fetch_" + name, {})
        xd = local_data.get("xhr_" + name, {})
        check(
            fd.get("status") == 200 and fd.get("ct") == mime,
            "fetch file: %s Content-Type=%s (got %r)" % (name, mime, fd)
        )
        check(
            xd.get("status") == 200
            and xd.get("ct") == mime
            and xd.get("all") == ("content-type: %s\r\n" % mime)
            and xd.get("xml") == xml_root,
            "async XHR file: %s Content-Type=%s, 1 header line, xml=%r (got %r)" % (name, mime, xml_root, xd)
        )

    for name in ("sample.unknown", "noext"):
        fd = local_data.get("fetch_" + name, {})
        xd = local_data.get("xhr_" + name, {})
        check(
            fd.get("status") == 200 and fd.get("ct") is None,
            "fetch file: %s omits Content-Type (got %r)" % (name, fd)
        )
        check(
            xd.get("status") == 200 and xd.get("ct") is None and xd.get("all") == "",
            "async XHR file: %s omits Content-Type (got %r)" % (name, xd)
        )

    expected_data = [
        ("default", "text/plain;charset=US-ASCII"),
        ("html", "text/html;charset=utf-8"),
        ("json", "application/json"),
        ("octet", "application/octet-stream"),
    ]
    for key, mime in expected_data:
        fd = local_data.get("fetch_data_" + key, {})
        xd = local_data.get("xhr_data_" + key, {})
        check(
            fd.get("status") == 200 and fd.get("ct") == mime,
            "fetch data: %s Content-Type=%s (got %r)" % (key, mime, fd)
        )
        check(
            xd.get("status") == 200
            and xd.get("ct") == mime
            and xd.get("all") == ("content-type: %s\r\n" % mime),
            "async XHR data: %s Content-Type=%s (got %r)" % (key, mime, xd)
        )

    # Guard 1: non-GET on file: and data:
    gp_file = local_data.get("guard_post_file", {})
    gp_data = local_data.get("guard_post_data", {})
    check(gp_file.get("rejected") is True, "guard 1a: POST fetch file: rejects (got %r)" % (gp_file,))
    check(
        gp_data.get("status") == 0 and gp_data.get("ct") is None and gp_data.get("all") == "",
        "guard 1b: POST async XHR data: fails without headers (got %r)" % (gp_data,)
    )

    # Guard 2: missing local file
    gm_fetch = local_data.get("guard_missing_fetch", {})
    gm_xhr = local_data.get("guard_missing_xhr", {})
    check(gm_fetch.get("rejected") is True, "guard 2a: missing file: fetch rejects (got %r)" % (gm_fetch,))
    check(
        gm_xhr.get("status") == 0 and gm_xhr.get("ct") is None and gm_xhr.get("all") == "",
        "guard 2b: missing file: async XHR fails without headers (got %r)" % (gm_xhr,)
    )

    # Guard 3: overrideMimeType + post-load dynamic fetch
    go = local_data.get("guard_override_mime", {})
    check(
        go.get("status") == 200 and go.get("ct") == "text/html" and go.get("hasDoc") is False,
        "guard 3: overrideMimeType('text/plain') prevents HTML document parse while keeping Content-Type (got %r)" % (go,)
    )
    pl = local_data.get("post_load_fetch", {})
    check(
        pl.get("status") == 200 and pl.get("ct") == "text/plain",
        "post-load dynamic fetch file: sample.txt returns text/plain (got %r)" % (pl,)
    )


# --- Part 2: web (http:) response headers completely unchanged ---
class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def send_raw(self, headers, body):
        payload = body.encode("utf-8")
        lines = ["HTTP/1.1 200 OK"]
        for name, value in headers:
            lines.append("%s: %s" % (name, value))
        lines.append("Content-Length: %d" % len(payload))
        lines.append("Connection: close")
        self.wfile.write(("\r\n".join(lines) + "\r\n\r\n").encode("ascii") + payload)
        self.wfile.flush()

    def do_GET(self):
        if self.path == "/page":
            html = """<!DOCTYPE html><meta charset="utf-8"><script>
var out = {};
var pending = 2;
function done(k, v) {
  out[k] = v;
  if (--pending === 0) console.log('WEB_RESULT ' + JSON.stringify(out));
}
fetch('/api').then(function(r) {
  done('fetch_api', {
    status: r.status,
    ct: r.headers.get('content-type'),
    x1: r.headers.get('x-custom-one'),
    x2: r.headers.get('x-custom-two')
  });
});
var x = new XMLHttpRequest();
x.open('GET', '/api');
x.onloadend = function() {
  done('xhr_api', {
    status: x.status,
    ct: x.getResponseHeader('Content-Type'),
    x1: x.getResponseHeader('X-Custom-One'),
    x2: x.getResponseHeader('X-Custom-Two'),
    all: x.getAllResponseHeaders()
  });
};
x.send();
</script>"""
            self.send_raw([("Content-Type", "text/html; charset=utf-8")], html)
        elif self.path == "/api":
            self.send_raw([
                ("Content-Type", "text/plain; charset=utf-8"),
                ("X-Custom-One", "alpha"),
                ("X-Custom-Two", "beta"),
            ], "web-ok")
        else:
            self.send_response(404)
            self.end_headers()


server = HTTPServer(("127.0.0.1", 0), Handler)
port = server.server_port
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    res_web = subprocess.run(
        [browser, "--run", "--async", "--settle-ms=3000", "http://127.0.0.1:%d/page" % port],
        cwd=work, capture_output=True, text=True, errors="replace", timeout=30
    )
finally:
    server.shutdown()
    server.server_close()

if res_web.returncode != 0:
    print("web browser exit %d: %s" % (res_web.returncode, res_web.stderr[-600:]))

web_data = None
for line in res_web.stdout.splitlines():
    if line.startswith("WEB_RESULT "):
        web_data = json.loads(line[len("WEB_RESULT "):])
        break

check(web_data is not None, "web page printed WEB_RESULT")
if web_data is not None:
    fa = web_data.get("fetch_api", {})
    xa = web_data.get("xhr_api", {})
    check(
        fa.get("status") == 200
        and fa.get("ct") == "text/plain; charset=utf-8"
        and fa.get("x1") == "alpha"
        and fa.get("x2") == "beta",
        "web http: fetch headers unchanged (got %r)" % (fa,)
    )
    all_lines = [l for l in xa.get("all", "").split("\r\n") if l]
    check(
        xa.get("status") == 200
        and xa.get("ct") == "text/plain; charset=utf-8"
        and xa.get("x1") == "alpha"
        and xa.get("x2") == "beta"
        and "content-type: text/plain; charset=utf-8" in all_lines
        and "x-custom-one: alpha" in all_lines
        and "x-custom-two: beta" in all_lines,
        "web http: async XHR headers unchanged (got %r)" % (xa,)
    )

print("browser-local-fetch-content-type-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
