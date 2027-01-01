#!/bin/sh
# Checks small rules of the web API on the Linux host: which child is
# document.body, which link a click follows, the method a tainted canvas
# names, the origin of an about: document's location, a popover shown while
# another is being shown, the parser's scope inside a select, the navigate
# event of a frame (a source set by setAttribute, a user's click on a link
# that names the frame), the module a failed load names, and the multipart
# body of a form in an encoding with shift states.
# Last line: browser-web-api-details-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-web-api-details-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-web-api-details-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

"$python" -I - "$browser" <<'PY'
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

browser = sys.argv[1]
failures = 0
pages = {}
posted = []

PRE = """<!DOCTYPE html><meta charset=utf-8><script>
function R() { console.log('R ' + [].join.call(arguments, ' | ')); }
function E(f) { try { f(); return 'ok'; } catch (e) { return e.name; } }
function T(u) { return String(u).replace(/.*\\//, ''); }
</script>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def answer(self, status, kind, body):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        page = pages.get(self.path.split("?")[0][1:])
        if page is None:
            self.answer(404, "text/plain", b"none")
        else:
            self.answer(200, page[0], page[1].encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        boundary = self.headers["Content-Type"].split("boundary=")[1].encode()
        posted.append(body.replace(boundary, b"B"))
        self.answer(200, "text/html", b"ok")


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = "http://127.0.0.1:%d/" % server.server_address[1]


def show(name, options=()):
    """Runs the browser on a page of the server and gives what it printed."""
    run = subprocess.run([browser, "--run", "--async", "--threads", "--width=800", "--height=600", "--settle-ms=1500", *options, base + name],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    return run.stdout.decode("utf-8", "replace")


def check(name, got, want):
    global failures
    if got == want:
        print("PASS " + name)
        return
    failures += 1
    print("FAIL %s\n  got  %r\n  want %r" % (name, got, want))


def page(name, body, want, options=()):
    """A page and the R lines it prints."""
    pages[name] = ("text/html", PRE + body)
    lines = [line[2:] for line in show(name, options).splitlines() if line.startswith("R ")]
    check(name, lines, want)


pages["a.html"] = pages["b.html"] = pages["c.html"] = ("text/html", "x")
pages["p.svg"] = ("image/svg+xml", '<svg xmlns="http://www.w3.org/2000/svg" width="9" height="9"/>')

page("body", """<body id=b><script>var h = document.documentElement, f = document.createElement('frameset');
document.bgColor = 'red'; f.id = 'f'; h.insertBefore(f, document.body); R(document.body.id, document.bgColor); f.remove(); R(document.body.id);
h.appendChild(f); R(document.body.id);</script>""", ["f | ", "b", "b"])

page("link", """<a href="#outer" id=o>o</a><svg><a href="#so"><a id=si><rect width=9 height=9 id=r /></a></a></svg>
<label for=cc id=l>x</label><input type=checkbox id=cc><script>onload = function () { var i = document.createElement('a');
o.appendChild(i); i.click(); R(location.hash); i.href = '#in'; i.click(); R(location.hash);
r.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true })); R(location.hash);
si.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', '#xl');
r.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true })); R(location.hash);
var j = document.createElement('a'); l.appendChild(j); j.click(); R(cc.checked); };</script>""", ["#outer", "#in", "#so", "#xl", "true"])

page("canvas", """<canvas id=c></canvas><script>var i = new Image(); i.onload = function () { c.getContext('2d').drawImage(i, 0, 0);
['toDataURL', 'toBlob'].forEach(function (m) { try { c[m](function () {}); R('none'); } catch (e) { R(e.name, e.message.split("'")[1]); } }); };
i.src = location.href.replace('127.0.0.1', 'localhost').replace(/[^\\/]*$/, 'p.svg');</script>""", ["SecurityError | toDataURL", "SecurityError | toBlob"])

page("origin", """<iframe id=f></iframe><iframe id=s srcdoc="hi"></iframe><script>onload = function () { [f, s].forEach(function (z) {
var w = z.contentWindow; R(w.location.origin, w.origin === origin); }); };</script>""", ["null | true", "null | true"])

page("popover", """<div id=a popover>a</div><div id=b popover>b</div><div id=c popover=manual>c</div><script>
var P = b; P.onbeforetoggle = function (e) { if (e.newState === 'open') R(E(function () { c.showPopover(); }), E(function () { P.showPopover(); }), E(function () { a.hidePopover(); })); };
a.showPopover(); P.showPopover(); R([a, P, c].map(function (p) { return p.matches(':popover-open'); }));
P.onbeforetoggle = null; R(E(function () { c.showPopover(); }), c.matches(':popover-open')); P.hidePopover();
P.onbeforetoggle = function () { P.removeAttribute('popover'); }; R(E(function () { P.showPopover(); })); P.setAttribute('popover', '');
P.onbeforetoggle = function () { P.remove(); }; R(E(function () { P.showPopover(); })); R(E(function () { a.showPopover(); }));</script>""",
     ["InvalidStateError | InvalidStateError | ok", "false,true,false", "ok | true", "NotSupportedError", "InvalidStateError", "ok"])

page("select", """<div id=q><button>a<select><button>b</button></select></button></div><div id=p><p>a<select><p>b</select>c</div>
<div id=v><button>1<select></button>2</select>3</button></div><script>[q, p, v].forEach(function (e) { R(e.innerHTML); });</script>""",
     ["<button>a<select><button>b</button></select></button>", "<p>a<select><p>b</p></select>c</p>", "<button>1<select>2</select>3</button>"])

page("source", """<iframe id=f src="a.html"></iframe><iframe id=n></iframe><script>onload = function () { var w = f.contentWindow, stop = true;
w.navigation.onnavigate = function (e) { R('nav', T(e.destination.url)); if (stop) e.preventDefault(); };
n.contentWindow.navigation.onnavigate = function () { R('blank'); };
f.setAttribute('src', 'b.html'); R(f.getAttribute('src')); f.setAttribute('title', 'x');
setTimeout(function () { stop = false; f.setAttribute('src', 'c.html'); n.setAttribute('src', 'b.html');
setTimeout(function () { R(T(f.contentWindow.location)); }, 400); }, 300); };</script>""", ["nav | b.html", "b.html", "nav | c.html", "c.html"])

NAMED = """<iframe id=f name=ff src="a.html"></iframe><a href="b.html" target=ff id=k style="position:absolute;left:0;top:300px">LINKLINK</a>
<script>onload = function () { f.contentWindow.navigation.onnavigate = function (e) { R(e.userInitiated, e.sourceElement === k); e.preventDefault(); }; %s };</script>"""
page("script-click", NAMED % "k.click();", ["false | true"])
page("user-click", NAMED % "", ["true | true"], ["--click=20,310"])

pages["m2.js"] = ("text/javascript", "import './nofile.js';")
pages["module"] = ("text/html", "<script type=module>import './m1.js'</script><script type=module src='m2.js'></script><script type=module src='m3.js'></script>")
check("module", sorted(line.split("/")[-1].split(":")[0] for line in show("module").splitlines() if "Failed to load module" in line),
      ["m1.js", "m3.js", "nofile.js"])

pages["form"] = ("text/html", """<meta charset=utf-8><iframe name=fr></iframe><form id=f target=fr method=post enctype=multipart/form-data
accept-charset=iso-2022-jp action=x><input name="n&#xa5;" value="v&#xa5;"><input name=a value="&#x3042;"></form><script>onload = function () {
var d = new DataTransfer(), i = document.createElement('input'); d.items.add(new File(['body'], '\\u203e.txt', { type: 'text/plain' }));
i.type = 'file'; i.name = 'z'; i.files = d.files; f.append(i); f.submit(); };</script>""")
show("form")
check("form", posted, [b'--B\r\nContent-Disposition: form-data; name="n\x1b(J\\\x1b(B"\r\n\r\nv\x1b(J\\\x1b(B\r\n'
                       b'--B\r\nContent-Disposition: form-data; name="a"\r\n\r\n\x1b$B$"\x1b(B\r\n'
                       b'--B\r\nContent-Disposition: form-data; name="z"; filename="\x1b(J~.txt\x1b(B"\r\nContent-Type: text/plain\r\n\r\nbody\r\n--B--\r\n'])
sys.exit(1 if failures else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
