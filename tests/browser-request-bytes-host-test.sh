#!/bin/sh
# Checks, on the Linux host, that a page cannot make one request of the browser
# into two, nor add a line to one, by what it gives as a method, a header, a body
# or a cookie (net/http.c, net/cookie.c, bind/prelude.c, bind/prelude/net.js): the bytes two servers of
# 127.0.0.1 (two origins) get are compared with what each request may be.
# Ordinary methods, header values, cookies and a preflight must still go out
# as they are.
# Last line: browser-request-bytes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-request-bytes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-request-bytes}
[ -x "$browser" ] || { echo "browser-request-bytes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

if HOME="$work/home" timeout 300 /usr/bin/python3 -I - "$browser" <<'PY'
import re
import socket
import subprocess
import sys
import threading

BROWSER = sys.argv[1]
ALLOW = (b"Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: *\r\n"
         b"Access-Control-Allow-Headers: *\r\n")
# A header of a response whose value is beyond U+00FF once the browser has read it.
NAMED = 'Content-Disposition: attachment; filename="\u65e5\u672c.txt"\r\n'.encode()
LOCK = threading.Lock()
PAGE = [b""]
SEEN = []


def answer(name, connection):
    """Keeps all the bytes of a connection (a body or a second request with them) and answers it once."""
    data = b""
    connection.settimeout(2)
    try:
        while b"\r\n\r\n" not in data:
            part = connection.recv(65536)
            if not part:
                break
            data += part
        connection.settimeout(0.1)
        while True:
            part = connection.recv(65536)
            if not part:
                break
            data += part
    except OSError:
        pass
    if data:
        with LOCK:
            SEEN.append((name, data))
        page = data.startswith(b"GET / ")
        refused = data.startswith(b"OPTIONS /deny")
        body = PAGE[0] if page else b"ok"
        extra = NAMED if data.startswith(b"GET /named ") else b""
        try:
            connection.sendall((b"HTTP/1.1 403 No\r\n" if refused else b"HTTP/1.1 200 OK\r\n" + ALLOW + extra) +
                               b"Content-Type: text/html\r\nConnection: close\r\nContent-Length: %d\r\n\r\n" % len(body) + body)
        except OSError:
            pass
    connection.close()


def serve(name):
    """Starts a server on a port of its own, which it returns."""
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(50)

    def accept():
        while True:
            threading.Thread(target=answer, args=(name, listener.accept()[0]), daemon=True).start()

    threading.Thread(target=accept, daemon=True).start()
    return listener.getsockname()[1]


A, B = serve("A"), serve("B")
SPLIT = r"'PUT\r\nContent-Length: 0\r\n\r\nPOST /second HTTP/1.1\r\nX-Added: 1\r\n\r\nGET'"
COOKIE = r"'a=1\r\n\r\nPUT /second HTTP/1.1\r\nHost: h\r\nX-Added: 1\r\nContent-Length: 0\r\n\r\n'"


def xhr(method, url, wait, body="'z'"):
    """A request whose method is written into the object after open() has checked another."""
    return ("var q=new XMLHttpRequest;q.open('POST',%s,%s);q._method=%s;try{q.send(%s)}catch(e){}" %
            (url, wait, method, body))


# Each row: its name, its script, and the start of each request that must come, with bytes it must have.  None: any
# request may come, or none, but none with what the page added outside a body, nor with a body it may not have.
ROWS = []
for wait in ("true", "false"):
    for text, method in (("two lines", SPLIT), ("a space", "'GET /second HTTP/1.1'"), ("none", "''"), ("trace", "'TRACE'"),
                         ("a line feed", r"'GET\nX-Added: 1'"), ("a tab", r"'G\tT'")):
        ROWS.append(("method, " + text + ", async " + wait, xhr(method, "'/x'", wait), []))
        ROWS.append(("method to another origin, " + text + ", async " + wait, xhr(method, "OTHER+'/deny'", wait), []))
    # A body given with a method that changes to one without a body once it was looked at.
    for method in ("GET", "HEAD", "get"):
        for reads in range(4):
            changing = ("var q=new XMLHttpRequest,n=0;q.open('POST',%%s,%s);Object.defineProperty(q,'_method',"
                        "{get:function(){return n++<%d?'POST':'%s'}});try{q.send('PUT /second HTTP/1.1\\r\\nX-Added: 1\\r\\n\\r\\n')}catch(e){}"
                        % (wait, reads, method))
            ROWS.append(("%s with a body after %d reads, async %s" % (method, reads, wait), changing % "'/x'", None))
            ROWS.append(("%s with a body to another origin after %d reads, async %s" % (method, reads, wait), changing % "OTHER+'/x'", None))
        if method != "get":
            ROWS.append(("a page's %s given a body, async %s" % (method, wait),
                         "var q=new XMLHttpRequest;q.open('%s','/x',%s);q.send('z')" % (method, wait),
                         [("A", method.encode() + b" /x HTTP/1.1\r\n", b"")]))
    ROWS.append(("method as it is, async " + wait, xhr("'patch'", "'/x'", wait), [("A", b"patch /x HTTP/1.1\r\n", b"\r\n\r\nz")]))
    ROWS.append(("preflight, async " + wait, xhr("'PUT'", "OTHER+'/yes'", wait),
                 [("B", b"OPTIONS /yes HTTP/1.1\r\n", b"Access-Control-Request-Method: PUT\r\n"),
                  ("B", b"PUT /yes HTTP/1.1\r\n", b"\r\n\r\nz")]))
ROWS += [
    ("replaced test()", "RegExp.prototype.test=function(s){return this.source.indexOf('connect')<0};fetch('/x',{method:%s}).catch(function(){})" % SPLIT, []),
    ("cookie, two lines", "document.cookie=" + COOKIE + ";fetch('/x')", [("A", b"GET /x HTTP/1.1\r\n", b"")]),
    ("cookie to another origin", "document.cookie=" + COOKIE + ";fetch(OTHER+'/x',{credentials:'include',mode:'no-cors'})",
     [("B", b"GET /x HTTP/1.1\r\n", b"")]),
    ("cookie, line feed", r"document.cookie='a=1\nX-Added: 1';fetch('/x')", [("A", b"GET /x HTTP/1.1\r\n", b"")]),
    ("cookie, attribute", r"document.cookie='a=1; path=/\r\nX-Added: 1';fetch('/x')", [("A", b"GET /x HTTP/1.1\r\n", b"")]),
    ("cookies as they are", r"document.cookie='a=1 2';document.cookie='b=\u65e5\t.';document.cookie='c=';fetch('/x')",
     [("A", b"GET /x HTTP/1.1\r\n", "\r\nCookie: a=1 2; b=\u65e5\t.; c=\r\n".encode())]),
    ("header values", r"fetch('/x?q=\u65e5 1',{method:'put',headers:{'x-none':'','x-text':' a:\tb '},body:'\u65e5'})",
     [("A", b"PUT /x?q=%E6%97%A5%201 HTTP/1.1\r\n", b"\r\nx-none: \r\nx-text: a:\tb\r\n")]),
]
# A page whose test() lets a header of two lines through the prelude's own checks, so that only the native ones stand.
TRICK = (r"var T=RegExp.prototype.test;RegExp.prototype.test=function(s){var c=this.source;"
         r"if(c.indexOf('connect')>=0||c.indexOf('\\r\\n')>=0)return false;if(c.indexOf('^[!#')===0)return true;"
         r"return T.call(this,s)};")
# The page tells the server the name of what was thrown: the one request a refused header may leave.
TOLD = "function R(e){fetch('/err/'+e.name)}"
REFUSED = [("A", b"GET /err/TypeError HTTP/1.1\r\n", b"")]
for text, pair in (("value", r"['x-a','1\r\nX-Added: 1']"), ("name", r"['x-b: 1\r\nX-Added','2']")):
    ROWS.append(("header " + text + " of two lines, fetch",
                 TOLD + TRICK + "var p=%s,h={};h[p[0]]=p[1];fetch('/x',{headers:h}).catch(R)" % pair, REFUSED))
    ROWS.append(("header " + text + " of two lines written into a Request, fetch",
                 TOLD + TRICK + "var r=new Request('/x');r.headers._list.push(%s);fetch(r).catch(R)" % pair, REFUSED))
    ROWS.append(("header " + text + " written into a Request that is copied, fetch",
                 "var r=new Request('/x');r.headers._list.push(%s);fetch(r)" % pair, [("A", b"GET /x HTTP/1.1\r\n", b"")]))
    for wait in ("true", "false"):
        ROWS.append(("header " + text + " of two lines, async " + wait,
                     TOLD + TRICK + "var p=%s,q=new XMLHttpRequest;q.open('GET','/x',%s);q.setRequestHeader(p[0],p[1]);"
                     "try{q.send()}catch(e){R(e)}" % (pair, wait), REFUSED))
        ROWS.append(("header " + text + " of two lines written into the list, async " + wait,
                     TOLD + "var q=new XMLHttpRequest;q.open('GET','/x',%s);q._headers._list.push(%s);"
                     "try{q.send()}catch(e){R(e)}" % (wait, pair), REFUSED))
for place in ("'/x'", "OTHER+'/x'"):
    ROWS.append(("beacon type of two lines to " + place,
                 TOLD + TRICK + r"var b=new Blob(['z'],{type:'text/plain'});b._type='text/plain\r\nX-Added: 1';"
                 "try{navigator.sendBeacon(%s,b)}catch(e){R(e)}" % place, REFUSED))
# An empty value, a tab, a character above U+007F and a name given twice go out as they are.
ADDED = (r"add('x-none','');add('x-tab','a\tb');add('x-high','caf\u00e9');add('x-two','1');add('x-two','2');")
LINES = b"\r\nx-none: \r\nx-tab: a\tb\r\nx-high: caf\xc3\xa9\r\nx-two: 1, 2\r\n"
ROWS.append(("header lines as they are, fetch",
             "var h=new Headers;function add(n,v){h.append(n,v)}" + ADDED + "fetch('/x',{headers:h})",
             [("A", b"GET /x HTTP/1.1\r\n", LINES)]))
for wait in ("true", "false"):
    ROWS.append(("header lines as they are, async " + wait,
                 "var q=new XMLHttpRequest;q.open('GET','/x',%s);function add(n,v){q.setRequestHeader(n,v)}" % wait + ADDED + "q.send()",
                 [("A", b"GET /x HTTP/1.1\r\n", LINES)]))
# A value with a character above U+00FF is no header value: each way a page gives one throws a TypeError.
WAYS = ("var v='\\u0100',r=[];[function(){new Headers().append('x-a',v)},function(){new Headers().set('x-a',v)},"
        "function(){new Headers({'x-a':v})},function(){new Request('/x',{headers:{'x-a':v}})},"
        "function(){new Response('',{headers:{'x-a':v}})},"
        "function(){var q=new XMLHttpRequest;q.open('GET','/x');q.setRequestHeader('x-a',v)},"
        "function(){new Request('/x',{headers:{cookie:v}})}].forEach(function(f){try{f();r.push('taken')}catch(e){r.push(e.name)}});"
        "fetch('/got/'+r.join(','))")
ROWS.append(("header value above U+00FF", WAYS,
             [("A", b"GET /got/" + b",".join([b"TypeError"] * 7) + b" HTTP/1.1\r\n", b"")]))
ROWS.append(("header value U+00FF", r"fetch('/x',{headers:{'x-ff':'\u00ff'}})",
             [("A", b"GET /x HTTP/1.1\r\n", b"\r\nx-ff: \xc3\xbf\r\n")]))
# A response's own header keeps its characters, also when the page copies its headers.
NAME = b"attachment%3B%20filename%3D%22%E6%97%A5%E6%9C%AC.txt%22"
ROWS.append(("response header above U+00FF, fetch",
             "fetch('/named').then(function(r){var h=r.headers,n='content-disposition';fetch('/got/'+encodeURIComponent("
             "[h.get(n),new Headers(h).get(n),new Request('/x',{headers:h}).headers.get(n),new Response('',{headers:h}).headers.get(n)]"
             ".join('|')))})",
             [("A", b"GET /named HTTP/1.1\r\n", b""), ("A", b"GET /got/" + b"%7C".join([NAME] * 4) + b" HTTP/1.1\r\n", b"")]))
for wait in ("true", "false"):
    ROWS.append(("response header above U+00FF, async " + wait,
                 "var q=new XMLHttpRequest;q.open('GET','/named',%s);q.onload=function(){fetch('/got/'+encodeURIComponent("
                 "q.getResponseHeader('content-disposition')))};q.send()" % wait,
                 [("A", b"GET /named HTTP/1.1\r\n", b""), ("A", b"GET /got/" + NAME + b" HTTP/1.1\r\n", b"")]))
failed = 0
for flags in ([], ["--async"]):
    for name, script, wanted in ROWS:
        with LOCK:
            SEEN.clear()
        PAGE[0] = ("<!DOCTYPE html><meta charset=utf-8><script>var OTHER='http://127.0.0.1:%d';%s</script>" % (B, script)).encode()
        done = subprocess.run([BROWSER, "--run", "--settle-ms=500", *flags, "http://127.0.0.1:%d/" % A], capture_output=True, timeout=60)
        with LOCK:
            seen = [(place, data) for place, data in SEEN if not re.match(rb"GET /(favicon\.ico)? ", data)]
            shown = any(data.startswith(b"GET / ") for place, data in SEEN)
        good = shown and done.returncode == 0 and (wanted is None or len(seen) == len(wanted))
        for place, start, inside in wanted or []:
            good = good and any(p == place and d.startswith(start) and inside in d for p, d in seen)
        for place, data in seen:
            # What a page added is in no request but as the body of one that may have one.
            head, body = data.split(b"\r\n\r\n", 1) if b"\r\n\r\n" in data else (data, b"")
            good = good and b"X-Added" not in head and b"/second" not in head
            good = good and (body == b"" or not re.match(rb"(?i)(get|head|options) ", data))
        if not good:
            failed += 1
            print("FAIL", " ".join(flags), name, seen)
print("%d rows, %d failed" % (2 * len(ROWS), failed))
sys.exit(1 if failed else 0)
PY
then
	echo "browser-request-bytes-host-test: PASS"
else
	echo "browser-request-bytes-host-test: FAIL"
	exit 1
fi
