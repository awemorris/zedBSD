#!/bin/sh
# Checks that a function a rule's value leaves open takes the closing brace
# that follows with it, so that the declaration is not valid, while the end of
# the sheet closes what is open.
# Last line: browser-css-unclosed-block-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-unclosed-block-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-css-unclosed-block-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>div, i { display: block; width: 5px }</style>
<style>#a { color: red } #a { background-image: url("x.png" }</style>
<style>@media all { #b { color: red; background-color: rgb(1, 2, 3 } }</style>
<style>#c { color: red; & i { width: calc(2px } }</style>
<style>#a { --v: f(1 }</style>
<style>#d { width: calc(1px</style>
<style>#e { width: calc(1px } #f { width: 2px }</style>
<style>#g { width: calc(1px) } #h { width: 2px }</style>
<div id="a"></div><div id="b"></div><div id="c"><i></i></div><div id="d"></div><div id="e"></div><div id="f"></div><div id="g"></div><div id="h"></div>
<script>
const get = (e, name) => getComputedStyle(e).getPropertyValue(name);
console.log('CHK a', get(a, 'color'), get(a, 'background-image'), '[' + get(a, '--v') + ']');
console.log('CHK b', get(b, 'color'), get(b, 'background-color'));
console.log('CHK c', get(c, 'color'), get(c.firstChild, 'width'));
console.log('CHK widths', [d, e, f, g, h].map(x => get(x, 'width')).join(' '));
</script>
HTML
cat > "$work/want" <<'WANT'
CHK a rgb(255, 0, 0) none []
CHK b rgb(255, 0, 0) rgba(0, 0, 0, 0)
CHK c rgb(255, 0, 0) 5px
CHK widths 1px 5px 5px 1px 2px
WANT
timeout 60 "$browser" --run --settle-ms=500 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep "^CHK" "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
