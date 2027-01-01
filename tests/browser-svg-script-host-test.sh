#!/bin/sh
# Checks on the Linux host that the scripts of the SVG namespace run: classic
# and module ones of the HTML parser, inline or named by href, those a script
# puts into a document, those of frames and of documents read as XML, and those
# a policy names by a nonce; and that the scripts of an SVG shown as a picture
# do not run.
# Last line: browser-svg-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-script}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-svg-script-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import subprocess, sys, threading, time, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
asked = []

# Every page reports that it has loaded, and marks what ran in order.
HEAD = """<!DOCTYPE html><meta charset=utf-8><title>t</title><body><script>
var SVG = 'http://www.w3.org/2000/svg';
var XLINK = 'http://www.w3.org/1999/xlink';
var seq = [];
function mark(x) { console.log('ran ' + x); seq.push(x); }
document.addEventListener('load', function (e) { if (e.target.localName === 'script' && e.target.id) console.log('ran load-' + e.target.id); }, true);
addEventListener('load', function () { console.log('ran load'); setTimeout(function () { console.log('ran order ' + seq.join(',')); }, 100); });
</script>"""

# Inline SVG scripts of the HTML parser, and what of them is their text.
PARSED = HEAD + """<svg><script id=a>mark('inline ' + (document.currentScript.id === 'a') + ' ' + (this === window))</script>
<script><![CDATA[mark('cdata ' + (1<2))]]></script>
<script>mark('entity ' + (1&lt;2))</script>
<script>mark('com'<!-- a comment -->+'ment')</script>
<script type="">mark('type-empty')</script>
<script type="text/javascript">mark('type-js')</script>
<script type=" Text/JavaScript ">mark('type-folded')</script>
<script language="vbscript">mark('language')</script>
<script nomodule>mark('nomodule')</script>
<script defer>mark('defer')</script>
<script async>mark('async')</script>
<script type=module>console.log('ran module ' + document.currentScript)</script></svg>"""

# Ones of the parser naming a file, run in order; defer waits for nothing, async for the parse.
PARSED_FILES = HEAD + """<svg xmlns:xlink="http://www.w3.org/1999/xlink"><script id=a href="/p-self.js"/>
<script id=b xlink:href="/p-xlink.js"></script><script id=d defer href="/p-defer.js"></script>
<script id=e async href="/p-async.js"></script><script>mark('next')</script></svg>"""

# An SVG script of the parser with nothing to run yet runs once it gets text, an href or a type that runs.
PARSED_LATER = HEAD + """<svg xmlns:xlink="http://www.w3.org/1999/xlink"><script id=e1></script><script id=e2></script>
<script id=e3></script><script id=t type=text/plain>mark('retyped')</script></svg>
<script>
document.getElementById('e1').append("mark('filled')");
document.getElementById('e2').setAttribute('href', '/parsed-empty.js');
document.getElementById('e3').setAttributeNS(XLINK, 'xlink:href', '/parsed-xlink.js');
var t = document.getElementById('t');
t.removeAttribute('type');
t.append('');
</script>"""

# What a script writes follows it, inside the same svg.
WRITTEN = HEAD + r"""<svg><script>document.write('\x3cscript>mark("written " + (document.currentScript.namespaceURI === SVG))\x3c/script>'); mark('writer')</script></svg>"""

# SVG scripts a script makes and puts into the document.
DYNAMIC = HEAD + """<svg id=host></svg><script>
function make(text) {
  var s = document.createElementNS(SVG, 'script');
  if (text)
    s.textContent = text;
  return s;
}
var host = document.getElementById('host');
var c1 = make("mark('created ' + (document.currentScript === c1))");
host.appendChild(c1);
var c2 = make('');
host.appendChild(c2);
c2.appendChild(document.createTextNode("mark('later-text')"));
var c3 = make('');
c3.id = 'c3';
c3.setAttribute('href', '/dyn-href.js');
host.appendChild(c3);
var c4 = make('');
host.appendChild(c4);
c4.setAttributeNS(XLINK, 'xlink:href', '/dyn-xlink.js');
var f = document.createDocumentFragment();
f.appendChild(make("mark('fragment-one')"));
f.appendChild(make("mark('fragment-two')"));
host.appendChild(f);
var m = make("console.log('ran dyn-module')");
m.setAttribute('type', 'module');
host.appendChild(m);
var p = document.createElementNS(SVG, 'svg:script');
p.textContent = "mark('prefixed')";
host.appendChild(p);
</script>"""

# Module scripts of the parser named by href: they run after the parse, in order, with no current script.
MODULE = HEAD + """<svg xmlns:xlink="http://www.w3.org/1999/xlink">
<script id=mh type=module href="/mod-href.js"></script><script id=mx type=module xlink:href="/mod-xlink.js"></script>
</svg><script>mark('classic');</script>"""

# Inline SVG scripts of a frame's parser and of what is written into a frame's document.
PARSED_FRAMES = HEAD + r"""<iframe srcdoc="<svg><script>console.log('ran frame-inline ' + (window !== top))</script><script type=module>console.log('ran frame-module')</script><script id=e></script></svg><script>document.getElementById('e').append(&quot;console.log('ran frame-filled')&quot;)</script>"></iframe>
<iframe id=f></iframe>
<script>
addEventListener('load', function () {
  var d = document.getElementById('f').contentDocument;
  d.open();
  d.write('<svg><script>console.log("ran stream-inline")\x3c/script></svg>');
  d.close();
});
</script>"""

# Scripts a policy names by a nonce, of the parser and made by a script.
NONCE = HEAD.replace("<script>", "<script nonce=abc>") + """<svg id=host><script nonce=abc>mark('nonce')</script>
<script nonce=abc type=module>console.log('ran nonce-module')</script><script nonce=abc href="/nonce-file.js"/></svg>
<script nonce=abc>
var s = document.createElementNS(SVG, 'script');
s.setAttribute('nonce', 'abc');
s.textContent = "mark('nonce-made')";
document.getElementById('host').appendChild(s);
</script>"""

# Documents read as XML: their scripts of the SVG namespace run in document order with the HTML ones.
NS = 'xmlns="http://www.w3.org/2000/svg" xmlns:h="http://www.w3.org/1999/xhtml" xmlns:xlink="http://www.w3.org/1999/xlink"'
XML_MARK = """<h:script><![CDATA[
var seq = [];
var SVG = 'http://www.w3.org/2000/svg';
function mark(x) { console.log('ran ' + x); seq.push(x); }
addEventListener('load', function () { setTimeout(function () { console.log('ran order ' + seq.join(',')); }, 100); });
document.addEventListener('load', function (e) { if (e.target.id) console.log('ran load-' + e.target.id); }, true);
]]></h:script>"""


def svg(body):
    return "<svg %s>%s%s</svg>" % (NS, XML_MARK, body)


XML_INLINE = svg("""
<script>mark('inline ' + (document.currentScript.namespaceURI === SVG) + ' ' + (this === window))</script>
<script><![CDATA[mark('cdata ' + (1<2))]]></script>
<g><g><script>mark('deep')</script></g></g>
<h:script>mark('html')</h:script>
<script>mark('last')</script>""")
XML_FILES = svg("""
<script id="a" href="/p-self.js"/><script id="b" xlink:href="/p-xlink.js"/>
<script id="d" defer="defer" href="/p-defer.js"/><script>mark('next')</script>""")
XML_MADE = svg("""
<script>var s = document.createElementNS(SVG, 'script'); s.textContent = "mark('dynamic')"; document.documentElement.appendChild(s); mark('after-dynamic')</script>""")
XHTML = """<html xmlns="http://www.w3.org/1999/xhtml" xmlns:s="http://www.w3.org/2000/svg"><head><script><![CDATA[
var seq = [];
function mark(x) { console.log('ran ' + x); seq.push(x); }
addEventListener('load', function () { setTimeout(function () { console.log('ran order ' + seq.join(',')); }, 100); });
]]></script></head><body>
<s:svg><s:script>mark('prefixed ' + (document.currentScript.prefix === 's'))</s:script></s:svg>
<svg xmlns="http://www.w3.org/2000/svg"><script>mark('default-svg')</script></svg>
<script>mark('html')</script>
<s:script>mark('bare-prefixed')</s:script>
</body></html>"""
TEXT_XML = """<?xml version="1.0"?><root xmlns:s="http://www.w3.org/2000/svg"><s:script>console.log('ran text-xml')</s:script></root>"""
ROOT_SCRIPT = """<script xmlns="http://www.w3.org/2000/svg">console.log('ran root ' + (document.currentScript === document.documentElement))</script>"""
XML_NONCE = """<svg %s><script nonce="abc">console.log('ran nonce')</script><h:script nonce="abc">console.log('ran nonce-html')</h:script></svg>""" % NS

FRAMED = """<svg %s><script>console.log('ran frame-svg')</script><script href="/frame-file.js"/></svg>""" % NS
OBJECT = """<svg %s><script>console.log('ran object-svg')</script></svg>""" % NS
DATA = "data:image/svg+xml," + urllib.parse.quote("""<svg xmlns="http://www.w3.org/2000/svg"><script>console.log('ran data-svg')</script></svg>""")
XML_FRAMES = HEAD + """<iframe src="/framed.svg"></iframe>
<object data="/object.svg" type="image/svg+xml"></object>
<iframe src="%s"></iframe>""" % DATA

# An SVG shown as a picture, holding scripts of several kinds: none of them runs.
PICTURE = ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:h="http://www.w3.org/1999/xhtml" width="10" height="10">'
           '<script>console.log("ran picture inline")</script><script href="/picture.js"/>'
           '<script type="module">console.log("ran picture module")</script><script type="module" href="/picture-module.js"/>'
           '<h:script>console.log("ran picture html")</h:script><h:script src="/picture-html.js"/>'
           '<defs><mask id="m"><script>console.log("ran picture mask")</script><rect width="10" height="10" fill="white"/></mask></defs>'
           '<rect id="r" width="10" height="10"/></svg>')
PICTURES = HEAD + """<style>#b { width: 10px; height: 10px; background-image: url(/pictures.svg); }
#m { width: 10px; height: 10px; background: green; mask-image: url(/pictures.svg); -webkit-mask-image: url(/pictures.svg); }
#c::before { content: url(/pictures.svg); }
#u { width: 10px; height: 10px; cursor: url(/pictures.svg), auto; }</style>
<img id=i src=/pictures.svg><img src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='4' height='4'%3E%3Cscript%3Econsole.log('ran data')%3C/script%3E%3C/svg%3E">
<div id=b></div><div id=m></div><div id=c></div><div id=u>u</div><video poster=/pictures.svg width=10 height=10></video>
<picture><source srcset=/pictures.svg type=image/svg+xml><img></picture><canvas id=v width=10 height=10></canvas>
<svg width=20 height=20><image href=/pictures.svg width=10 height=10 /><use href="/pictures.svg#r"/></svg>
<script>
var i = document.getElementById('i');
addEventListener('load', function () {
  document.getElementById('v').getContext('2d').drawImage(i, 0, 0);
  console.log('ran drawn ' + i.naturalWidth);
});
</script>"""

# The path of each document, its policy header, its markup, and what runs in it.
CASES = {
    "/parsed": (None, PARSED, ["async", "cdata true", "comment", "defer", "entity true", "inline true true", "language", "load",
                               "module null", "nomodule", "type-empty", "type-folded", "type-js",
                               "order inline true true,cdata true,entity true,comment,type-empty,type-js,type-folded,"
                               "language,nomodule,defer,async"]),
    "/parsed-files": (None, PARSED_FILES, ["async", "defer", "load", "load-a", "load-b", "load-d", "load-e", "next",
                                           "order self,xlink,defer,next", "self", "xlink"]),
    "/parsed-later": (None, PARSED_LATER, ["filled", "load", "load-e2", "load-e3", "order filled,retyped,parsed-empty,parsed-xlink",
                                           "parsed-empty", "parsed-xlink", "retyped"]),
    "/written": (None, WRITTEN, ["load", "order written true,writer", "writer", "written true"]),
    "/dynamic": (None, DYNAMIC, ["created true", "dyn-module", "fragment-one", "fragment-two", "later-text", "load", "load-c3",
                                 "order created true,later-text,fragment-one,fragment-two,prefixed,dyn-href,dyn-xlink",
                                 "dyn-href", "dyn-xlink", "prefixed"]),
    "/module": (None, MODULE, ["classic", "load", "load-mh", "load-mx", "mod-href", "mod-xlink", "order classic,href,xlink"]),
    "/parsed-frames": (None, PARSED_FRAMES, ["frame-filled", "frame-inline true", "frame-module", "load", "order ",
                                             "stream-inline"]),
    "/nonce": ("script-src 'nonce-abc'", NONCE, ["load", "nonce", "nonce-file", "nonce-made", "nonce-module",
                                                 "order nonce,nonce-made"]),
    "/inline.svg": (None, XML_INLINE, ["cdata true", "deep", "html", "inline true true", "last",
                                       "order inline true true,cdata true,deep,html,last"]),
    "/files.svg": (None, XML_FILES, ["defer", "load-a", "load-b", "load-d", "next", "order self,xlink,defer,next", "self", "xlink"]),
    "/made.svg": (None, XML_MADE, ["after-dynamic", "dynamic", "order dynamic,after-dynamic"]),
    "/prefixed.xhtml": (None, XHTML, ["bare-prefixed", "default-svg", "html", "prefixed true",
                                      "order prefixed true,default-svg,html,bare-prefixed"]),
    "/plain.xml": (None, TEXT_XML, ["text-xml"]),
    "/root.svg": (None, ROOT_SCRIPT, ["root true"]),
    "/nonce.svg": ("script-src 'nonce-abc'", XML_NONCE, ["nonce", "nonce-html"]),
    "/xml-frames": (None, XML_FRAMES, ["data-svg", "frame-file", "frame-svg", "load", "object-svg", "order "]),
    "/pictures": (None, PICTURES, ["drawn 10", "load", "order "]),
}

# The pages whose frames read documents from the server: they load on the threads.
THREADS = {"/xml-frames"}

# The second of two files a page asks for together, answered after the first: each script runs as its file arrives.
SECOND = {"/parsed-xlink.js", "/dyn-xlink.js"}

# The files a page must not ask for.
FORBIDDEN = {
    "/pictures": ["/picture.js", "/picture-module.js", "/picture-html.js"],
}
FILES = {
    "/pictures.svg": ("image/svg+xml", PICTURE),
    "/framed.svg": ("image/svg+xml", FRAMED),
    "/object.svg": ("image/svg+xml", OBJECT),
    "/p-self.js": ("text/javascript", "mark('self')"),
    "/p-xlink.js": ("text/javascript", "mark('xlink')"),
    "/p-defer.js": ("text/javascript", "mark('defer')"),
    "/p-async.js": ("text/javascript", "console.log('ran async')"),
    "/parsed-empty.js": ("text/javascript", "mark('parsed-empty')"),
    "/parsed-xlink.js": ("text/javascript", "mark('parsed-xlink')"),
    "/dyn-href.js": ("text/javascript", "mark('dyn-href')"),
    "/dyn-xlink.js": ("text/javascript", "mark('dyn-xlink')"),
    "/mod-href.js": ("text/javascript", "seq.push('href'); console.log('ran mod-href')"),
    "/mod-xlink.js": ("text/javascript", "seq.push('xlink'); console.log('ran mod-xlink')"),
}


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        asked.append(self.path)
        policy = None
        kind = "text/javascript"
        if self.path in CASES:
            policy, body, _ = CASES[self.path]
            suffix = self.path.rpartition(".")[2]
            kind = {"svg": "image/svg+xml", "xhtml": "application/xhtml+xml", "xml": "text/xml"}.get(suffix, "text/html; charset=utf-8")
        elif self.path in FILES:
            kind, body = FILES[self.path]
        else:
            body = "console.log('ran %s')" % self.path[1:].split(".")[0]
        payload = body.encode("utf-8")
        if self.path in SECOND:
            time.sleep(0.2)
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
    for path, (policy, body, expected) in CASES.items():
        del asked[:]
        url = "http://127.0.0.1:%d%s" % (server.server_port, path)
        threads = ["--threads"] if path in THREADS else []
        result = subprocess.run([browser, "--run", "--settle-ms=1000"] + threads + [url], cwd=work,
                                capture_output=True, text=True, errors="replace", timeout=60)
        ran = sorted(line[4:] for line in result.stdout.splitlines() if line.startswith("ran "))
        check(result.returncode == 0, "%s: the browser ends well (%d)" % (path, result.returncode))
        check(path in asked, "%s: the document was read" % path)
        check(ran == sorted(expected), "%s: ran %s, expected %s" % (path, ran, sorted(expected)))
        fetched = [wanted for wanted in FORBIDDEN.get(path, []) if wanted in asked]
        check(not fetched, "%s: asked for nothing it must not (%s)" % (path, fetched))
        if ran != sorted(expected):
            print(result.stdout[-1500:])
finally:
    server.shutdown()
    server.server_close()

print("browser-svg-script-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
