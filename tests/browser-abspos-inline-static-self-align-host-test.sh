#!/bin/sh
# Checks justify-self and align-self on absolutely positioned block boxes
# with auto insets inside inline formatting contexts (LTR, RTL, explicit top,
# safe overflow, multi-line, and block-sibling control), self-start and
# self-end on boxes with a vertical or sideways writing mode, and justify-self
# in a right-to-left block or a span of the other direction, and align-self on a
# line with nothing on it, where the struts around the box give its height.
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
.d{position:relative;width:200px;line-height:20px;margin-bottom:40px}
.d i{display:inline-block;vertical-align:top;width:40px;height:20px}
.n{position:absolute;width:30px;height:8px}
.r{position:relative;width:120px;line-height:20px;direction:rtl;margin-bottom:40px}
.r i{display:inline-block;vertical-align:top;width:40px;height:20px}
.q{position:absolute;width:30px;height:10px}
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
<div class="t" id="c0"><span><div class="m" style="align-self:end"></div></span></div>
<div class="t" id="c1"><span><div class="m" style="align-self:center"></div></span></div>
<div class="t" id="c2"><span style="line-height:50px"><div class="m" style="align-self:end"></div></span></div>
<div class="t" id="c3">ab<br><div class="m" style="align-self:end"></div></div>
<div class="t" id="c4">ab<br><span><div class="m" style="align-self:end"></div></span></div>
<div class="t" id="c5"><span>ab<br><div class="m" style="align-self:end"></div></span></div>
<div class="t" id="c6">ab<br><span style="line-height:50px"><div class="m" style="align-self:end"></div></span></div>
<div class="t" id="c7">ab<br> <span> <div class="m" style="align-self:end"></div> </span></div>
<div class="t" id="c8"><b style="line-height:50px">ab<br> <span style="line-height:20px"> <div class="m" style="align-self:end"></div></span></b></div>
<div class="d" id="d0"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;justify-self:self-start"></div></div>
<div class="d" id="d1"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;justify-self:self-end"></div></div>
<div class="d" id="d2"><i></i><br><i></i><div class="n" style="writing-mode:vertical-lr;direction:rtl;justify-self:self-start"></div></div>
<div class="d" id="d3"><i></i><br><i></i><div class="n" style="writing-mode:vertical-lr;direction:rtl;justify-self:self-end"></div></div>
<div class="d" id="d4" style="direction:rtl"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;direction:ltr;justify-self:self-start"></div></div>
<div class="d" id="d5" style="direction:rtl"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;direction:ltr;justify-self:self-end"></div></div>
<div class="d" id="d6"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;direction:rtl;align-self:self-start"></div></div>
<div class="d" id="d7"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;direction:rtl;align-self:self-end"></div></div>
<div class="d" id="d8"><i></i><br><i></i><div class="n" style="writing-mode:vertical-rl;direction:ltr;align-self:self-end"></div></div>
<div class="d" id="s0"><i></i><br><i></i><div class="n" style="writing-mode:sideways-lr;direction:ltr;align-self:self-start"></div></div>
<div class="d" id="s1"><i></i><br><i></i><div class="n" style="writing-mode:sideways-lr;direction:ltr;align-self:self-end"></div></div>
<div class="d" id="s2"><i></i><br><i></i><div class="n" style="writing-mode:sideways-lr;direction:rtl;align-self:self-start"></div></div>
<div class="d" id="s3"><i></i><br><i></i><div class="n" style="writing-mode:sideways-lr;direction:rtl;align-self:self-end"></div></div>
<div class="d" id="s4"><i></i><br><i></i><div class="n" style="writing-mode:sideways-rl;direction:ltr;align-self:self-start"></div></div>
<div class="d" id="s5"><i></i><br><i></i><div class="n" style="writing-mode:sideways-rl;direction:ltr;align-self:self-end"></div></div>
<div class="d" id="s6"><i></i><br><i></i><div class="n" style="writing-mode:sideways-rl;direction:rtl;align-self:self-start"></div></div>
<div class="d" id="s7"><i></i><br><i></i><div class="n" style="writing-mode:sideways-rl;direction:rtl;align-self:self-end"></div></div>
<div class="r" id="e0"><i></i><div class="q" style="justify-self:left"></div></div>
<div class="r" id="e1"><i></i><div class="q" style="justify-self:right"></div></div>
<div class="r" id="e2"><i></i><div class="q" style="justify-self:self-start"></div></div>
<div class="r" id="e3"><i></i><div class="q" style="justify-self:self-end"></div></div>
<div class="r" id="e4"><i></i><div class="q" style="justify-self:self-start;direction:ltr"></div></div>
<div class="r" id="e5"><i></i><div class="q" style="justify-self:self-end;direction:ltr"></div></div>
<div class="r" id="e6"><i></i><div class="q" style="justify-self:left;margin:0 5px 0 9px"></div></div>
<div class="r" id="e7"><div style="height:12px"></div><div class="q" style="justify-self:left"></div></div>
<div class="r" id="e8"><div style="height:12px"></div><div class="q" style="justify-self:right"></div></div>
<div class="r" id="f0" data-across style="direction:ltr"><span style="direction:rtl;unicode-bidi:embed"><i></i><div class="q" style="justify-self:start"></div></span></div>
<div class="r" id="f1" data-across style="direction:ltr"><span style="direction:rtl;unicode-bidi:embed"><i></i><div class="q" style="justify-self:end"></div></span></div>
<div class="r" id="f2" data-across style="direction:rtl"><span style="direction:ltr;unicode-bidi:embed"><i></i><div class="q" style="justify-self:start"></div></span></div>
<div class="r" id="f3" data-across style="direction:rtl"><span style="direction:ltr;unicode-bidi:embed"><i></i><div class="q" style="justify-self:end"></div></span></div>
<script>
for (const t of document.querySelectorAll('.t')) {
	const p = t.getBoundingClientRect();
	const m = t.querySelector('.m').getBoundingClientRect();
	console.log('ABS ' + t.id + ' ' + (m.left - p.left).toFixed(1) + ',' + (m.top - p.top).toFixed(1));
}
// The y of these is measured from under the two lines of 20px.
for (const d of document.querySelectorAll('.d')) {
	const p = d.getBoundingClientRect();
	const n = d.querySelector('.n').getBoundingClientRect();
	console.log('ABS ' + d.id + ' ' + (n.left - p.left).toFixed(1) + ',' + (n.top - p.top - 40).toFixed(1));
}
// Inside a span of the other direction only the x is checked.
for (const r of document.querySelectorAll('.r')) {
	const p = r.getBoundingClientRect();
	const q = r.querySelector('.q').getBoundingClientRect();
	const x = (q.left - p.left).toFixed(1);
	console.log('ABS ' + r.id + ' ' + ('across' in r.dataset ? x : x + ',' + (q.top - p.top).toFixed(1)));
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
ABS c0 0.0,10.0
ABS c1 0.0,5.0
ABS c2 0.0,40.0
ABS c3 0.0,10.0
ABS c4 0.0,30.0
ABS c5 0.0,10.0
ABS c6 0.0,60.0
ABS c7 0.0,30.0
ABS c8 0.0,90.0
ABS d0 -30.0,0.0
ABS d1 0.0,0.0
ABS d2 0.0,0.0
ABS d3 -30.0,0.0
ABS d4 200.0,0.0
ABS d5 170.0,0.0
ABS d6 0.0,12.0
ABS d7 0.0,0.0
ABS d8 0.0,12.0
ABS s0 0.0,12.0
ABS s1 0.0,0.0
ABS s2 0.0,0.0
ABS s3 0.0,12.0
ABS s4 0.0,0.0
ABS s5 0.0,12.0
ABS s6 0.0,12.0
ABS s7 0.0,0.0
ABS e0 90.0,20.0
ABS e1 120.0,20.0
ABS e2 120.0,20.0
ABS e3 90.0,20.0
ABS e4 90.0,20.0
ABS e5 120.0,20.0
ABS e6 85.0,20.0
ABS e7 90.0,12.0
ABS e8 0.0,12.0
ABS f0 0.0
ABS f1 -30.0
ABS f2 90.0
ABS f3 120.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-abspos-inline-static-self-align-host-test: PASS"
	exit 0
fi
echo "browser-abspos-inline-static-self-align-host-test: FAIL"
exit 1
