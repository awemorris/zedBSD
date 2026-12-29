#!/bin/sh
# Checks display: inline list-item and inline flow-root list-item: the computed value, the marker drawn at the start of
# the inline box (inside, whatever list-style-position says), the list-item counter, and what blockifying makes of it.
# Last line: browser-inline-list-item-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-list-item-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-inline-list-item-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-inline-list-item.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-list-item</title>
<style>
body{margin:0;font:20px/20px monospace}
.i{display:inline list-item}
.f{display:inline flow-root list-item}
.d{list-style:decimal}
.n{list-style:none}
#before::before{content:"b";display:inline list-item;list-style:decimal}
</style>
<p style="margin:0"><span id="plain">ab</span></p>
<p style="margin:0"><span class="i" id="disc">ab</span></p>
<p style="margin:0"><span class="i d" id="one">ab</span><span class="i d" id="two">ab</span></p>
<p style="margin:0"><span class="f" id="root">ab</span></p>
<p style="margin:0"><span class="i n" id="none">ab</span></p>
<p style="margin:0"><span class="i" style="list-style-position:outside" id="outside">ab</span></p>
<ol style="margin:0"><li class="i" id="li">ab</li><li id="next">cd</li></ol>
<p style="margin:0" id="before">x</p>
<div style="display:flex"><span class="i" id="flexed">ab</span></div>
<span class="i" style="float:left" id="floated">ab</span>
<span class="f" style="position:absolute;top:400px" id="absolute">ab</span>
<span class="i" style="clear:both" id="change">ab</span>
<script>
const $ = id => document.getElementById(id);
const width = id => Math.round($(id).getBoundingClientRect().width);
const display = (id, pseudo) => getComputedStyle($(id), pseudo).display;
const plain = width('plain');
for (const id of ['disc', 'root', 'none', 'li', 'flexed', 'floated', 'absolute'])
	console.log('IL ' + id + ' ' + display(id));
console.log('IL before ' + display('before', '::before'));
// A bullet and a space are two characters of the monospace font: the box is as wide as four.
for (const id of ['disc', 'root', 'outside'])
	console.log('IL ' + id + '-width ' + (width(id) === plain * 2));
console.log('IL none-width ' + (width('none') === plain));
// "1. " is three characters; the second span counts 2.
console.log('IL one-width ' + Math.round(width('one') / plain * 2));
console.log('IL two-width ' + Math.round(width('two') / plain * 2));
console.log('IL same-line ' + ($('one').getBoundingClientRect().top === $('two').getBoundingClientRect().top));
console.log('IL text ' + JSON.stringify($('disc').textContent));
// A class change takes the marker away and gives it back.
$('change').className = '';
console.log('IL change-off ' + (width('change') === plain));
$('change').className = 'i';
console.log('IL change-on ' + (width('change') === plain * 2));
console.log('IL supports ' + CSS.supports('display', 'list-item inline flow-root'));
$('plain').style.display = 'list-item inline';
console.log('IL specified ' + $('plain').style.display);
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'IL .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
IL disc inline list-item
IL root inline flow-root list-item
IL none inline list-item
IL li inline list-item
IL flexed list-item
IL floated list-item
IL absolute flow-root list-item
IL before inline list-item
IL disc-width true
IL root-width true
IL outside-width true
IL none-width true
IL one-width 5
IL two-width 5
IL same-line true
IL text "ab"
IL change-off true
IL change-on true
IL supports true
IL specified inline list-item
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# The li counts itself: the item after it is numbered 2.
timeout 60 "$browser" --dump=layout --width=600 --height=800 "$work/page.html" > "$work/layout" 2>&1
grep -q '"2\."' "$work/layout" || { echo "no \"2.\" marker on the second item"; failed=1; }
grep -q 'text 0\.00 w 24\.00 20px "1\."' "$work/layout" || { echo "no inline \"1.\" marker at the start of the box"; failed=1; }

if [ $failed -eq 0 ]; then
	echo "browser-inline-list-item-host-test: PASS"
	exit 0
fi
echo "browser-inline-list-item-host-test: FAIL"
exit 1
