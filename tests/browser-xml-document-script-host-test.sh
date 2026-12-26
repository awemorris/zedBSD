#!/bin/sh
# Checks on the Linux host that the scripts of XML documents and of frames run:
# in document order, from text, CDATA or a file, made by a script or copied out
# of a template, in frames as in pages, in the empty scripts of a frame's
# document filled after it has loaded, and under a policy that names them by a
# nonce.
# Last line: browser-xml-document-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-document-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xml-document-script}
python=${PYTHON:-/usr/bin/python3}
name=browser-xml-document-script-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0

XHTML = "http://www.w3.org/1999/xhtml"
SVG = "http://www.w3.org/2000/svg"

# Path to (content type, policy header or None, body).
DOCUMENTS = {}
# Case name to (path of the document, what runs in order).
CASES = {}


def script(kind, text, attributes=""):
    tag = "script" if kind == "xhtml" else "h:script"
    return "<%s%s><![CDATA[%s]]></%s>" % (tag, attributes, text, tag)


def document(kind, content):
    if kind == "xhtml":
        return ('<html xmlns="%s"><body>%s</body></html>' % (XHTML, content), "application/xhtml+xml")
    return ('<svg xmlns="%s" xmlns:h="%s">%s</svg>' % (SVG, XHTML, content), "image/svg+xml")


def add(case, content, kind, expected, policy=None):
    """A case run both as the page itself and as a frame's document."""
    body, mime = document(kind, content)
    path = "/%s" % case
    DOCUMENTS[path] = (mime, policy, body)
    CASES[case] = (path, expected)
    outer = "/frame-%s" % case
    DOCUMENTS[outer] = ("text/html", None, '<!DOCTYPE html><meta charset=utf-8><title>t</title><body><iframe src="%s"></iframe>' % path)
    CASES["frame-" + case] = (outer, expected)


def xml_cases(kind):
    box = "div" if kind == "xhtml" else "g"

    content = (script(kind, "console.log('ran first');")
               + script(kind, "console.log('ran cdata ' + (1 < 2));")
               + script(kind, "", ' src="/file.js"')
               + "<%s><%s>%s</%s></%s>" % (box, box, script(kind, "console.log('ran deep');"), box, box)
               + script(kind, "console.log('ran last');"))
    add("%s-order" % kind, content, kind, ["first", "cdata true", "file", "deep", "last"])

    make = "var s = document.createElementNS('%s', 'script');" % XHTML
    content = (script(kind, "console.log('ran start');" + make + "s.textContent = \"console.log('ran made')\";"
                      "document.documentElement.appendChild(s); console.log('ran start-end');")
               + script(kind, "console.log('ran after');"))
    add("%s-made" % kind, content, kind, ["start", "made", "start-end", "after"])

    content = script(kind, make + "s.setAttribute('src', '/made-file.js'); document.documentElement.appendChild(s);"
                     "console.log('ran start');")
    add("%s-made-file" % kind, content, kind, ["start", "made-file"])

    content = script(kind, make + "s.textContent = \"console.log('ran copy')\";"
                     "document.documentElement.appendChild(s.cloneNode(true)); console.log('ran start');")
    add("%s-made-copy" % kind, content, kind, ["copy", "start"])

    template = "template" if kind == "xhtml" else "h:template"
    content = ('<%s id="t">%s</%s>' % (template, script(kind, "console.log('ran copied');"), template)
               + script(kind, "document.documentElement.appendChild(document.importNode(document.getElementById('t').content, true));"
                        "console.log('ran start');"))
    add("%s-template-copy" % kind, content, kind, ["copied", "start"])

    content = (script(kind, "console.log('ran nonce');", ' nonce="abc"')
               + script(kind, "", ' nonce="abc" src="/nonce-file.js"')
               + script(kind, "console.log('ran nonce-last');", ' nonce="abc"'))
    add("%s-nonce" % kind, content, kind, ["nonce", "nonce-file", "nonce-last"], "script-src 'nonce-abc'")

    content = script(kind, make + "s.setAttribute('src', '/trusted-file.js'); document.documentElement.appendChild(s);"
                     "console.log('ran start');", ' nonce="abc"')
    add("%s-trusted" % kind, content, kind, ["start", "trusted-file"], "script-src 'nonce-abc' 'strict-dynamic'")


def html(content):
    return "<!DOCTYPE html><meta charset=utf-8><title>t</title><body>" + content


def add_html(case, content, expected):
    path = "/%s" % case
    DOCUMENTS[path] = ("text/html", None, html(content))
    CASES[case] = (path, expected)
    outer = "/frame-%s" % case
    DOCUMENTS[outer] = ("text/html", None, html('<iframe src="%s"></iframe>' % path))
    CASES["frame-" + case] = (outer, expected)


def on_load(body):
    return "<script>addEventListener('load', function () { %s });</script>" % body


def html_cases():
    text = "document.createTextNode(\"console.log('ran text')\")"

    # An empty script of the parser runs once text or a src is put into it after the load.
    add_html("empty-text", "<script id=e></script>" + on_load(
        "document.getElementById('e').appendChild(%s); console.log('ran back');" % text), ["text", "back"])
    add_html("empty-src", "<script id=e></script>" + on_load(
        "document.getElementById('e').setAttribute('src', '/e.js'); console.log('ran back');"), ["back", "e"])

    # The same in a frame's document written by open and write.
    content = "<iframe id=f></iframe>" + on_load(
        "var d = document.getElementById('f').contentDocument; d.open(); d.write('<script id=w>\\x3c/script>'); d.close();"
        "d.getElementById('w').appendChild(d.createTextNode('console.log(\"ran text\")')); console.log('ran back');")
    DOCUMENTS["/written-empty"] = ("text/html", None, html(content))
    CASES["written-empty"] = ("/written-empty", ["text", "back"])


xml_cases("xhtml")
xml_cases("svg")
html_cases()


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        policy = None
        kind = "text/javascript"
        if self.path in DOCUMENTS:
            kind, policy, body = DOCUMENTS[self.path]
            kind += "; charset=utf-8"
        else:
            body = "console.log('ran %s')" % self.path[1:].split(".")[0]
        payload = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Access-Control-Allow-Origin", "*")
        if policy is not None:
            self.send_header("Content-Security-Policy", policy)

        # The browser may close a request it no longer wants.
        try:
            self.end_headers()
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

try:
    for case, (path, expected) in CASES.items():
        url = "http://127.0.0.1:%d%s" % (server.server_port, path)
        result = subprocess.run([browser, "--threads", "--run", "--settle-ms=500", url], cwd=work,
                                capture_output=True, text=True, errors="replace", timeout=60)
        ran = [line[4:] for line in result.stdout.splitlines() if line.startswith("ran ")]
        check(result.returncode == 0 and ran == expected, "%s: ran %s, expected %s%s" % (
              case, ran, expected, "" if result.returncode == 0 else " (exit %d)" % result.returncode))
finally:
    server.shutdown()
    server.server_close()

print("browser-xml-document-script-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
