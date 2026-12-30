#!/bin/sh
# Checks the WebAssembly object of scripts (libbrowser/wasm/api.c and the
# other api-*.c) on the Linux host: without BROWSER_WASM it is not there; with
# BROWSER_WASM=1 the checks of tests/browser-wasm/api-module.js,
# api-instance.js and api-async.js pass in "browser --js", and tests/browser-wasm/api-page.html
# passes in a window, a Worker and a frame, served on 127.0.0.1.  When
# WPT_JSAPI names the directory wasm/jsapi of the web platform tests, the
# pages of Module, Instance, validate, compile, instantiate and the error
# classes are run too and
# must pass as many tests as they are known to pass.  Last, scripts make and
# let go of modules of 1 MiB and of instances whose imports hold their exports,
# where several times as many must not take much more memory.  The environment's VM_GC_MOVE and VM_GC_BODIES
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
failures=0

fail() {
	echo "FAIL: $1"
	failures=$((failures + 1))
}

# Without the variable there is no WebAssembly.
printf 'print(typeof WebAssembly, "WebAssembly" in globalThis);\n' >"$work/hidden.js"
got=$(env -u BROWSER_WASM timeout 300 "$browser" --js "$work/hidden.js" 2>&1)
if [ "$got" = "undefined false" ]; then
	echo "ok: hidden"
else
	fail "hidden ($got)"
fi

# The checks of one script: its log, and each group that must have a passing check.
script() {
	file=$1
	shift
	log=$work/${file%.js}.log
	BROWSER_WASM=1 timeout 900 "$browser" --js "$root/tests/browser-wasm/$file" >"$log" 2>&1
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

# The one rejection api-async.js leaves to no handler is told once.
uncaught=$(grep -c '^Uncaught (in promise)' "$work/api-async.log")
if [ "$uncaught" -eq 1 ]; then
	echo "ok: api-async.js uncaught once"
else
	fail "api-async.js uncaught ($uncaught times)"
fi

# The page, served on 127.0.0.1 so that its Worker starts.
cat >"$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages, page = sys.argv[1], sys.argv[2], sys.argv[3]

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
run = subprocess.run([browser, '--run', '--settle-ms=6000', '--threads', url], capture_output=True, text=True, errors='replace', timeout=600)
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

env -u BROWSER_WASM timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" api-page.html >"$work/page-hidden.log" 2>"$work/page-hidden.err"
page hidden 3 $?
BROWSER_WASM=1 timeout 700 "$python" -I "$work/run.py" "$browser" "$root/tests/browser-wasm" api-page.html >"$work/page-shown.log" 2>"$work/page-shown.err"
page shown 14 $?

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
	BROWSER_WASM=1 timeout 900 "$browser" --js "$script" >"$log" 2>&1
}

if [ -n "${WPT_JSAPI:-}" ] && [ -d "$WPT_JSAPI" ]; then
	wpt=$(cd "$WPT_JSAPI/../.." && pwd)

	# The pages that must pass as many tests as they are known to pass.
	for entry in module/constructor:10:10 module/customSections:9:9 module/exports:11:11 module/imports:11:11 \
	    module/toString:2:2 constructor/validate:62:62 constructor/toStringTag:4:4 \
	    error-interfaces-no-symbol-tostringtag:3:3 instance/exports:4:4 instance/toString:2:2 \
	    instance/constructor:19:29 instance/constructor-caching:1:1 prototypes:2:5 \
	    constructor/compile:9:9 constructor/multi-value:3:3 constructor/instantiate:37:57; do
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

	# The pages that wait for the Memory, Table and Global classes: they must
	# pass at least as many tests as they do without them.  A page that stops
	# at its first use of one of those classes reports none.
	for entry in instance/constructor-bad-imports:0 constructor/instantiate-bad-imports:0 interface:0 \
	    memory/constructor:16 memory/grow:0 memory/buffer:0 memory/toString:0 \
	    table/constructor:20 table/get-set:0 table/grow:0 table/length:0 table/toString:0 \
	    global/constructor:13 global/toString:0 global/value-get-set:0 global/valueOf:0; do
		page_name=${entry%%:*}
		count=${entry#*:}
		wpt_run "$page_name"
		passes=$(grep -c '^PASS ' "$log")
		if [ "$passes" -ge "$count" ]; then
			echo "ok: wpt $page_name ($passes passed, at least $count)"
		else
			fail "wpt $page_name ($passes passed, at least $count expected)"
		fi
	done
else
	echo "SKIP wpt"
fi

# The process's peak memory in KiB while a script runs (nothing when it did not run to the end).
measure() {
	BROWSER_WASM=1 "$python" -I -c '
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

lifetime "modules (500, 2000)" "$(modules_peak 500)" "$(modules_peak 2000)"
lifetime "instances (1000, 5000)" "$(instances_peak 1000)" "$(instances_peak 5000)"

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
