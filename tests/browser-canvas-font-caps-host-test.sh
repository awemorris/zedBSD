#!/bin/sh
# Checks the small capitals of a canvas's text: fontVariantCaps takes its words only (in their own case), a new font makes it
# normal again, save and restore keep it, and the text is measured and drawn as the word says, as with the font's own small-caps.
# Last line: browser-canvas-font-caps-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-font-caps-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-font-caps-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-canvas-caps.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><canvas id="c" width="300" height="60"></canvas>
<script>
var x = c.getContext('2d'), said = [];
function wide(text) { return x.measureText(text).width; }
function drawn(text) { x.clearRect(0, 0, 300, 60); x.fillText(text, 5, 40); return c.toDataURL(); }
x.font = '32px serif';
var mixed = wide('Hello'), upper = wide('HELLO'), plain = drawn('Hello');
said.push(x.fontVariantCaps);
x.fontVariantCaps = 'small-caps';
said.push(x.fontVariantCaps, wide('Hello') !== mixed, wide('Hello') < upper);
var small = drawn('Hello');
x.fontVariantCaps = 'Small-Caps'; x.fontVariantCaps = 'no';
said.push(x.fontVariantCaps);
x.save(); x.fontVariantCaps = 'all-small-caps';
var all = drawn('Hello'); x.restore();
said.push(x.fontVariantCaps, small !== plain, all !== small);
x.font = '32px serif';
said.push(x.fontVariantCaps, drawn('Hello') === plain);
x.font = 'small-caps 32px serif';
said.push(x.font, drawn('Hello') === small, drawn('hello') === all);
x.fontVariantCaps = 'normal';
said.push(drawn('Hello') === small);
x.reset();
said.push(x.fontVariantCaps, x.font);
console.log('@ ' + said.join(' '));
</script>
HTML
got=$(timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/page.html" 2>&1 | grep '^@ ')
want='@ normal small-caps true true small-caps small-caps true true normal true small-caps 32px serif true true true normal 10px sans-serif'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "--- got"; echo "$got"; echo "--- want"; echo "$want"
echo "$name: FAIL"
exit 1
