#!/bin/sh
# Checks default 50x27 border-box UA sizing for <input type=color> in normal
# flow, CSS Grid, with appearance:none, with explicit dimensions, and with zoom.
# Last line: browser-color-input-default-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-input-default-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-color-input-default-size.XXXXXX")}
name=browser-color-input-default-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>color input default size</title>
<style>
  body { margin: 0; }
  #g { display: grid; width: 400px; }
</style>
<body>
<input id="c-flow" type="color">
<div id="g"><input id="c-grid" type="color"></div>
<input id="c-none" type="color" style="appearance:none">
<input id="c-sized" type="color" style="width:100px;height:40px">
<input id="c-zoom" type="color" style="zoom:2">
<div id="g2" style="display:grid;width:400px"><input id="c-grid-auto" type="color" style="width:auto;height:auto"></div>
<script>
var failed = 0;
function check(label, got, want) {
  if (got === want) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': got=' + got + ' want=' + want);
    failed = 1;
  }
}

function rect(id) {
  var r = document.getElementById(id).getBoundingClientRect();
  return Math.round(r.width) + 'x' + Math.round(r.height);
}

check('flow', rect('c-flow'), '50x27');
check('grid', rect('c-grid'), '50x27');
check('none', rect('c-none'), '50x27');
check('sized', rect('c-sized'), '100x40');
check('zoom', rect('c-zoom'), '100x54');

var ga = document.getElementById('c-grid-auto').getBoundingClientRect();
check('grid-auto-width', Math.round(ga.width), 400);

var cs = getComputedStyle(document.getElementById('c-flow'));
check('box-sizing', cs.boxSizing, 'border-box');
check('border-top', cs.borderTopWidth, '1px');
check('pad-top', cs.paddingTop, '1px');
check('pad-left', cs.paddingLeft, '2px');

console.log(failed ? 'COLOR_FAIL' : 'COLOR_PASS');
</script>
</body>
HTML

out=$(timeout 30 "$browser" --run --settle-ms=200 "$work/test.html" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (run)"
	exit 1
}
echo "$out" | grep -q '^COLOR_PASS$' || {
	echo "$out"
	echo "$name: FAIL"
	exit 1
}

echo "$name: PASS"
