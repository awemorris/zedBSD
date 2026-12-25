#!/bin/sh
# Checks, on the Linux host, that a page cannot make one request of the browser
# into two, nor add a line to one, by what it gives as a method, a body or a cookie
# (net/http.c, net/cookie.c, bind/prelude.c): the bytes two servers of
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
        try:
            connection.sendall((b"HTTP/1.1 403 No\r\n" if refused else b"HTTP/1.1 200 OK\r\n" + ALLOW) +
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
