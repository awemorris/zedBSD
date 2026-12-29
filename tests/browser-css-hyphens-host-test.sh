#!/bin/sh
# Checks CSS hyphens: none does not break a word at a soft hyphen (U+00AD),
# manual (the initial value) and auto do; inheritance, anonymous boxes, the
# min-content width, the computed value and CSS.supports; and that a soft
# hyphen held whole draws no hyphen.
# Last line: browser-css-hyphens-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-hyphens-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-hyphens-host-test
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-hyphens.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# A monospace character is 12.04px at 20px, and the hyphen as wide: 80px takes six.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>css-hyphens</title>
<style>
body{margin:0;font-size:20px;line-height:20px;font-family:monospace}
.b{width:80px}
.m{width:min-content}
</style>
<div id="unset" class="b">aaaa&shy;bbbb</div>
<div id="manual" class="b" style="hyphens:manual">aaaa&shy;bbbb</div>
<div id="auto" class="b" style="hyphens:auto">aaaa&shy;bbbb</div>
<div id="none" class="b" style="hyphens:none"><span id="none-text">aaaa&shy;bbbb</span></div>
<div id="anywhere" class="b" style="hyphens:none;overflow-wrap:anywhere"><span id="anywhere-text">aaaa&shy;bbbb</span></div>
<div id="space" class="b" style="hyphens:none">aa&shy;aa bbbb</div>
<div id="child-manual" class="b" style="hyphens:none"><span style="hyphens:manual">aaaa&shy;bbbb</span></div>
<div id="child-inherits" class="b" style="hyphens:none"><span>aaaa&shy;bbbb</span></div>
<div id="min-manual" class="m" style="hyphens:manual">aaaa&shy;bbbb</div>
<div id="min-none" class="m" style="hyphens:none">aaaa&shy;bbbb</div>
<div id="anonymous" class="b" style="hyphens:none">aaaa&shy;bbbb<div>x</div></div>
<script>
addEventListener("load", function () {
	var checks = 0, failed = 0;
	function check(label, got, want) {
		var good = typeof want === 'number' && typeof got === 'number' ? Math.abs(got - want) <= 0.5 : got === want;
		checks++;
		if (!good)
			failed++;
		console.log((good ? 'PASS ' : 'FAIL ') + label + ': ' + got + (good ? '' : ', expected ' + want));
	}
	function element(id) { return document.getElementById(id); }
	function lines(id) { return element(id).offsetHeight / 20; }
	check('1 unset', lines('unset'), 2);
	check('1 manual', lines('manual'), 2);
	check('1 auto', lines('auto'), 2);
	check('2 none', lines('none'), 1);
	check('2 none width', element('none-text').getBoundingClientRect().width, 96.3);
	check('3 anywhere', lines('anywhere'), 2);
	check('3 anywhere first line', element('anywhere-text').getClientRects()[0].width, 72.3);
	check('4 space', lines('space'), 2);
	check('5 child manual', lines('child-manual'), 2);
	check('6 child inherits', lines('child-inherits'), 1);
	check('7 min-content manual', element('min-manual').getBoundingClientRect().width, 60.2);
	check('7 min-content none', element('min-none').getBoundingClientRect().width, 96.3);
	['unset manual', 'manual manual', 'auto auto', 'none none'].forEach(function (pair) {
		var words = pair.split(' ');
		check('8 computed ' + words[0], getComputedStyle(element(words[0])).hyphens, words[1]);
	});
	['none', 'manual', 'auto', 'NONE'].forEach(function (value) {
		check('9 supports ' + value, CSS.supports('hyphens', value), true);
	});
	check('9 supports bad', CSS.supports('hyphens', 'bad'), false);
	check('10 supports -webkit-hyphens', CSS.supports('-webkit-hyphens', 'none'), false);
	check('anonymous box', element('anonymous').offsetHeight, 40);
	console.log('DONE ' + checks + ' ' + failed);
});
</script>
PAGE

cat > "$work/server.py" <<'PY'
import http.server, socketserver, sys, os
port_path = os.path.abspath(sys.argv[2])
os.chdir(sys.argv[1])
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
s = socketserver.TCPServer(("127.0.0.1", 0), H)
with open(port_path, "w") as f:
    f.write(str(s.server_address[1]))
s.serve_forever()
PY

srv_pid=""
cleanup() {
	if [ -n "$srv_pid" ]; then
		kill "$srv_pid" 2>/dev/null || true
		wait "$srv_pid" 2>/dev/null || true
	fi
}
trap cleanup EXIT INT TERM

: > "$work/port"
/usr/bin/python3 "$work/server.py" "$work" "$work/port" &
srv_pid=$!
i=0
while [ ! -s "$work/port" ] && [ "$i" -lt 50 ]; do
	i=$((i + 1))
	sleep 0.1
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

failures=0
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
grep -E '(PASS|FAIL) ' "$work/out"
grep -q 'DONE 22 0' "$work/out" || failures=1

# A soft hyphen not broken at draws nothing: the picture is that of the word without it.
draw() {
	printf '%s' '<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff;font:20px/20px monospace}div{width:80px}</style>' "$2" > "$work/$1.html"
	timeout 60 "$browser" --render --width=200 --height=80 --output="$work/$1.ppm" "$work/$1.html" > "$work/$1.log" 2>&1 || failures=1
}
alike() {
	if cmp -s "$work/$2.ppm" "$work/$3.ppm"; then
		echo "PASS $1"
	else
		echo "FAIL $1"
		failures=1
	fi
}
draw none '<div style="hyphens:none">aaaa&shy;bbbb</div>'
draw plain '<div style="hyphens:none">aaaabbbb</div>'
draw any '<div style="hyphens:none;overflow-wrap:anywhere">aaaa&shy;bbbb</div>'
draw any-plain '<div style="hyphens:none;overflow-wrap:anywhere">aaaabbbb</div>'
alike "no hyphen drawn" none plain
alike "no hyphen drawn where a word is cut anywhere" any any-plain

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
