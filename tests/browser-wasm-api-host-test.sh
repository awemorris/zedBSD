#!/bin/sh
# Checks the WebAssembly object of scripts (libbrowser/wasm/api.c and
# api-module.c) on the Linux host: without BROWSER_WASM it is not there; with
# BROWSER_WASM=1 the checks of tests/browser-wasm/api-module.js pass in
# "browser --js", and tests/browser-wasm/api-page.html passes in a window, a
# Worker and a frame, served on 127.0.0.1.  When WPT_JSAPI names the directory
# wasm/jsapi of the web platform tests, the pages of Module, validate and the
# error classes are run too and must pass as many tests as they have.  Last, a
# script makes and lets go of modules of 1 MiB, where four times as many must
# not take much more memory.  The environment's VM_GC_MOVE and VM_GC_BODIES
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

# The checks of the script, one group for each thing decided of the object.
BROWSER_WASM=1 timeout 900 "$browser" --js "$root/tests/browser-wasm/api-module.js" >"$work/module.log" 2>&1
status=$?
passes=$(grep -c '^ok ' "$work/module.log")
fails=$(grep -c '^not ok ' "$work/module.log")
done_lines=$(grep -c '^DONE$' "$work/module.log")
missing=
for group in 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21; do
	grep -q "^ok $group " "$work/module.log" || missing="$missing $group"
done
if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done_lines" -ne 1 ] || [ -n "$missing" ]; then
	fail "api-module.js (status $status, $passes passed, $fails failed, missing:$missing)"
	grep -v '^ok ' "$work/module.log" | head -20
else
	echo "ok: api-module.js ($passes checks)"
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
page shown 11 $?

# The web platform tests, each page made into one script of testharness.js, the
# scripts its META lines name, the page and the lines that report.
if [ -n "${WPT_JSAPI:-}" ] && [ -d "$WPT_JSAPI" ]; then
	wpt=$(cd "$WPT_JSAPI/../.." && pwd)
	for entry in module/constructor:10 module/customSections:9 module/exports:11 module/imports:11 module/toString:2 \
	    constructor/validate:62 constructor/toStringTag:4 error-interfaces-no-symbol-tostringtag:3; do
		page_name=${entry%:*}
		count=${entry#*:}
		source=$WPT_JSAPI/$page_name.any.js
		[ -f "$source" ] || source=$WPT_JSAPI/$page_name.js
		script=$work/wpt-$(echo "$page_name" | tr / -).js
		log=${script%.js}.log
		printf 'var self = globalThis;\n' >"$script"
		cat "$wpt/resources/testharness.js" >>"$script"
		sed -n 's/^\/\/ META: script=//p' "$source" | while read -r path; do
			cat "$wpt$path" >>"$script"
		done
		cat "$source" "$root/tests/browser-wasm/wpt-tail.js" >>"$script"
		BROWSER_WASM=1 timeout 900 "$browser" --js "$script" >"$log" 2>&1
		passes=$(grep -c '^PASS ' "$log")
		fails=$(grep -c '^FAIL ' "$log")
		if [ "$passes" -eq "$count" ] && [ "$fails" -eq 0 ] && grep -q "^DONE $count " "$log"; then
			echo "ok: wpt $page_name ($passes/$count)"
		else
			fail "wpt $page_name ($passes passed, $fails failed, of $count)"
			grep -v '^PASS ' "$log" | head -10
		fi
	done
else
	echo "SKIP wpt"
fi

# Modules of 1 MiB made and let go: the process's peak memory in KiB (nothing when the script did not run to the end).
peak() {
	cat >"$work/churn-$1.js" <<JS
var size = 1 << 20;
var bytes = new Uint8Array(8 + 4 + size);
bytes.set([0, 97, 115, 109, 1, 0, 0, 0, 0, size % 128 + 128, (size >> 7) % 128 + 128, size >> 14]);
for (var i = 0; i < $1; i++)
	new WebAssembly.Module(bytes);
print('DONE');
JS
	BROWSER_WASM=1 "$python" -I -c '
import resource, subprocess, sys
run = subprocess.run(sys.argv[1:], capture_output=True, text=True, timeout=900)
if run.returncode == 0 and run.stdout.strip() == "DONE":
	print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
' "$browser" --js "$work/churn-$1.js"
}
few=$(peak 500)
many=$(peak 2000)
case "$few/$many" in
*[!0-9/]*|/*|*/)
	fail "lifetime (500 modules: $few, 2000 modules: $many)"
	;;
*)
	if [ $((many * 2)) -gt $((few * 3)) ]; then
		fail "lifetime (peak ${few} KiB with 500 modules, ${many} KiB with 2000)"
	else
		echo "ok: lifetime (peak ${few} KiB with 500 modules, ${many} KiB with 2000)"
	fi
	;;
esac

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
