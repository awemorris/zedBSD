#!/bin/sh
# Checks display:block auto width for <button> and <input type=button|submit|reset>
# across block, flow-root, list-item, table-cell, table-caption, flex, grid,
# position:absolute, width:100%, min-width, and narrow wrapping containers.
# Last line: browser-button-block-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-button-block-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-button-block-width.XXXXXX")}
name=browser-button-block-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>display:block button width</title>
<style>
  body { margin: 0; width: 400px; font-family: sans-serif; font-size: 16px; }
  .box { width: 300px; }
  .narrow { width: 120px; }
  .blk { display: block; }
</style>

<div class="box">
  <button id="b-auto" class="blk">OK</button>
  <input id="ib-auto" type="button" value="OK" class="blk">
  <input id="is-auto" type="submit" value="Submit" class="blk">
  <input id="ir-auto" type="reset" value="Reset" class="blk">
  <button id="b-100" class="blk" style="width:100%">OK</button>
  <input id="ib-100" type="button" value="OK" class="blk" style="width:100%">
  <button id="b-minw" class="blk" style="min-width:200px">OK</button>
  <input id="ib-minw" type="button" value="OK" class="blk" style="min-width:200px">
</div>

<div class="box" style="display:flow-root">
  <button id="b-flowroot" class="blk">OK</button>
</div>

<ul style="width:300px; padding:0; margin:0">
  <li><button id="b-li" class="blk">OK</button><input id="ib-li" type="button" value="OK" class="blk"></li>
</ul>

<table style="width:300px; border-collapse:collapse">
  <caption style="width:300px"><button id="b-cap" class="blk">OK</button></caption>
  <tr><td><button id="b-td" class="blk">OK</button><input id="ib-td" type="button" value="OK" class="blk"></td></tr>
</table>

<div class="box" style="display:flex; flex-direction:column; align-items:stretch">
  <button id="b-flex-stretch" class="blk">OK</button>
  <input id="ib-flex-stretch" type="button" value="OK" class="blk">
</div>

<div class="box" style="display:flex; flex-direction:column; align-items:flex-start">
  <button id="b-flex-start" class="blk">OK</button>
  <input id="ib-flex-start" type="button" value="OK" class="blk">
</div>

<div class="box" style="display:grid; justify-items:stretch">
  <button id="b-grid-stretch" class="blk">OK</button>
  <input id="ib-grid-stretch" type="button" value="OK" class="blk">
</div>

<div class="box" style="display:grid; justify-items:start">
  <button id="b-grid-start" class="blk">OK</button>
  <input id="ib-grid-start" type="button" value="OK" class="blk">
</div>

<div class="box" style="position:relative; height:120px">
  <button id="b-abs" class="blk" style="position:absolute; left:0">OK</button>
  <button id="b-abs-lr" class="blk" style="position:absolute; left:0; right:0">OK</button>
  <input id="ib-abs" type="button" value="OK" class="blk" style="position:absolute; left:0; top:40px">
  <input id="ib-abs-lr" type="button" value="OK" class="blk" style="position:absolute; left:0; right:0; top:80px">
</div>

<div class="narrow">
  <button id="b-wrap" class="blk">long button label that should wrap across multiple lines</button>
</div>

<script>
var failed = 0;
function w(id) { return document.getElementById(id).getBoundingClientRect().width; }
function h(id) { return document.getElementById(id).getBoundingClientRect().height; }
function check(label, cond, detail) {
  if (cond) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': ' + detail);
    failed = 1;
  }
}

var refW = w('b-auto');
var refH = h('b-auto');
check('b-auto-shrinks', refW > 10 && refW < 100, 'w=' + refW);
check('ib-auto-shrinks', Math.abs(w('ib-auto') - refW) < 2, 'w=' + w('ib-auto') + ' ref=' + refW);
check('is-auto-shrinks', w('is-auto') > 20 && w('is-auto') < 120, 'w=' + w('is-auto'));
check('ir-auto-shrinks', w('ir-auto') > 20 && w('ir-auto') < 120, 'w=' + w('ir-auto'));
check('b-100', Math.abs(w('b-100') - 300) < 1, 'w=' + w('b-100'));
check('ib-100', Math.abs(w('ib-100') - 300) < 1, 'w=' + w('ib-100'));
check('b-minw', Math.abs(w('b-minw') - 200) < 1, 'w=' + w('b-minw'));
check('ib-minw', Math.abs(w('ib-minw') - 200) < 1, 'w=' + w('ib-minw'));
check('b-flowroot', Math.abs(w('b-flowroot') - refW) < 1, 'w=' + w('b-flowroot'));
check('b-li', Math.abs(w('b-li') - refW) < 1, 'w=' + w('b-li'));
check('ib-li', Math.abs(w('ib-li') - refW) < 2, 'w=' + w('ib-li'));
check('b-td', Math.abs(w('b-td') - refW) < 1, 'w=' + w('b-td'));
check('ib-td', Math.abs(w('ib-td') - refW) < 2, 'w=' + w('ib-td'));
check('b-cap', Math.abs(w('b-cap') - refW) < 1, 'w=' + w('b-cap'));
check('b-flex-stretch', Math.abs(w('b-flex-stretch') - 300) < 1, 'w=' + w('b-flex-stretch'));
check('ib-flex-stretch', Math.abs(w('ib-flex-stretch') - 300) < 1, 'w=' + w('ib-flex-stretch'));
check('b-flex-start', Math.abs(w('b-flex-start') - refW) < 1, 'w=' + w('b-flex-start'));
check('ib-flex-start', Math.abs(w('ib-flex-start') - refW) < 2, 'w=' + w('ib-flex-start'));
check('b-grid-stretch', Math.abs(w('b-grid-stretch') - 300) < 1, 'w=' + w('b-grid-stretch'));
check('ib-grid-stretch', Math.abs(w('ib-grid-stretch') - 300) < 1, 'w=' + w('ib-grid-stretch'));
check('b-grid-start', Math.abs(w('b-grid-start') - refW) < 1, 'w=' + w('b-grid-start'));
check('ib-grid-start', Math.abs(w('ib-grid-start') - refW) < 2, 'w=' + w('ib-grid-start'));
check('b-abs', Math.abs(w('b-abs') - refW) < 1, 'w=' + w('b-abs'));
check('b-abs-lr', Math.abs(w('b-abs-lr') - 300) < 1, 'w=' + w('b-abs-lr'));
check('ib-abs', Math.abs(w('ib-abs') - refW) < 2, 'w=' + w('ib-abs'));
check('ib-abs-lr', Math.abs(w('ib-abs-lr') - 300) < 1, 'w=' + w('ib-abs-lr'));
check('b-wrap', Math.abs(w('b-wrap') - 120) < 1 && h('b-wrap') > refH * 2, 'w=' + w('b-wrap') + ' h=' + h('b-wrap'));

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
