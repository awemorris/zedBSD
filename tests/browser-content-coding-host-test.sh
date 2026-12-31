#!/bin/sh
# Checks on the Linux host that the browser decodes response bodies in the
# content codings it offers, both as they come and at their end: brotli and
# zstd beside gzip, a page run before its body has all come, damaged, cut and
# very large bodies, zstd's window limit, two frames and checksum, what is
# offered to which server, the cache, another origin and a download.
# Then the decoder itself (net/coding.c), built with AddressSanitizer and
# UndefinedBehaviorSanitizer and linked with the engine's other objects, as
# tests/browser-content-coding-host-test.c says.  Needs the Linux browser
# (make -f apps/browser/linux/Makefile browser), python's brotli module and the
# zstd command (ZSTD=path, /usr/bin/zstd).
# Last line: browser-content-coding-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-coding-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${MIKUSCAPE_LINUX_BUILD:-$root/build/browser-linux}
browser=${BROWSER:-$build/bin/browser}
python=${PYTHON:-/usr/bin/python3}
zstd=${ZSTD:-/usr/bin/zstd}
name=browser-content-coding-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
"$python" -I -c 'import brotli' 2>/dev/null || { echo "$name: FAIL (python has no brotli module)"; exit 1; }
[ -x "$zstd" ] || { echo "$name: FAIL (no zstd command)"; exit 1; }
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

HOME="$work/home" timeout 900 "$python" -I - "$work" "$browser" "$zstd" <<'PY' || fail=1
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

work, browser, ZSTD = sys.argv[1], sys.argv[2], sys.argv[3]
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


def zstd_packed(data, *options):
    """A frame of the zstd command from its standard input, so that the frame does not state the content's size."""
    done = subprocess.run([ZSTD, "-q", "-c", "--check"] + list(options), input=data, capture_output=True, check=True, timeout=300)
    return done.stdout


def damaged(data):
    out = bytearray(data)
    out[len(out) // 2] ^= 0x10
    return bytes(out)


# 20 MB over zstd's largest window of the web (8 MiB, RFC 9659) and at it.  The
# window descriptor (RFC 8878 3.1.1.1.2) is the sixth byte: the window's
# exponent less 10 in its upper five bits.
BIG = (TEXT * 67)[:20000000]
BIG_HEX = hashlib.sha256(BIG).hexdigest()
BIGS = {}
for bits in (23, 24):
    BIGS[bits] = zstd_packed(BIG, "-19", "--long=%d" % bits)
    assert BIGS[bits][5] == (bits - 10) << 3, "the frame's window is not 2^%d" % bits

# Two frames one after the other, a frame with a byte of its checksum (the last
# four bytes) changed, and a frame with bytes behind it that are no frame.
TWO = zstd_packed(SMALL) + zstd_packed(CACHED)
TWO_HEX = hashlib.sha256(SMALL + CACHED).hexdigest()
CHECKSUM = bytearray(zstd_packed(TEXT))
CHECKSUM[-1] ^= 0x01
TRAILING = zstd_packed(TEXT) + b"bad br body"
ODD = {"two": TWO, "checksum": bytes(CHECKSUM), "trailing": TRAILING}

PACKERS = {"plain": lambda data: data, "gzip": gzipped, "br": lambda data: brotli.compress(data, quality=5),
           "zstd": zstd_packed, "": lambda data: data}


# 300 MiB of zeros: more than a response may be.  Made once, at the first ask.
bombs = {}
bomb_lock = threading.Lock()


def bomb(coding):
    with bomb_lock:
        if coding not in bombs:
            zeros = bytes(300 << 20)
            bombs[coding] = zstd_packed(zeros, "-1") if coding == "zstd" else brotli.compress(zeros, quality=1)
        return bombs[coding]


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
  for (var c of ['plain', 'gzip', 'br', 'zstd'])
    await row('T1 ' + c, function () { return whole('/text?c=' + c); });
  var full = await (await fetch('/text?c=plain')).text();
  for (var c of ['br', 'zstd']) {
    await row('T3 ' + c, function () { return whole('/bytes?c=' + c); });
    await methods('T4 ' + c, '/bad?c=' + c);
    await row('T5 ' + c, async function () {
      var r = await fetch('/damaged?c=' + c);
      return (await r.text()) === full ? 'same' : 'other';
    });
  }
  for (var c of ['gzip', 'br', 'zstd']) {
    await row('T6 ' + c, async function () {
      var t = await (await fetch('/cut?c=' + c)).text();
      return 'prefix ' + (t.length > 0 && t.length < full.length && full.startsWith(t));
    });
    await row('T7 ' + c, function () { return reader('/cutslow?c=' + c, full); });
  }
  for (var c of ['br', 'zstd']) {
    await row('T7 whole ' + c, function () { return reader('/slow?c=' + c, full); });
    await row('T7 bad ' + c, function () { return reader('/bad?c=' + c + '&m=stream', full); });
    await row('T8 ' + c, function () { return whole('/bomb?c=' + c); });
    await row('T8 after ' + c, function () { return whole('/text?c=' + c); });
  }
  await row('T9', function () { return whole('/offer?c=br'); });
  await row('T9 range', function () { return whole('/range?c=plain', { headers: { Range: 'bytes=0-9' } }); });
  await row('T9 first', function () { return whole('/cached?c=br'); });
  await row('T9 cached', function () { return whole('/cached?c=br', { cache: 'force-cache' }); });
  for (var c of ['br', 'zstd']) {
    await row('T11 ' + c, async function () { return '[' + await (await fetch('/empty?c=' + c)).text() + ']'; });
    await row('T12 ' + c, async function () {
      var r = await fetch(OTHER + '/cors?c=' + c);
      var coding = r.headers.get('content-encoding');
      var buffer = await r.arrayBuffer();
      return coding + ' ' + await hex(buffer);
    });
  }
  for (var w of [24, 23]) {
    await row('Z window ' + w, async function () {
      var r = await fetch('/big?c=zstd&w=' + w);
      console.log('Z window ' + w + ' status ' + r.status);
      var t = await r.text();
      return t.length + ' ' + await hex(new TextEncoder().encode(t));
    });
  }
  await row('Z3', function () { return whole('/odd?c=zstd&k=two'); });
  for (var k of ['checksum', 'trailing']) {
    await row('Z ' + k, async function () {
      var r = await fetch('/odd?c=zstd&k=' + k);
      console.log('Z ' + k + ' status ' + r.status);
      return (await r.text()).length;
    });
  }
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
        if coding in ("br", "gzip", "zstd"):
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
        elif coding == "zstd":
            # A frame for each part: the command does not flush a part of a frame.
            one = zstd_packed(first)
            two = zstd_packed(second)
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
        packed = PACKERS[coding]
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
            self.late(coding, damaged(packed(TEXT)))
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
            self.late(coding, bomb(coding))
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
        elif path == "/big":
            self.late(coding, BIGS[int(query["w"][0])])
        elif path == "/odd":
            self.late(coding, ODD[query["k"][0]])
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
for coding in ("gzip", "br", "zstd"):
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


for coding in ("plain", "gzip", "br", "zstd"):
    has("T1 %s %d %s" % (coding, len(TEXT), HEX), "T1 %s: the length and the digest" % coding)
for coding in ("br", "zstd"):
    has("T3 %s %d %s" % (coding, len(SMALL), SMALL_HEX), "T3 %s: a byte at a time" % coding)
    for method in ("text", "arrayBuffer", "blob", "json"):
        has("T4 %s %s TypeError" % (coding, method), "T4 %s: %s() of a body that is not in the coding is a TypeError" % (coding, method))
    check(rows("T4 " + coding).count("T4 %s status 200" % coding) == 4, "T4 %s: fetch resolves with 200" % coding)
# brotli has no checksum; a zstd frame of the command has one, so that a changed byte is an error.
t5 = rows("T5 br")
check(t5 in (["T5 br threw TypeError"], ["T5 br other"]), "T5 br: a changed byte gives an error or other bytes (%s)" % t5)
has("T5 zstd threw TypeError", "T5 zstd: a changed byte is an error")
for coding in ("gzip", "br", "zstd"):
    has("T6 %s prefix true" % coding, "T6 %s: a cut body gives its start" % coding)
    has("T7 %s start" % coding, "T7 %s: a cut body read as a stream gives its start" % coding)
for coding in ("br", "zstd"):
    has("T7 whole %s whole" % coding, "T7 %s: a whole body read as a stream ends" % coding)
    has("T7 bad %s threw TypeError" % coding, "T7 %s: a body that is not in the coding read as a stream is a TypeError" % coding)
    has("T8 %s threw TypeError" % coding, "T8 %s: a body of 300 MiB fails" % coding)
    has("T8 after %s %d %s" % (coding, len(TEXT), HEX), "T8 %s: the next request succeeds" % coding)
    has("T11 %s []" % coding, "T11 %s: an empty body" % coding)
    has("T12 %s null %s" % (coding, HEX), "T12 %s: another origin's body, its coding not shown" % coding)
has("T9 %d %s" % (len(SMALL), SMALL_HEX), "T9: the offered request's body")
has("T9 range %d %s" % (len(SMALL), SMALL_HEX), "T9: the ranged request's body")
for name in ("first", "cached"):
    has("T9 %s %d %s" % (name, len(CACHED), hashlib.sha256(CACHED).hexdigest()), "T9: the %s body" % name)
has("Z window 24 status 200", "Z1: a window of 16 MiB resolves")
has("Z window 24 threw TypeError", "Z1: a window of 16 MiB is refused")
has("Z window 23 %d %s" % (len(BIG), BIG_HEX), "Z2: a window of 8 MiB is decoded")
has("Z3 %d %s" % (len(SMALL + CACHED), TWO_HEX), "Z3: two frames make their contents joined")
has("Z checksum status 200", "Z4: a wrong checksum resolves")
has("Z checksum threw TypeError", "Z4: a wrong checksum is an error")
has("Z trailing threw TypeError", "Z6: bytes behind the frame that are no frame are an error")
has("END", "the page ran to its end")
if failures:
    print("\n".join("    " + line for line in got))


def sent(path):
    return [(encoding, ranged) for where, _, encoding, ranged in requests if where == path]


check(sent("/offer") == [("gzip, deflate, br, zstd", None)], "Z5: 127.0.0.1 is offered gzip, deflate, br, zstd (%s)" % sent("/offer"))
check(sent("/range") == [("identity", "bytes=0-9")], "T9: a range is asked as identity (%s)" % sent("/range"))
check(len(sent("/cached")) == 1, "T9: the cached body is not asked for again (%d requests)" % len(sent("/cached")))

# A download: the response goes on as a stream, decoded as it comes; one whose body is cut leaves no file.
for coding in ("gzip", "br", "zstd"):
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
	# even is eight times the decoder's piece of 16384 bytes, so that its stream ends as a piece fills.
	"$python" -I - "$out" <<'PY' || fail=1
import brotli, random, sys
random.seed(11)
plain = bytes(random.choice(b"abcdefgh \n") for _ in range(200000)) + bytes(100000)
with open(sys.argv[1] + "/plain", "wb") as f:
    f.write(plain)
with open(sys.argv[1] + "/even", "wb") as f:
    f.write(plain[:131072])
with open(sys.argv[1] + "/coded.br", "wb") as f:
    f.write(brotli.compress(plain, quality=9))
PY
	"$zstd" -q -f --check -9 -o "$out/coded.zst" "$out/plain" || fail=1
	"$zstd" -q -f --check -o "$out/even.zst" "$out/even" || fail=1
	timeout 300 "$out/test" offers || fail=1
	timeout 300 "$out/test" decoder br "$out/plain" "$out/coded.br" || fail=1
	timeout 300 "$out/test" decoder zstd "$out/plain" "$out/coded.zst" || fail=1
	timeout 300 "$out/test" decoder zstd "$out/even" "$out/even.zst" || fail=1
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
