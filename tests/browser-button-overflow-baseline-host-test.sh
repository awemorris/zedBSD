#!/bin/sh
# A button with overflow hidden still stands on its label's baseline, not on its
# bottom edge; another inline block that hides its overflow stands on the edge.
# Last line: browser-button-overflow-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-button-overflow-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-button-overflow-baseline.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-button-overflow-baseline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>
body{font:16px/20px sans-serif;margin:0}
.b{display:inline-block;box-sizing:border-box;height:26px;width:60px;padding:0;margin:0;border:0;font-size:12px;line-height:14px;appearance:none}
</style>
<div class=w>x<button class=b>go</button></div>
<div class=w>x<button class=b style="overflow:hidden">go</button></div>
<div class=w>x<button class=b style="overflow:auto">go</button></div>
<div class=w>x<button class=b style="overflow:hidden;width:20px;text-indent:100%;white-space:nowrap">go</button></div>
<div class=w>x<span class=b style="line-height:26px">go</span></div>
<div class=w>x<span class=b style="line-height:26px;overflow:hidden">go</span></div>
<script>
var h=[...document.querySelectorAll('.w')].map(w=>w.getBoundingClientRect().height);
function t(n,ok){console.log((ok?'PASS ':'FAIL ')+n+' '+h.join(' '))}
t('hidden button on its label',h[1]===h[0]);
t('auto button on its label',h[2]===h[0]);
t('indented label',h[3]===h[0]);
t('hidden span on its bottom edge',h[5]>h[4]+3);
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
