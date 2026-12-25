#!/bin/sh
# Checks justify-self and align-self on absolutely positioned block boxes
# with auto insets inside inline formatting contexts (LTR, RTL, explicit top,
# safe overflow, multi-line, and block-sibling control).
# Last line: browser-abspos-inline-static-self-align-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-abspos-inline-static-self-align-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-abspos-inline-static-self-align-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-abspos-inline-static-self-align.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>abspos-inline-static-self-align</title>
<style>
body{margin:0;font:16px/20px monospace}
.t{position:relative;width:300px;margin-bottom:80px}
.m{position:absolute;width:20px;height:10px}
</style>
<div class="t" id="a0">ab<span style="font-size:30px;line-height:30px">c<div class="m" style="align-self:end;justify-self:end"></div>d</span></div>
<div class="t" id="a1">ab<span style="font-size:30px;line-height:30px">c<div class="m" style="align-self:center;justify-self:center"></div>d</span></div>
<div class="t" id="a2">ab<span style="font-size:30px;line-height:30px">c<div class="m" style="align-self:start;justify-self:start"></div>d</span></div>
<div class="t" id="a3">ab<div class="m" style="align-self:end;justify-self:end"></div></div>
<div class="t" id="a4" style="direction:rtl">ab<span>c<div class="m" style="align-self:end;justify-self:end"></div>d</span></div>
<div class="t" id="a5"><div>x</div><div class="m" style="align-self:end;justify-self:end"></div></div>
<div class="t" id="a6">ab<span>c<div class="m" style="top:0;align-self:end;justify-self:end"></div>d</span></div>
<div class="t" id="a7">ab<div class="m" style="align-self:safe end;justify-self:safe end"></div></div>
<div class="t" id="a8">line1<br>ab<div class="m" style="align-self:end;justify-self:end"></div></div>
<script>
for (const t of document.querySelectorAll('.t')) {
	const p = t.getBoundingClientRect();
	const m = t.querySelector('.m').getBoundingClientRect();
	console.log('ABS ' + t.id + ' ' + (m.left - p.left).toFixed(1) + ',' + (m.top - p.top).toFixed(1));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'ABS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
ABS a0 -20.0,50.0
ABS a1 -10.0,40.0
ABS a2 0.0,30.0
ABS a3 -20.0,30.0
ABS a4 300.0,30.0
ABS a5 280.0,10.0
ABS a6 -20.0,0.0
ABS a7 0.0,30.0
ABS a8 -20.0,50.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-abspos-inline-static-self-align-host-test: PASS"
	exit 0
fi
echo "browser-abspos-inline-static-self-align-host-test: FAIL"
exit 1
