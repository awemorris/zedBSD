#!/bin/sh
# Checks aspect-ratio-only <svg> sizing in min-content/max-content and definite
# containers, unresolved var() length attributes versus invalid tokens, and the
# unitless numbers and px lengths var() gives width and height attributes (the
# natural size), except where the attribute's presentational hint still holds a
# length, which is a CSS size like any other attribute's.  A side the viewBox's
# ratio gives is not rounded first.  An auto height follows the ratio of an <svg>
# or an <img> up to its min-width, and no further than its max-height; a width
# min-height carries stops at max-width, and a viewBox's ratio carries a limit
# to a side a var() gave nothing.  Under a named @position-try fallback the
# hints hold neither side; flip-start alone swaps the hold with the sizes.
# Last line: browser-svg-ratio-intrinsic-and-var-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-ratio-intrinsic-and-var-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-ratio-intrinsic-and-var-attr.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-ratio-var-attr</title>
<style>body{margin:0}svg{display:block}</style>
<div id="s1" style="width:min-content"><svg style="aspect-ratio:2"></svg></div>
<div id="s2" style="width:min-content"><svg width="50" style="aspect-ratio:2"></svg></div>
<div id="s3" style="width:min-content"><svg viewBox="0 0 2 1"></svg></div>
<div id="s4" style="width:max-content"><svg style="aspect-ratio:2"></svg></div>
<div id="s5" style="width:300px"><svg width="-5" height="var(--a)" style="max-width:30px"></svg></div>
<div id="s6" style="width:300px"><svg height="var(--a)"></svg></div>
<div id="s7" style="width:300px"><svg height="abc"></svg></div>
<div id="s8" style="width:300px;--a:40px"><svg width="60" height="var(--a)"></svg></div>
<div id="s9" style="width:300px;--a:abc"><svg width="60" height="var(--a)"></svg></div>
<div id="s10" style="width:100px"><svg style="aspect-ratio:2"></svg></div>
<div id="s11" style="width:min-content"><svg style="aspect-ratio:2;height:50px"></svg></div>
<div id="v1" style="width:200px;--a:33"><svg height="var(--n, 40)"></svg></div>
<div id="v2" style="width:200px;--a:33"><svg height="var(--n, 40)" style="max-height:30px"></svg></div>
<div id="v3" style="width:200px;--a:33"><svg height="var(--a)" viewBox="0 0 40 20"></svg></div>
<div id="v4" style="width:200px;--a:33"><svg width="var(--a)" viewBox="0 0 40 20"></svg></div>
<div id="v5" style="width:200px;--a:33"><svg width="var(--a)" height="var(--a)" viewBox="0 0 40 20"></svg></div>
<div id="v6" style="width:200px;--a:33"><svg width="var(--a)" height="var(--a)" style="width:50%"></svg></div>
<div id="v7" style="width:200px;--a:33"><svg width="80" height="var(--a)" viewBox="0 0 40 20"></svg></div>
<div id="v8" style="width:200px;--a:33"><svg height="calc(var(--a))"></svg></div>
<div id="v9" style="width:200px;--a:33"><svg height="var(--a)" style="aspect-ratio:2"></svg></div>
<div id="v10" style="width:400px;--a:33;zoom:2"><svg height="var(--a)"></svg></div>
<div id="v11" style="width:200px;--a:33"><svg height="var(--a)" viewBox="0 0 40 20" style="width:60px"></svg></div>
<div id="v12" style="width:200px;--a:33"><svg height="var(--a)"></svg></div>
<div id="l1" style="width:200px;--len:20px"><svg height="var(--len)" style="height:auto"></svg></div>
<div id="l2" style="width:200px;--len:20px"><svg height="var(--len)" viewBox="0 0 40 20" style="height:auto"></svg></div>
<div id="l3" style="width:200px;--a:33"><svg height="1var(--a)" style="height:auto"></svg></div>
<div id="l4" style="display:inline-block;--len:20px"><svg width="70" height="var(--len)" viewBox="0 0 0 0" style="width:50%;aspect-ratio:2"></svg></div>
<div id="r1" style="width:300px;--b:12.5"><svg height="var(--b)" viewBox="0 0 10 30" style="width:200px"></svg></div>
<div id="r2" style="width:300px;--b:12.5"><svg width="var(--b)" viewBox="0 0 300 7" style="height:200px"></svg></div>
<div id="r3" style="width:300px;--b:12.5"><svg height="var(--b)" viewBox="0 0 10 30" style="min-width:240px"></svg></div>
<div id="r4" style="width:300px;--b:12.5"><svg width="var(--b)" viewBox="0 0 300 7" style="min-height:100px"></svg></div>
<div id="u1" style="width:200px;--n:40"><svg width="var(--n)" height="var(--zz)" viewBox="0 0 40 20" style="width:50%;aspect-ratio:auto 3"></svg></div>
<div id="u2" style="width:200px;--l:40px"><svg width="var(--l)" height="var(--zz)" viewBox="0 0 40 20" style="width:50%;aspect-ratio:auto 3"></svg></div>
<div id="u3" style="width:200px;--n:40"><svg width="var(--n)" height="var(--zz)" viewBox="0 0 40 20" style="max-width:20px"></svg></div>
<div id="u4" style="width:200px;--n:40"><svg width="var(--none)" height="var(--n)" viewBox="0 0 40 20" style="writing-mode:vertical-rl;max-width:20px"></svg></div>
<div id="f1" style="width:200px;display:flex;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--l2)" viewBox="0 0 40 20" style="width:auto;height:auto"></svg></div>
<div id="f2" style="width:200px;height:90px;display:flex;flex-direction:column;align-items:start;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--l2)" viewBox="0 0 40 20" style="width:auto;height:auto"></svg></div>
<div id="f3" style="width:200px;display:flex;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--l2)" viewBox="0 0 40 20" style="width:auto;height:60px"></svg></div>
<div id="m1" style="width:200px"><svg width="33" style="aspect-ratio:2;min-width:240px"></svg></div>
<div id="m2" style="width:200px"><img width="33" style="aspect-ratio:2;min-width:240px" src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAACEAAAAUCAIAAACMMcMmAAAAIElEQVR42mNocFCgNWIYtWPUjlE7Ru0YtWPUjlE7aIoAX49Bn/Xj/VsAAAAASUVORK5CYII="></div>
<div id="m3" style="width:200px"><img width="33" style="aspect-ratio:2;min-width:50%;max-height:15px" src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAACEAAAAUCAIAAACMMcMmAAAAIElEQVR42mNocFCgNWIYtWPUjlE7Ru0YtWPUjlE7aIoAX49Bn/Xj/VsAAAAASUVORK5CYII="></div>
<div id="m4" style="width:200px"><canvas width="40" height="20" style="width:40px;aspect-ratio:2;min-width:50%;max-height:15px"></canvas></div>
<div id="m5" style="width:200px"><canvas width="40" height="20" style="height:20px;min-height:60px;max-width:15px"></canvas></div>
<div id="m6" style="width:200px;writing-mode:vertical-rl"><canvas width="40" height="20" style="width:20px;min-width:60px;max-height:15px"></canvas></div>
<div id="m7" style="width:200px;--l2:30px"><svg width="var(--none)" height="var(--l2)" viewBox="0 0 40 20" style="height:20px;min-height:60px"></svg></div>
<style>@position-try --wa{width:auto;left:0}</style>
<div id="y1" style="position:relative;width:200px;height:120px;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--none)" viewBox="0 0 40 20" style="position:absolute;left:190px;top:0;position-try-fallbacks:--wa"></svg></div>
<div id="y2" style="position:relative;width:200px;height:120px;--l:40px;--l2:30px"><svg height="var(--l2)" style="position:absolute;left:190px;top:0;position-try-fallbacks:--wa flip-start"></svg></div>
<div id="y3" style="position:relative;width:200px;height:120px;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--l2)" viewBox="0 0 40 20" style="position:absolute;left:190px;top:0;position-try-fallbacks:--wa"></svg></div>
<div id="y4" style="position:relative;width:200px;height:120px;--l:40px;--l2:30px"><svg height="var(--l2)" style="position:absolute;left:10px;top:0;position-try-fallbacks:flip-start"></svg></div>
<style>@keyframes widen{to{width:80px}}</style>
<div id="k1" style="width:200px;--n:40"><svg width="var(--none)" height="var(--n)" viewBox="0 0 40 20" style="height:60px;aspect-ratio:auto 3"></svg></div>
<div id="k2" style="width:200px;--l:40px;--l2:30px"><svg width="var(--l)" height="var(--l2)" viewBox="0 0 40 20" style="height:auto;animation:widen 100s -50s linear paused"></svg></div>
<div id="n1" style="width:200px"><svg width="80" height="var(--none)" viewBox="0 0 40 20" style="display:block"></svg></div>
<div id="n2" style="width:200px"><svg width="var(--none)" height="30" viewBox="0 0 40 20" style="display:block"></svg></div>
<div id="n3" style="width:200px"><svg width="80" height="var(--none)" style="display:block;aspect-ratio:4"></svg></div>
<div id="n4" style="width:200px"><svg height="var(--none)" viewBox="0 0 40 20" style="display:block;width:60px"></svg></div>
<div id="n5" style="width:200px"><svg width="80" height="VAR(--none)" viewBox="0 0 40 20" style="display:block"></svg></div>
<div id="n6" style="width:200px"><svg width="80" height="calc(1px + var(--none))" viewBox="0 0 40 20" style="display:block"></svg></div>
<div id="n7" style="width:min-content"><svg style="display:block;aspect-ratio:4;min-height:30px"></svg></div>
<script>
for (const d of document.querySelectorAll('div')) {
	const r = d.firstElementChild.getBoundingClientRect();
	console.log('SVG ' + d.id + ' ' + r.width.toFixed(1) + 'x' + r.height.toFixed(1));
}
const last = document.getElementById('v12');
last.style.setProperty('--a', '45');
last.style.width = '210px';
console.log('SVG v12-changed ' + last.firstElementChild.getBoundingClientRect().height.toFixed(1));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'SVG .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SVG s1 0.0x0.0
SVG s2 50.0x25.0
SVG s3 0.0x0.0
SVG s4 0.0x0.0
SVG s5 0.0x0.0
SVG s6 300.0x0.0
SVG s7 300.0x150.0
SVG s8 60.0x40.0
SVG s9 60.0x0.0
SVG s10 100.0x50.0
SVG s11 100.0x50.0
SVG v1 300.0x40.0
SVG v2 300.0x30.0
SVG v3 66.0x33.0
SVG v4 33.0x16.5
SVG v5 33.0x33.0
SVG v6 100.0x100.0
SVG v7 80.0x33.0
SVG v8 300.0x33.0
SVG v9 66.0x33.0
SVG v10 600.0x66.0
SVG v11 60.0x30.0
SVG v12 300.0x33.0
SVG l1 300.0x20.0
SVG l2 40.0x20.0
SVG l3 300.0x150.0
SVG l4 20.0x20.0
SVG r1 200.0x600.0
SVG r2 8571.4x200.0
SVG r3 240.0x720.0
SVG r4 4285.7x100.0
SVG u1 100.0x50.0
SVG u2 100.0x50.0
SVG u3 20.0x10.0
SVG u4 20.0x10.0
SVG f1 40.0x30.0
SVG f2 40.0x30.0
SVG f3 80.0x60.0
SVG m1 240.0x120.0
SVG m2 240.0x120.0
SVG m3 100.0x15.0
SVG m4 100.0x15.0
SVG m5 15.0x60.0
SVG m6 60.0x15.0
SVG m7 120.0x60.0
SVG y1 40.0x20.0
SVG y2 30.0x30.0
SVG y3 40.0x30.0
SVG y4 30.0x30.0
SVG k1 120.0x60.0
SVG k2 60.0x45.0
SVG n1 80.0x40.0
SVG n2 60.0x30.0
SVG n3 80.0x20.0
SVG n4 60.0x30.0
SVG n5 80.0x40.0
SVG n6 80.0x40.0
SVG n7 120.0x30.0
SVG v12-changed 45.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: PASS"
	exit 0
fi
echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: FAIL"
exit 1
