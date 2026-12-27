#!/bin/sh
# Checks that offsetTop and offsetLeft remain invariant when ancestor overflow
# containers are scrolled (static, positioned, nested, skipped by abspos, fixed
# inside transform, inline, zoom, RTL, vertical-rl, document scroll, and null
# offsetParent), while offsetWidth, offsetHeight, clientTop, and
# getBoundingClientRect keep their expected values.
# Last line: browser-offset-scrolled-ancestor-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offset-scrolled-ancestor-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-offset-scrolled-ancestor.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-offset-scrolled-ancestor-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>offset-scrolled-ancestor</title>
<style>
body { margin: 0; font: 16px/20px sans-serif; }
.sc { width: 150px; height: 150px; overflow: auto; border: 5px solid #000; padding: 10px; box-sizing: border-box; }
.big { width: 600px; height: 600px; }
.rel { position: relative; }
.k { width: 40px; height: 30px; margin-left: 30px; margin-top: 50px; }
</style>
<div id="s1" class="sc"><div class="big"><div id="k1" class="k"></div></div></div>
<div id="s2" class="sc rel"><div class="big"><div id="k2" class="k"></div></div></div>
<div id="s3a_out" class="sc"><div class="big">
  <div id="s3a_mid" class="rel" style="padding:10px">
    <div id="s3a_in" class="sc"><div class="big"><div id="k3a" class="k"></div></div></div>
  </div>
</div></div>
<div id="s3b_out" class="sc"><div class="big">
  <div id="s3b_in" class="sc"><div class="big"><div id="k3b" class="k"></div></div></div>
</div></div>
<div id="p4" class="rel" style="width:200px;height:200px">
  <div id="s4" class="sc"><div class="big">
    <div id="k4" style="position:absolute;left:40px;top:60px;width:20px;height:20px"></div>
  </div></div>
</div>
<div id="s5a" class="sc"><div class="big">
  <div id="k5a" style="position:fixed;left:25px;top:35px;width:20px;height:20px"></div>
</div></div>
<div id="s5b" class="sc" style="transform:translateX(0px)"><div class="big">
  <div id="k5b" style="position:fixed;left:25px;top:35px;width:20px;height:20px"></div>
</div></div>
<div id="s5c" class="sc"><div class="big">
  <div id="t5c" style="transform:translateX(0px);padding-top:10px;padding-left:10px">
    <div id="k5c" style="position:fixed;left:25px;top:35px;width:20px;height:20px"></div>
  </div>
</div></div>
<div id="s7a" class="sc rel"><div class="big" style="padding-top:40px;padding-left:20px">
  <span id="k7a">hello</span>
</div></div>
<div id="s7b" class="sc rel" style="zoom:2"><div class="big"><div id="k7b" class="k"></div></div></div>
<div id="s7c" class="sc rel" dir="rtl"><div class="big"><div id="k7c" class="k"></div></div></div>
<div id="s7d" class="sc rel" style="writing-mode:vertical-rl"><div class="big"><div id="k7d" class="k"></div></div></div>
<div id="k8" class="k"></div>
<div id="s9" class="sc"><div class="big">
  <div id="k9_none" style="display:none;margin-top:50px"></div>
  <div id="k9_fixed" style="position:fixed;left:15px;top:25px;width:10px;height:10px"></div>
</div></div>
<div style="height:1500px;width:1500px"></div>
<script>
function snap(id) {
	var e = document.getElementById(id);
	var r = e.getBoundingClientRect();
	return [e.offsetTop, e.offsetLeft, e.offsetWidth, e.offsetHeight, e.clientTop, Math.round(r.top), Math.round(r.left)];
}
addEventListener("load", function () {
	var exact = {
		k1: [65, 45], k2: [60, 40], k3a: [75, 55], k3b: [530, 60],
		k4: [60, 40], k5a: [35, 25], k5b: [35, 25], k5c: [35, 25],
		k7b: [60, 40], k7c: [60, 90], k9_fixed: [25, 15], k9_none: [0, 0]
	};
	var all = ["k1","k2","k3a","k3b","k4","k5a","k5b","k5c","k7a","k7b","k7c","k7d","k8","k9_fixed","k9_none"];
	var before = {};
	var i, id, s;
	for (i = 0; i < all.length; i++) before[all[i]] = snap(all[i]);
	["s1","s2","s3a_out","s3a_in","s3b_out","s3b_in","s4","s5a","s5b","s5c","s7a","s7b","s9"].forEach(function (sid) {
		s = document.getElementById(sid);
		s.scrollTop = 100;
		s.scrollLeft = 80;
	});
	s = document.getElementById("s7c"); s.scrollTop = 100; s.scrollLeft = -80;
	s = document.getElementById("s7d"); s.scrollTop = 100; s.scrollLeft = -80;
	window.scrollTo(60, 120);
	var errs = [];
	for (i = 0; i < all.length; i++) {
		id = all[i];
		var b = before[id], a = snap(id);
		if (a[0] !== b[0] || a[1] !== b[1])
			errs.push(id + ":changed:" + b[0] + "," + b[1] + "->" + a[0] + "," + a[1]);
		if (a[2] !== b[2] || a[3] !== b[3] || a[4] !== b[4])
			errs.push(id + ":size");
		if (exact[id] && (a[0] !== exact[id][0] || a[1] !== exact[id][1]))
			errs.push(id + ":exact:" + a[0] + "," + a[1] + "!=" + exact[id][0] + "," + exact[id][1]);
	}
	if (snap("k1")[5] !== before.k1[5] - 220 || snap("k1")[6] !== before.k1[6] - 140)
		errs.push("k1:rect");
	console.log("OFFTEST " + (errs.length === 0 ? "OK" : errs.join(" ")));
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

/usr/bin/python3 "$work/server.py" "$work" "$work/port" &
srv_pid=$!
i=0
while [ ! -s "$work/port" ] && [ "$i" -lt 50 ]; do
	i=$((i + 1))
	sleep 0.1
done
[ -s "$work/port" ] || { echo "browser-offset-scrolled-ancestor-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

timeout 60 "$browser" --run --settle-ms=400 --width=400 --height=400 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
grep -o 'OFFTEST .*' "$work/out" > "$work/actual"
printf 'OFFTEST OK\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-offset-scrolled-ancestor-host-test: PASS"
	exit 0
fi
echo "browser-offset-scrolled-ancestor-host-test: FAIL"
exit 1
