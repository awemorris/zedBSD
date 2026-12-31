#!/bin/sh
# Checks that inline flex and grid containers on a vertical line line up by their middles with the text and the boxes around them.
# Last line: browser-vertical-inline-containers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-vertical-inline-containers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-vertical-inline-containers-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-vertical-inline-containers}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; font: 20px/40px monospace; } .o { position: relative; width: 200px; height: 300px; } .f { display: inline-flex; } .g { display: inline-grid; }
.p { padding: 0 9px 0 3px; border: solid; border-width: 0 4px 0 1px; } small { font-size: 10px; line-height: 20px; }
.z { line-height: 0; width: 100px; } .z i, .z b { width: 100px; height: 50px; } .z i { display: inline-block; } .l { display: flex; width: 100px; height: 100px; line-height: 0; align-items: last baseline; } .l span { display: inline-block; width: 1em; height: 1em; }</style>
<div class="o" style="writing-mode: vertical-rl">a<span class="f">b</span><span class="g">b</span><span class="f p">c</span><span class="f"><small>c</small></span></div>
<div class="o" style="writing-mode: vertical-lr">a<span class="f">b</span><span class="g">b</span><span class="f p">c</span><span class="f"><small>c</small></span></div>
<div class="o z" style="writing-mode: vertical-rl"><i></i><span class="f"><b></b></span><span class="g"><b></b></span></div>
<div class="o z" style="writing-mode: vertical-lr"><i></i><span class="f"><b></b></span><span class="g"><b></b></span></div>
<div class="o l" style="writing-mode: vertical-rl"><p style="margin: 0"><span></span></p><p style="margin: 0; font-size: 25px"><span></span></p></div>
<script>for (const t of document.querySelectorAll('.o')) console.log('CHK', ...[...t.children].map(e => e.getBoundingClientRect().left + '/' + e.getBoundingClientRect().width));</script>
HTML
cat > "$work/want" <<'WANT'
CHK 147/40 147/40 143/57 157/20
CHK 4/40 4/40 0/57 14/20
CHK 0/100 0/100 0/100
CHK 0/100 0/100 0/100
CHK 2.5/20 0/25
WANT
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep -o 'CHK .*' "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
