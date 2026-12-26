#!/bin/sh
# Checks HTMLTextAreaElement.textLength: matches value.length across CRLF, CR,
# trailing newlines, surrogate pairs, setRangeText, reset, cloneNode, and split
# Text children, and reads dirty 1 MB text without copying the full string.
# Last line: browser-textarea-text-length-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-text-length-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-textarea-text-length.XXXXXX")}
name=browser-textarea-text-length-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea textLength</title>
<form id="f">
  <textarea id="t1">hello
world</textarea>
  <textarea id="t2">😀a
</textarea>
  <textarea id="t3"></textarea>
  <textarea id="t4"></textarea>
</form>
<script>
var failed = 0;
function check(label, el, expected) {
  var tl = el.textLength;
  var vl = el.value.length;
  if (tl === expected && vl === expected) {
    console.log('PASS ' + label + ' ' + tl);
  } else {
    console.log('FAIL ' + label + ': textLength=' + tl + ' value.length=' + vl + ' expected=' + expected);
    failed = 1;
  }
}

var f = document.getElementById('f');
var t1 = document.getElementById('t1');
var t2 = document.getElementById('t2');
var t3 = document.getElementById('t3');
var t4 = document.getElementById('t4');

check('init', t1, 11);
check('surrogate-and-trailing-lf', t2, 4);

t1.value = 'a\nb\rc\r\nd\n';
check('crlf-cr-trailing', t1, 8);

t1.value = 'a\r\r\nb\r\n';
check('cr-crlf-trailing', t1, 5);

t1.setRangeText('XY\r\nZ', 1, 3);
check('after-setRangeText', t1, 7);

var c1 = t1.cloneNode(true);
check('clone-dirty', c1, 7);

f.reset();
check('after-reset', t1, 11);
check('clone-unaffected-by-reset', c1, 7);

t3.appendChild(document.createTextNode('a\r'));
t3.appendChild(document.createTextNode('\nb\r'));
t3.appendChild(document.createTextNode('c\r\n'));
check('split-text-nodes', t3, 6);

var c3 = t3.cloneNode(true);
check('clone-clean', c3, 6);

t3.defaultValue = 'x\r\ny\r';
check('defaultValue-set', t3, 4);

var big = 'a'.repeat(1024 * 1024);
t4.value = big;
var sum = 0;
for (var i = 0; i < 200; i++) sum += t4.textLength;
if (sum === 200 * 1048576 && t4.textLength === 1048576) {
  console.log('PASS 1MB-200x');
} else {
  console.log('FAIL 1MB-200x: sum=' + sum);
  failed = 1;
}

var threw = false;
try {
  Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'textLength').get.call({});
} catch (e) {
  threw = e instanceof TypeError;
}
if (threw) {
  console.log('PASS illegal-receiver');
} else {
  console.log('FAIL illegal-receiver');
  failed = 1;
}

console.log(failed ? 'MAIN_FAIL' : 'MAIN_OK');
</script>
HTML

out=$("$browser" --run --settle-ms=50 "$work/test.html" 2>&1)
printf '%s\n' "$out"
case "$out" in
  *MAIN_OK*) ;;
  *) echo "$name: FAIL"; exit 1 ;;
esac

echo "$name: PASS"
