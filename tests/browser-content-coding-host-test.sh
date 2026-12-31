#!/bin/sh
# Checks on the Linux host that the browser decodes response bodies in the
# content codings it offers, both as they come and at their end: brotli beside
# gzip, a page run before its body has all come, damaged, cut and very large
# bodies, what is offered to which server, the cache, another origin and a
# download.
# Then the decoder itself (net/coding.c), built with AddressSanitizer and
# UndefinedBehaviorSanitizer and linked with the engine's other objects, as
# tests/browser-content-coding-host-test.c says.  Needs the Linux browser
# (make -f apps/browser/linux/Makefile browser) and python's brotli module.
# Last line: browser-content-coding-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-coding-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${MIKUSCAPE_LINUX_BUILD:-$root/build/browser-linux}
browser=${BROWSER:-$build/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-content-coding-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
"$python" -I -c 'import brotli' 2>/dev/null || { echo "$name: FAIL (python has no brotli module)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd)
mkdir -p "$work/home" || exit 1
fail=0

HOME="$work/home" timeout 600 "$python" -I - "$work" "$browser" <<'PY' || fail=1
import brotli
import hashlib
import os
import random
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
requests = []          # (path, query, Accept-Encoding, Range)
times = {}             # (what, coding) -> seconds

words = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta", "lamp", "river", "stone", "<b>", "\n"]
random.seed(7)
TEXT = " ".join(random.choice(words) + str(random.randrange(1000)) for _ in range(40000)).encode()[:300000]
SMALL = TEXT[:4096]
CACHED = TEXT[1000:21000]
HEX = hashlib.sha256(TEXT).hexdigest()
SMALL_HEX = hashlib.sha256(SMALL).hexdigest()
PACKED = brotli.compress(TEXT, quality=5)


def gzipped(data):
    packer = zlib.compressobj(6, zlib.DEFLATED, 31)
    return packer.compress(data) + packer.flush()


def damaged(data):
    out = bytearray(data)
    out[len(out) // 2] ^= 0x10
    return bytes(out)


# 300 MiB of zeros: more than a response may be.  Made once, at the first ask.
bombs = []
bomb_lock = threading.Lock()


def bomb():
    with bomb_lock:
        if not bombs:
            bombs.append(brotli.compress(bytes(300 << 20), quality=1))
        return bombs[0]


# The page of the whole run but T2: each row prints what came of it.
PAGE = """<!DOCTYPE html><meta charset=utf-8><body><script>
var OTHER = 'http://127.0.0.1:%OTHER%';
async function hex(buffer) {
  var digest = await crypto.subtle.digest('SHA-256', buffer);
  return Array.from(new Uint8Array(digest), function (b) { return b.toString(16).padStart(2, '0'); }).join('');
}
async function whole(url, options) {
  var r = await fetch(url, options);
  var buffer = await r.arrayBuffer();
  return buffer.byteLength + ' ' + await hex(buffer);
}
async function row(name, what) {
  try {
    console.log(name + ' ' + await what());
  } catch (e) {
    console.log(name + ' threw ' + e.name);
  }
}
async function methods(row_name, url) {
  for (var m of ['text', 'arrayBuffer', 'blob', 'json']) {
    var r = null;
    try {
      r = await fetch(url + '&m=' + m);
      console.log(row_name + ' status ' + r.status);
      await r[m]();
      console.log(row_name + ' ' + m + ' read');
    } catch (e) {
      console.log(row_name + ' ' + m + (r ? ' ' : ' fetch ') + e.name);
    }
  }
}
async function reader(url, full) {
  var r = await fetch(url);
  var from = r.body.getReader();
  var decoder = new TextDecoder();
  var text = '';
  for (;;) {
    var piece = await from.read();
    if (piece.done) break;
    text += decoder.decode(piece.value, { stream: true });
  }
  return text === full ? 'whole' : text.length > 0 && full.startsWith(text) ? 'start' : 'other';
}
(async function () {
  for (var c of ['plain', 'gzip', 'br'])
    await row('T1 ' + c, function () { return whole('/text?c=' + c); });
  await row('T3', function () { return whole('/bytes?c=br'); });
  await methods('T4', '/bad?c=br');
  var full = await (await fetch('/text?c=plain')).text();
  await row('T5', async function () {
    var r = await fetch('/damaged?c=br');
    return (await r.text()) === full ? 'same' : 'other';
  });
  for (var c of ['gzip', 'br']) {
    await row('T6 ' + c, async function () {
      var t = await (await fetch('/cut?c=' + c)).text();
      return 'prefix ' + (t.length > 0 && t.length < full.length && full.startsWith(t));
    });
    await row('T7 ' + c, function () { return reader('/cutslow?c=' + c, full); });
  }
  await row('T7 whole', function () { return reader('/slow?c=br', full); });
  await row('T7 bad', function () { return reader('/bad?c=br&m=stream', full); });
  await row('T8', function () { return whole('/bomb?c=br'); });
  await row('T8 after', function () { return whole('/text?c=br'); });
  await row('T9', function () { return whole('/offer?c=br'); });
  await row('T9 range', function () { return whole('/range?c=plain', { headers: { Range: 'bytes=0-9' } }); });
  await row('T9 first', function () { return whole('/cached?c=br'); });
  await row('T9 cached', function () { return whole('/cached?c=br', { cache: 'force-cache' }); });
  await row('T11', async function () { return '[' + await (await fetch('/empty?c=br')).text() + ']'; });
  await row('T12', async function () {
    var r = await fetch(OTHER + '/cors?c=br');
    var coding = r.headers.get('content-encoding');
    var buffer = await r.arrayBuffer();
    return coding + ' ' + await hex(buffer);
  });
  console.log('END');
})();
</script>"""

# T2's page, in two parts: the first script asks the server for a mark while the server holds the second back.
FIRST = ("<!DOCTYPE html><meta charset=utf-8><body><!--" + "x" * 2048 + "-->"
         "<p>first</p><script>console.log('T2 first'); fetch('/mark?c=%CODING%');</script><p>more</p>")
SECOND = "<p>second</p><script>console.log('T2 second');</script>"


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def head(self, coding, length, extra=()):
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8" if self.path.startswith(("/page", "/t2")) else "text/plain")
        if coding in ("br", "gzip"):
            self.send_header("Content-Encoding", coding)
        if length is None:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(length))
        for name, value in extra:
            self.send_header(name, value)
        if not any(name == "Cache-Control" for name, _ in extra):
            self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.flush()

    def reply(self, coding, body, extra=()):
        self.head(coding, len(body), extra)
        self.wfile.write(body)

    def late(self, coding, body):
        """The head, then the body a moment later, so that the head is handed over on its own."""
        self.head(coding, len(body))
        time.sleep(0.2)
        self.wfile.write(body)

    def chunk(self, data):
        self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
        self.wfile.flush()

    def two_parts(self, coding):
        first = FIRST.replace("%CODING%", coding).encode()
        second = SECOND.encode()
        if coding == "br":
            packer = brotli.Compressor(quality=5)
            one = packer.process(first) + packer.flush()
            two = packer.process(second) + packer.finish()
        else:
            packer = zlib.compressobj(6, zlib.DEFLATED, 31)
            one = packer.compress(first) + packer.flush(zlib.Z_SYNC_FLUSH)
            two = packer.compress(second) + packer.flush()
        self.head(coding, None)
        times["first", coding] = time.monotonic()
        self.chunk(one)
        time.sleep(1.5)
        times["second", coding] = time.monotonic()
        self.chunk(two)
        self.chunk(b"")

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(address.query)
        coding = query.get("c", [""])[0]
        path = address.path
        requests.append((path, coding, self.headers.get("Accept-Encoding"), self.headers.get("Range")))
        packed = {"plain": lambda data: data, "gzip": gzipped, "br": lambda data: brotli.compress(data, quality=5),
                  "": lambda data: data}[coding]
        if path == "/page.html":
            self.reply("", PAGE.replace("%OTHER%", str(second_server.server_port)).encode())
        elif path == "/t2.html":
            self.two_parts(coding)
        elif path == "/mark":
            times["mark", coding] = time.monotonic()
            self.reply("", b"ok")
        elif path == "/text":
            self.reply(coding, packed(TEXT))
        elif path == "/bytes":
            body = packed(SMALL)
            self.head(coding, None)
            for index in range(len(body)):
                self.chunk(body[index:index + 1])
            self.chunk(b"")
        elif path == "/bad":
            self.late(coding, b"bad br body")
        elif path == "/damaged":
            self.late(coding, damaged(PACKED))
        elif path == "/cut":
            body = packed(TEXT)
            self.late(coding, body[:len(body) // 2])
        elif path in ("/cutslow", "/slow"):
            body = packed(TEXT)
            if path == "/cutslow":
                body = body[:len(body) // 2]
            self.head(coding, len(body))
            self.wfile.write(body[:len(body) // 2])
            self.wfile.flush()
            time.sleep(0.7)
            self.wfile.write(body[len(body) // 2:])
        elif path == "/bomb":
            body = bomb()
            self.late(coding, body)
        elif path == "/offer":
            self.reply(coding, packed(SMALL))
        elif path == "/range":
            self.reply("", SMALL)
        elif path == "/cached":
            self.reply(coding, packed(CACHED), [("Cache-Control", "max-age=60")])
        elif path == "/empty":
            self.reply(coding, b"")
        elif path == "/save":
            body = packed(TEXT)
            if query.get("k", [""])[0] == "cut":
                body = body[:len(body) // 2]
            self.head(coding, len(body), [("Content-Disposition", "attachment; filename=text.bin")])
            self.wfile.write(body[:len(body) // 2])
            self.wfile.flush()
            time.sleep(0.5)
            self.wfile.write(body[len(body) // 2:])
        elif path == "/cors":
            self.reply(coding, packed(TEXT), [("Access-Control-Allow-Origin", "*")])
        else:
            self.send_error(404)


def check(ok, what):
    global failures
    if not ok:
        print("FAIL " + what)
        failures += 1
    else:
        print("ok   " + what)


def run(url):
    command = [browser, "--run", "--threads", "--settle-ms=30000", "--width=800", "--height=600", url]
    try:
        done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=180)
    except subprocess.TimeoutExpired:
        check(False, "the browser ends on " + url)
        return []
    if done.returncode != 0:
        check(False, "exit %d on %s: %s" % (done.returncode, url, done.stderr[-600:]))
    return [line for line in done.stdout.splitlines() if not line.startswith("ZRUN ")]


first_server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second_server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first_server, second_server):
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()
base = "http://127.0.0.1:%d" % first_server.server_port

# T2: the page itself in two parts.
for coding in ("gzip", "br"):
    got = run(base + "/t2.html?c=" + coding)
    mark = times.get(("mark", coding))
    early = mark is not None and mark < times.get(("second", coding), 0)
    after = "no mark" if mark is None else "mark %d ms after the first part, second part at %d ms" % (
        (mark - times["first", coding]) * 1000, (times["second", coding] - times["first", coding]) * 1000)
    check(early and "T2 first" in got and "T2 second" in got, "T2 %s: the first part's script runs before the second (%s)" % (coding, after))

got = run(base + "/page.html")


def has(line, what=None):
    check(line in got, what or line)


def rows(prefix):
    return [line for line in got if line.startswith(prefix + " ")]


for coding in ("plain", "gzip", "br"):
    has("T1 %s %d %s" % (coding, len(TEXT), HEX), "T1 %s: the length and the digest" % coding)
has("T3 %d %s" % (len(SMALL), SMALL_HEX), "T3: a byte at a time")
for method in ("text", "arrayBuffer", "blob", "json"):
    has("T4 %s TypeError" % method, "T4: %s() of a body that is no brotli is a TypeError" % method)
check(rows("T4").count("T4 status 200") == 4, "T4: fetch resolves with 200")
t5 = rows("T5")
check(t5 in (["T5 threw TypeError"], ["T5 other"]), "T5: a changed byte gives an error or other bytes (%s)" % t5)
for coding in ("gzip", "br"):
    has("T6 %s prefix true" % coding, "T6 %s: a cut body gives its start" % coding)
    has("T7 %s start" % coding, "T7 %s: a cut body read as a stream gives its start" % coding)
has("T7 whole whole", "T7: a whole body read as a stream ends")
has("T7 bad threw TypeError", "T7: a body that is no brotli read as a stream is a TypeError")
has("T8 threw TypeError", "T8: a body of 300 MiB fails")
has("T8 after %d %s" % (len(TEXT), HEX), "T8: the next request succeeds")
has("T9 %d %s" % (len(SMALL), SMALL_HEX), "T9: the offered request's body")
has("T9 range %d %s" % (len(SMALL), SMALL_HEX), "T9: the ranged request's body")
for name in ("first", "cached"):
    has("T9 %s %d %s" % (name, len(CACHED), hashlib.sha256(CACHED).hexdigest()), "T9: the %s body" % name)
has("T11 []", "T11: an empty body")
has("T12 null %s" % HEX, "T12: another origin's body, its coding not shown")
has("END", "the page ran to its end")
if failures:
    print("\n".join("    " + line for line in got))


def sent(path):
    return [(encoding, ranged) for where, _, encoding, ranged in requests if where == path]


check(sent("/offer") == [("gzip, deflate, br", None)], "T9: 127.0.0.1 is offered gzip, deflate, br (%s)" % sent("/offer"))
check(sent("/range") == [("identity", "bytes=0-9")], "T9: a range is asked as identity (%s)" % sent("/range"))
check(len(sent("/cached")) == 1, "T9: the cached body is not asked for again (%d requests)" % len(sent("/cached")))

# A download: the response goes on as a stream, decoded as it comes; one whose body is cut leaves no file.
for coding in ("gzip", "br"):
    for kind in ("whole", "cut"):
        folder = tempfile.mkdtemp(prefix="save-%s-%s." % (coding, kind), dir=work)
        url = "%s/save?c=%s&k=%s" % (base, coding, kind)
        command = [browser, "--run", "--threads", "--settle-ms=2000", "--downloads=" + folder, url]
        done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
        found = {entry: open(os.path.join(folder, entry), "rb").read() for entry in os.listdir(folder)}
        sizes = {entry: len(data) for entry, data in found.items()}
        if kind == "whole":
            check(found == {"text.bin": TEXT}, "download %s: the file is the decoded body %s" % (coding, sizes))
        else:
            check(found == {} and "DOWNLOAD state=failed" in done.stdout, "download %s: a cut body leaves no file %s %s" % (coding, sizes, done.stdout[-300:].replace("\n", " / ")))

first_server.shutdown()
second_server.shutdown()
sys.exit(1 if failures else 0)
PY

# The Accept-Encoding by URL and the decoder, with the sanitizers on the files that read the bodies.
out=$work/unit
library=$build/lib/libbrowser.so
mkdir -p "$out"
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra $heap_flags -I. -Iapps/keiland/include -I$build/include -Iuserland/desktop/libbrowser"
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
objects=
libraries=
built=1
for word in $link; do
	case $word in
	*.o)
		source=
		case $word in
		*/libbrowser/net/http.o) source=userland/desktop/libbrowser/net/http.c ;;
		*/libbrowser/net/coding.o) source=userland/desktop/libbrowser/net/coding.c ;;
		*/libbrowser/base/buffer.o) source=userland/desktop/libbrowser/base/buffer.c ;;
		esac
		if [ -n "$source" ]; then
			word="$out/$(basename "$source" .c).o"
			# shellcheck disable=SC2086
			${CC:-cc} $flags $sanitize -Wno-format-truncation -c "$source" -o "$word" || built=0
		fi
		objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done
# shellcheck disable=SC2086
if [ -n "$link" ] && [ "$built" = 1 ] &&
    ${CC:-cc} $flags -Werror $sanitize tests/browser-content-coding-host-test.c $objects $libraries -o "$out/test"; then
	"$python" -I - "$out" <<'PY' || fail=1
import brotli, random, sys
random.seed(11)
plain = bytes(random.choice(b"abcdefgh \n") for _ in range(200000)) + bytes(100000)
with open(sys.argv[1] + "/plain", "wb") as f:
    f.write(plain)
with open(sys.argv[1] + "/coded.br", "wb") as f:
    f.write(brotli.compress(plain, quality=9))
PY
	timeout 300 "$out/test" offers || fail=1
	timeout 300 "$out/test" decoder "$out/plain" "$out/coded.br" || fail=1
else
	echo "FAIL the unit checks do not build"
	fail=1
fi

if [ "$fail" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
