#!/bin/sh
# Checks the WebAssembly object of scripts (libbrowser/wasm/api.c and the
# other api-*.c) on the Linux host: with BROWSER_WASM=0 it is not
# there; without it the checks of tests/browser-wasm/api-module.js,
# api-instance.js, api-async.js, api-memory.js, api-table.js, api-global.js,
# api-tag.js, api-exception.js, api-exception-old.js (the instructions try, catch, catch_all, throw, rethrow
# and delegate), api-exception-new.js (exnref, try_table and throw_ref) and api-tail.js (return_call and
# return_call_indirect) pass in "browser --js", and
# tests/browser-wasm/api-page.html passes in a window, a Worker and two
# frames, served on 127.0.0.1.  tests/browser-wasm/clone.js
# checks a Module's structured clone, whose memory is weighed last as well.  tests/browser-wasm/later.js
# checks the compiling of a module away from the page's thread, and
# tests/browser-wasm/later-end.js ends what waits for it (frames, Workers and
# pages that go, WASM_LEAVE_ROUNDS of the last).  When WPT_JSAPI names the
# directory wasm/jsapi of the web platform tests, the pages of Module, Instance,
# Table, Memory, Global, Tag, Exception, validate, compile, instantiate and the
# error classes are run too and must pass as many tests as they are known to pass.  When clang has the wasm32
# target, SHA-256 written in C is built for it, instantiated with the script's
# functions and compared with the same C built for the host.  Last, scripts make and
# let go of modules of 1 MiB, of instances whose imports hold their exports, of
# memories of 1 MiB and of tables of a million items, and run loops of try
# blocks with and without throws, where several times as many must not take
# much more memory.  The environment's VM_GC_MOVE and VM_GC_BODIES
# are passed on to every run.  The files in WORK_DIR are written over, and none
# is removed.
# Last line: browser-wasm-api-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-wasm-api-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-${TMPDIR:-$root/build/tmp}/browser-wasm-api}
name=browser-wasm-api-host-test
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
unset BROWSER_WASM
failures=0

fail() {
	echo "FAIL: $1"
	failures=$((failures + 1))
}

# There is no WebAssembly with 0, and there is without the variable.
printf 'print(typeof WebAssembly, "WebAssembly" in globalThis);\n' >"$work/hidden.js"
got=$(BROWSER_WASM=0 timeout 300 "$browser" --js "$work/hidden.js" 2>&1)
if [ "$got" = "undefined false" ]; then
	echo "ok: hidden"
else
	fail "hidden ($got)"
fi
got=$(timeout 300 "$browser" --js "$work/hidden.js" 2>&1)
if [ "$got" = "object true" ]; then
	echo "ok: shown by default"
else
	fail "shown by default ($got)"
fi

# The checks of one script: its log, and each group that must have a passing check.
script() {
	file=$1
	shift
	log=$work/${file%.js}.log
	timeout 900 "$browser" --js "$root/tests/browser-wasm/$file" >"$log" 2>&1
	status=$?
	passes=$(grep -c '^ok ' "$log")
	fails=$(grep -c '^not ok ' "$log")
	done_lines=$(grep -c '^DONE$' "$log")
	missing=
	for group in "$@"; do
		grep -q "^ok $group " "$log" || missing="$missing $group"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done_lines" -ne 1 ] || [ -n "$missing" ]; then
		fail "$file (status $status, $passes passed, $fails failed, missing:$missing)"
		grep -v '^ok ' "$log" | head -20
	else
		echo "ok: $file ($passes checks)"
	fi
}

# One group for each thing decided of the object, the Instance and the conversions.
script api-module.js 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21
script api-instance.js 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 i32 i64 f32 f64 ext func reentry trap recursion
script api-async.js 10 11 12 13 14 15 16 17 18 19
script api-memory.js 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 share stale convert outlive many
script api-table.js 1 2 3 4 5 6 7 8 9 10 11 12 13 call share during reenter keep subclass
script api-global.js 14 15 16 17 18 19 20 21 22 23 24 25 share during reenter keep subclass
script api-tag.js 1 2 3 4 5 6 7
script api-exception.js 1 2 3 4 5 6 7 8 9
script api-exception-old.js 1 2 3 4 5 6 7 8 9 10 11 13 j s v l n d t w r
script api-exception-new.js types null catch order label value mix border object import share gc
script api-tail.js loop share value import try outer error stack

# The memory of 2 GiB is checked unless the machine refuses it.
if grep -q '^SKIP large' "$work/api-memory.log"; then
	echo "SKIP large memory"
elif grep -q '^ok large ' "$work/api-memory.log"; then
	echo "ok: large memory"
else
	fail "api-memory.js large"
fi

# The one rejection api-async.js leaves to no handler is told once.
uncaught=$(grep -c '^Uncaught (in promise)' "$work/api-async.log")
if [ "$uncaught" -eq 1 ]; then
	echo "ok: api-async.js uncaught once"
else
	fail "api-async.js uncaught ($uncaught times)"
fi

# The page, served on 127.0.0.1 so that its Worker starts.  The settle limit is far above what the page takes, which
# with the collector moving things at every chance is tens of seconds.
cat >"$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages, page, more = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
threading.Thread(target=server.serve_forever, daemon=True).start()
url = 'http://127.0.0.1:%d/%s' % (server.server_address[1], page)
run = subprocess.run([browser, '--run', '--settle-ms=60000', '--threads'] + more + [url], capture_output=True, text=True, errors='replace', timeout=600)
sys.stdout.write(run.stdout)
sys.stderr.write(run.stderr)
sys.exit(run.returncode)
PY

# Judges a run of the page: the group whose checks must be there, and how many.
page() {
	group=$1
	count=$2
	status=$3
	log=$work/page-$group.log
	fails=$(grep -c '^WASMAPI FAIL ' "$log")
	passes=$(grep -c "^WASMAPI PASS $group " "$log")
	done_lines=$(grep -c '^WASMAPI DONE' "$log")
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$passes" -ne "$count" ] || [ "$done_lines" -ne 1 ]; then
		fail "api-page.html $group (status $status, $passes passed, $fails failed, done $done_lines)"
		grep '^WASMAPI FAIL ' "$log" | head -20
	else
		echo "ok: api-page.html $group ($passes checks)"
	fi
}

BROWSER_WASM=0 timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" api-page.html >"$work/page-hidden.log" 2>"$work/page-hidden.err"
page hidden 4 $?
timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" api-page.html >"$work/page-shown.log" 2>"$work/page-shown.err"
page shown 77 $?

# Judges a run of a page of later.js or later-end.js: its log, the prefix of its lines, the status of the run and the
# number of checks that must pass.
later() {
	log=$1
	prefix=$2
	status=$3
	count=$4
	fails=$(grep -c "^$prefix FAIL " "$log")
	passes=$(grep -c "^$prefix PASS " "$log")
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$passes" -ne "$count" ] || ! grep -q "^$prefix DONE" "$log"; then
		fail "$(basename "$log" .log) (status $status, $passes of $count passed, $fails failed)"
		grep "^$prefix FAIL " "$log" | head -20
	else
		echo "ok: $(basename "$log" .log) ($passes checks)"
		grep "^$prefix NOTE " "$log"
	fi
}

# The compiling of a module away from the thread of the page, in a window and in a Worker (later.js): 22 checks of
# the window, 18 of the Worker.
timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" later-page.html >"$work/later.log" 2>"$work/later.err"
status=$?
later "$work/later.log" WASMLATER "$status" 40

# What waits for a module that compiles is ended again and again (later-end.js): a frame removed, a Worker ended by
# its owner and by itself, and the page leaving for another address.  The rounds of frames take close to a minute when
# the collector moves things on a loaded machine, past the longest settle limit there is (60 s): shown again at the
# scale it has (--rescale=1), the page settles until twice that limit.
for way in frame:3 terminate:1 close:1; do
	more=
	[ "${way%:*}" = frame ] && more=--rescale=1
	timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" "later-end.html?${way%:*}" $more \
	    >"$work/later-${way%:*}.log" 2>"$work/later-${way%:*}.err"
	status=$?
	later "$work/later-${way%:*}.log" WASMEND "$status" "${way#*:}"
done
rounds=0
failed=0
while [ "$rounds" -lt "${WASM_LEAVE_ROUNDS:-50}" ]; do
	timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" "later-end.html?navigate" \
	    >"$work/later-navigate.log" 2>"$work/later-navigate.err"
	status=$?
	grep -q '^WASMEND DONE' "$work/later-navigate.log" || status=1
	grep -q '^WASMEND FAIL' "$work/later-navigate.log" && status=1
	if [ "$status" -ne 0 ]; then
		failed=1
		fail "later-navigate round $rounds (status $status)"
		break
	fi
	rounds=$((rounds + 1))
done
[ "$failed" -eq 0 ] && echo "ok: later-navigate ($rounds runs)"

# A Module in structured clones (clone.js): copies, what storage refuses, Workers, ports and frames, 24 checks.
timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" clone-page.html >"$work/clone.log" 2>"$work/clone.err"
status=$?
later "$work/clone.log" WASMCLONE "$status" 24

# The web platform tests, each page made into one script of testharness.js, the
# scripts its META lines name, the page and the lines that report.  wpt_run
# leaves the script's log in $log.
wpt_run() {
	source=$WPT_JSAPI/$1.any.js
	[ -f "$source" ] || source=$WPT_JSAPI/$1.js
	script=$work/wpt-$(echo "$1" | tr / -).js
	log=${script%.js}.log
	printf 'var self = globalThis;\n' >"$script"
	cat "$wpt/resources/testharness.js" >>"$script"
	sed -n 's/^\/\/ META: script=//p' "$source" | while read -r path; do
		case $path in
		/*) cat "$wpt$path" >>"$script" ;;
		*) cat "$(dirname "$source")/$path" >>"$script" ;;
		esac
	done
	cat "$source" "$root/tests/browser-wasm/wpt-tail.js" >>"$script"
	timeout 900 "$browser" --js "$script" >"$log" 2>&1
}

if [ -n "${WPT_JSAPI:-}" ] && [ -d "$WPT_JSAPI" ]; then
	wpt=$(cd "$WPT_JSAPI/../.." && pwd)

	# The pages that must pass as many tests as they are known to pass.  One test of Exception's getArg page asks a
	# RangeError for an index that Web IDL (and Chromium) refuse with a TypeError.
	for entry in module/constructor:10:10 module/customSections:9:9 module/exports:11:11 module/imports:11:11 \
	    module/toString:2:2 constructor/validate:62:62 constructor/toStringTag:4:4 \
	    error-interfaces-no-symbol-tostringtag:3:3 instance/exports:4:4 instance/toString:2:2 \
	    instance/constructor:29:29 instance/constructor-caching:1:1 prototypes:5:5 \
	    constructor/compile:9:9 constructor/multi-value:3:3 constructor/instantiate:57:57 \
	    memory/constructor:24:24 memory/grow:18:19 memory/buffer:4:4 memory/toString:2:2 \
	    table/constructor:32:32 table/get-set:32:32 table/grow:18:18 table/length:4:4 table/toString:2:2 \
	    global/constructor:60:60 global/value-get-set:68:68 global/valueOf:2:2 global/toString:2:2 \
	    interface:72:72 instance/constructor-bad-imports:106:106 constructor/instantiate-bad-imports:212:212 \
	    exception/basic.tentative:5:5 exception/constructor.tentative:6:6 exception/getArg.tentative:4:5 \
	    exception/identity.tentative:1:1 exception/is.tentative:3:3 exception/toString.tentative:2:2 \
	    tag/constructor.tentative:6:6 tag/toString.tentative:2:2; do
		page_name=${entry%%:*}
		count=${entry#*:}
		total=${count#*:}
		count=${count%:*}
		wpt_run "$page_name"
		passes=$(grep -c '^PASS ' "$log")
		fails=$(grep -c '^FAIL ' "$log")
		if [ "$passes" -eq "$count" ] && [ "$fails" -eq $((total - count)) ] && grep -q "^DONE $total " "$log"; then
			echo "ok: wpt $page_name ($passes/$total)"
		else
			fail "wpt $page_name ($passes passed, $fails failed; $count of $total expected)"
			grep -v '^PASS ' "$log" | head -10
		fi
	done
else
	echo "SKIP wpt"
fi

# A real program of C, built for wasm32 with a memory of its own and two
# functions of the script's, instantiated with WebAssembly.instantiate, answers
# as the same C built for the host does.
cat >"$work/guest.c" <<'GUEST'
#ifdef HOST
#include <stdio.h>
static int byte_at(int index) { return (index * 7 + 3) & 255; }
static void report(int word) { printf("%d\n", word); }
#else
__attribute__((import_module("env"), import_name("byte_at"))) int byte_at(int index);
__attribute__((import_module("env"), import_name("report"))) void report(int word);
#endif

typedef unsigned int u32;

static unsigned char message[2048];

static u32 rotate(u32 value, int by)
{
	return (value >> by) | (value << (32 - by));
}

/* SHA-256 of n bytes of byte_at, the eight words of the digest given to report. */
void digest(int n)
{
	static const u32 k[64] = {
		0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
		0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
		0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
		0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
		0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
		0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
		0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
		0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
	};
	u32 h[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
	u32 w[64];
	u32 v[8];
	u32 t1;
	u32 t2;
	int blocks;
	int block;
	int i;

	blocks = (n + 9 + 63) / 64;
	for (i = 0; i < 2048; i++)
		message[i] = 0;
	for (i = 0; i < n; i++)
		message[i] = (unsigned char)byte_at(i);
	message[n] = 0x80;
	message[blocks * 64 - 2] = (unsigned char)((n * 8) >> 8);
	message[blocks * 64 - 1] = (unsigned char)(n * 8);

	for (block = 0; block < blocks; block++) {
		for (i = 0; i < 16; i++)
			w[i] = ((u32)message[block * 64 + i * 4] << 24) | ((u32)message[block * 64 + i * 4 + 1] << 16) |
			    ((u32)message[block * 64 + i * 4 + 2] << 8) | (u32)message[block * 64 + i * 4 + 3];
		for (i = 16; i < 64; i++)
			w[i] = w[i - 16] + (rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
			    (rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10));
		for (i = 0; i < 8; i++)
			v[i] = h[i];
		for (i = 0; i < 64; i++) {
			t1 = v[7] + (rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
			t2 = (rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
			v[7] = v[6];
			v[6] = v[5];
			v[5] = v[4];
			v[4] = v[3] + t1;
			v[3] = v[2];
			v[2] = v[1];
			v[1] = v[0];
			v[0] = t1 + t2;
		}
		for (i = 0; i < 8; i++)
			h[i] += v[i];
	}
	for (i = 0; i < 8; i++)
		report((int)h[i]);
}

#ifdef HOST
int main(void)
{
	digest(0);
	digest(55);
	digest(56);
	digest(64);
	digest(1900);
	return 0;
}
#endif
GUEST
if command -v clang >/dev/null 2>&1 &&
    clang --target=wasm32 -O2 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export=digest \
        -o "$work/guest.wasm" "$work/guest.c" 2>"$work/clang.log"; then
	"${CC:-cc}" -std=gnu17 -O2 -DHOST "$work/guest.c" -o "$work/guest" && "$work/guest" >"$work/guest.host" ||
		fail "real C (the host's build)"
	"$python" -I - "$work/guest.wasm" >"$work/guest.js" <<'PY'
import sys
bytes_of = list(open(sys.argv[1], 'rb').read())
print('var bytes = new Uint8Array(%s);' % bytes_of)
print("""var words = [];
var imports = { env: { byte_at: function (index) { return (index * 7 + 3) & 255; }, report: function (word) { words.push(word); } } };
WebAssembly.instantiate(bytes, imports).then(function (pair) {
	var exports = pair.instance.exports;
	if (String(exports.memory) !== '[object WebAssembly.Memory]')
		print('no memory');
	[0, 55, 56, 64, 1900].forEach(function (n) { exports.digest(n); });
	words.forEach(function (word) { print(word); });
}, function (error) { print(error.name + ': ' + error.message); });""")
PY
	timeout 900 "$browser" --js "$work/guest.js" >"$work/guest.log" 2>&1
	if cmp -s "$work/guest.log" "$work/guest.host"; then
		echo "ok: real C ($(wc -l <"$work/guest.host") words of SHA-256 as on the host)"
	else
		fail "real C (answers differ from the host's)"
		head -5 "$work/guest.log"
	fi
else
	echo "SKIP real C (clang has no wasm32 target here)"
fi

# The process's peak memory in KiB while a script runs (nothing when it did not run to the end).
measure() {
	"$python" -I -c '
import resource, subprocess, sys
run = subprocess.run(sys.argv[1:], capture_output=True, text=True, timeout=900)
if run.returncode == 0 and run.stdout.strip() == "DONE":
	print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
' "$browser" --js "$1"
}

# Modules of 1 MiB made and let go.
modules_peak() {
	cat >"$work/churn-modules-$1.js" <<JS
var size = 1 << 20;
var bytes = new Uint8Array(8 + 4 + size);
bytes.set([0, 97, 115, 109, 1, 0, 0, 0, 0, size % 128 + 128, (size >> 7) % 128 + 128, size >> 14]);
for (var i = 0; i < $1; i++)
	new WebAssembly.Module(bytes);
print('DONE');
JS
	measure "$work/churn-modules-$1.js"
}

# Instances with a memory of one page, whose imported function holds their export, made and let go.
instances_peak() {
	cat >"$work/churn-instances-$1.js" <<JS
// A module that imports m.f, has a memory of a page and exports g, which calls m.f, and the memory.
var bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0,
	1, 4, 1, 0x60, 0, 0,
	2, 7, 1, 1, 109, 1, 102, 0, 0,
	3, 2, 1, 0,
	5, 3, 1, 0, 1,
	7, 11, 2, 1, 103, 0, 1, 3, 109, 101, 109, 2, 0,
	10, 6, 1, 4, 0, 0x10, 0, 0x0b]);
var module = new WebAssembly.Module(bytes);
function make() {
	var held;
	var instance = new WebAssembly.Instance(module, { m: { f: function () { return held; } } });
	held = instance.exports.g;
	held();
}
for (var i = 0; i < $1; i++)
	make();
print('DONE');
JS
	measure "$work/churn-instances-$1.js"
}

# Memories of 16 pages, written over through their buffers, made and let go.
memories_peak() {
	cat >"$work/churn-memories-$1.js" <<JS
for (var i = 0; i < $1; i++)
	new Uint8Array(new WebAssembly.Memory({ initial: 16 }).buffer).fill(1);
print('DONE');
JS
	measure "$work/churn-memories-$1.js"
}

# Tables of a million items, made and let go.
tables_peak() {
	cat >"$work/churn-tables-$1.js" <<JS
for (var i = 0; i < $1; i++)
	new WebAssembly.Table({ element: 'externref', initial: 1000000 });
print('DONE');
JS
	measure "$work/churn-tables-$1.js"
}

# A loop in a try block, run $1 times with the mask $2: it throws and catches when the count has no bit of the
# mask, so never with -1 and every time with 0.
tries_peak() {
	cat >"$work/churn-tries-$1-$2.js" <<JS
// A module that has a tag of an i32 and exports g(count, mask).
var bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0,
	1, 10, 2, 0x60, 2, 0x7f, 0x7f, 0, 0x60, 1, 0x7f, 0,
	3, 2, 1, 0,
	13, 3, 1, 0, 1,
	7, 5, 1, 1, 103, 0, 0,
	10, 35, 1, 33, 0, 0x03, 0x40, 0x06, 0x40, 0x20, 0, 0x20, 1, 0x71, 0x45, 0x04, 0x40, 0x20, 0, 0x08, 0, 0x0b,
	0x07, 0, 0x1a, 0x0b, 0x20, 0, 0x41, 1, 0x6b, 0x22, 0, 0x0d, 0, 0x0b, 0x0b]);
new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports.g($1, $2);
print('DONE');
JS
	measure "$work/churn-tries-$1-$2.js"
}

# Fails unless the peak of the larger count is at most half again that of the smaller.
lifetime() {
	what=$1
	few=$2
	many=$3
	case "$few/$many" in
	*[!0-9/]*|/*|*/)
		fail "lifetime of $what (fewer: $few, more: $many)"
		;;
	*)
		if [ $((many * 2)) -gt $((few * 3)) ]; then
			fail "lifetime of $what (peak ${few} KiB with fewer, ${many} KiB with more)"
		else
			echo "ok: lifetime of $what (peak ${few} KiB with fewer, ${many} KiB with more)"
		fi
		;;
	esac
}

# New modules of 1 MiB cloned and posted to a port, and every tenth to a Worker ended at once, by the clone page.
clones_peak() {
	"$python" -I -c '
import resource, subprocess, sys
run = subprocess.run(sys.argv[1:], capture_output=True, text=True, errors="replace", timeout=900)
if run.returncode == 0 and "WASMCLONE PASS churn" in run.stdout:
	print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
' "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" "clone-page.html?churn=$1"
}

lifetime "modules (500, 2000)" "$(modules_peak 500)" "$(modules_peak 2000)"
lifetime "instances (1000, 5000)" "$(instances_peak 1000)" "$(instances_peak 5000)"
lifetime "memories (500, 5000)" "$(memories_peak 500)" "$(memories_peak 5000)"
lifetime "tables (100, 1000)" "$(tables_peak 100)" "$(tables_peak 1000)"
lifetime "tries (100000, 1000000)" "$(tries_peak 100000 -1)" "$(tries_peak 1000000 -1)"
lifetime "throws (10000, 100000)" "$(tries_peak 10000 0)" "$(tries_peak 100000 0)"
lifetime "clones (200, 1000)" "$(clones_peak 200)" "$(clones_peak 1000)"

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
