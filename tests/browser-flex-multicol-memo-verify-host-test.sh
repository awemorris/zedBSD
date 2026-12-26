#!/bin/sh
# Checks layout memoization verification on a flex container holding a
# multicolumn item whose children fragment into continuation boxes.
# Last line: browser-flex-multicol-memo-verify-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-multicol-memo-verify-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-flex-multicol-memo-verify-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-flex-multicol-memo-verify.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-multicol-memo-verify</title>
<style>
body{margin:0;font:16px/20px monospace}
.f{display:flex;flex-direction:column;width:300px;height:200px}
.mc{columns:2;column-gap:20px;column-fill:auto;height:80px}
.b{height:50px;border:2px solid #000;margin-bottom:10px}
</style>
<div style="width:300px;display:flex;flex-direction:column"><div style="columns:2" id="mc0"><div style="height:90px"></div></div></div>
<div class="f" id="f1">
	<div class="mc" id="mc1">
		<div class="b" id="b1">one</div>
		<div class="b" id="b2">two</div>
	</div>
</div>
<div class="f" id="f2" style="flex-direction:row">
	<div class="mc" id="mc2" style="flex:1;height:60px">
		<div class="b" id="b3" style="height:90px">three</div>
	</div>
</div>
<script>
const mc0 = document.getElementById('mc0').getBoundingClientRect();
const mc1 = document.getElementById('mc1').getBoundingClientRect();
const mc2 = document.getElementById('mc2').getBoundingClientRect();
console.log('MEMO ' + Math.round(mc0.width) + 'x' + Math.round(mc0.height) + ' ' + Math.round(mc1.width) + 'x' + Math.round(mc1.height) + ' ' + Math.round(mc2.width) + 'x' + Math.round(mc2.height));
</script>
PAGE

BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "$work/page.html" > "$work/out" 2>&1
rc=$?
if [ "$rc" -ne 0 ]; then
	echo "browser-flex-multicol-memo-verify-host-test: FAIL (exit $rc)"
	exit 1
fi
if grep -q "layout memo:" "$work/out"; then
	echo "browser-flex-multicol-memo-verify-host-test: FAIL (memo mismatch)"
	exit 1
fi
grep -o 'MEMO .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
MEMO 300x45 300x80 300x60
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-multicol-memo-verify-host-test: PASS"
	exit 0
fi
echo "browser-flex-multicol-memo-verify-host-test: FAIL"
exit 1
