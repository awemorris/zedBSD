#!/bin/sh
# Checks CSS line-break (auto, loose, normal, strict, anywhere) inheritance and
# line breaking behavior across default, ja, and zh languages.
# Last line: browser-css-line-break-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-line-break-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-css-line-break.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-css-line-break-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>css-line-break</title>
<style>
body{margin:0;font-size:20px;line-height:20px;font-family:sans-serif}
.b{width:24px;white-space:normal}
.n{width:12px;white-space:normal}
</style>
<div id="cj_auto" class="b" style="line-break:auto">あぁ</div>
<div id="cj_strict" class="b" style="line-break:strict"><span>あぁ</span></div>
<div id="pro_strict" class="b" style="line-break:strict">アー</div>
<div id="wave_ja_normal" class="b" lang="ja" style="line-break:normal">あ〜</div>
<div id="wave_ja_strict" class="b" lang="ja" style="line-break:strict">あ〜</div>
<div id="wave_zh_strict" class="b" lang="zh" style="line-break:strict">あ〜</div>
<div id="wave_zh_auto" class="b" lang="zh" style="line-break:auto">あ〜</div>
<div id="iter_normal" class="b" style="line-break:normal">山々</div>
<div id="iter_loose" class="b" style="line-break:loose">山々</div>
<div id="dot_ja_normal" class="b" lang="ja" style="line-break:normal">あ・</div>
<div id="dot_ja_loose" class="b" lang="ja" style="line-break:loose">あ・</div>
<div id="dot_none_loose" class="b" style="line-break:loose">あ・</div>
<div id="yen_ja_loose" class="b" lang="ja" style="line-break:loose">￥あ</div>
<div id="deg_ja_loose" class="b" lang="ja" style="line-break:loose">あ℃</div>
<div id="any_word" class="n" style="line-break:anywhere"><span>ab</span></div>
<div id="any_period" class="b" style="line-break:anywhere">あ。</div>
<div id="any_nbsp" class="n" style="line-break:anywhere">a&#160;b</div>
<div id="wk_strict" class="b" style="-webkit-line-break:strict">あぁ</div>
<div id="wk_aws" class="b" style="-webkit-line-break:after-white-space">あぁ</div>
<div id="wk_any_rej" class="n" style="-webkit-line-break:anywhere">ab</div>
<div id="anon_strict" class="b" style="line-break:strict">あぁ<div>x</div></div>
<script>
addEventListener("load", function () {
	var ids = [
		"cj_auto","cj_strict","pro_strict",
		"wave_ja_normal","wave_ja_strict","wave_zh_strict","wave_zh_auto",
		"iter_normal","iter_loose",
		"dot_ja_normal","dot_ja_loose","dot_none_loose",
		"yen_ja_loose","deg_ja_loose",
		"any_word","any_period","any_nbsp",
		"wk_strict","wk_aws","wk_any_rej","anon_strict"
	];
	var parts = [];
	for (var i = 0; i < ids.length; i++) {
		var el = document.getElementById(ids[i]);
		var h = ids[i] === "anon_strict" ? el.offsetHeight - 20 : el.offsetHeight;
		parts.push(ids[i] + "=" + (h > 25 ? 1 : 0));
	}
	console.log("LBT " + parts.join(" "));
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
[ -s "$work/port" ] || { echo "browser-css-line-break-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
grep -o 'LBT .*' "$work/out" > "$work/actual"
printf 'LBT cj_auto=1 cj_strict=0 pro_strict=0 wave_ja_normal=1 wave_ja_strict=0 wave_zh_strict=0 wave_zh_auto=1 iter_normal=0 iter_loose=1 dot_ja_normal=0 dot_ja_loose=1 dot_none_loose=0 yen_ja_loose=1 deg_ja_loose=1 any_word=1 any_period=1 any_nbsp=1 wk_strict=0 wk_aws=1 wk_any_rej=0 anon_strict=0\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-css-line-break-host-test: PASS"
	exit 0
fi
echo "browser-css-line-break-host-test: FAIL"
exit 1
