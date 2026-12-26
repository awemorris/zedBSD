#!/bin/sh
# Checks that removing a slider inside its input listener during a pointer press
# clears focus instead of moving focus to the next element shifted under the
# pointer coordinates.
# Last line: browser-range-remove-focus-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-range-remove-focus-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-range-remove-focus.XXXXXX")}
name=browser-range-remove-focus-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range remove focus</title>
<style>
  body { margin: 0; }
  #p, #s, #n { display: inline-block; width: 120px; height: 30px; margin: 0; vertical-align: top; }
</style>
<body>
<input id="p" type="text"><br>
<input id="s" type="range" min="0" max="100" value="50"><input id="n" type="text">
<script>
var log = [];
var p = document.getElementById('p');
var s = document.getElementById('s');
var n = document.getElementById('n');
p.addEventListener('blur', function () { log.push('p:blur'); });
n.addEventListener('focus', function () { log.push('n:focus'); });
s.addEventListener('input', function () {
  log.push('s:input');
  s.remove();
});
window.addEventListener('mouseup', function () {
  var ae = document.activeElement;
  var active = ae ? (ae.id || ae.tagName) : 'null';
  log.push('active:' + active);
  var got = log.join(',');
  var want = 's:input,p:blur,active:BODY';
  if (got === want) {
    console.log('FOCUS_PASS');
  } else {
    console.log('FOCUS_FAIL got=' + got + ' want=' + want);
  }
});
p.focus();
</script>
</body>
HTML

out=$(timeout 30 "$browser" --run --settle-ms=200 --click=95,45 "$work/test.html" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (run)"
	exit 1
}
echo "$out" | grep -q '^FOCUS_PASS$' || {
	echo "$out"
	echo "$name: FAIL"
	exit 1
}

echo "$name: PASS"
