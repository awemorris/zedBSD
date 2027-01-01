#!/bin/sh
# Verifies calc-size() where it is equal to another value: a calculation of the size alone is the basis, one without the size is a calc(),
# and one of a length is that length calculated.  One from a size of the content is not taken, so that the declaration before it holds.
# The expected values are what Chromium 156 gives (it takes the last kind too, which is not compared with it).
# Last line: browser-calc-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-calc-size-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-calc-size-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-calc-size.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0;font:0/0 sans-serif}
i{display:inline-block;width:40px;height:10px}
p{margin:0}
.c{width:240px;height:100px}
</style><div id=root></div>
<script>
var root=document.getElementById('root');
['calc-size(auto, size)','calc-size( max-content , size )','CALC-SIZE(min-content,size)','calc-size(fit-content, size)','calc-size(auto, 30px)','calc-size(any, 30px)','calc-size(auto, 50%)','calc-size(any, 10px + 20%)','calc-size(50%, size / 2)','calc-size(100px, size + 10px)','calc-size(100px, max(size, 120px) - size / 4)','calc-size(calc(20px + 10%), size * 2)','calc-size(30px, size)','calc-size(calc-size(auto, size), size)','calc-size(size, 1px)','calc-size(any, size)','calc-size(auto)','calc-size(auto, )','calc-size(, 1px)','calc-size()','calc-size(none, 1px)','calc-size(auto, size) 1px','calc-size(auto, 3)'].forEach(function(value){
['width','height','min-width','max-width','max-height','flex-basis','margin-left'].forEach(function(property){
root.innerHTML='<div class=c style="'+(property==='flex-basis'?'display:flex':'')+'"><p style="'+property+':70px;'+property+':'+value+'">'+'<i></i> '.repeat(8)+'</p></div>';
var p=root.querySelector('p');
console.log('CASE '+property+' '+value+' = '+p.offsetLeft+' '+p.offsetWidth+'x'+p.offsetHeight+' '+CSS.supports(property,value));
})});
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE width calc-size(auto, size) = 0 240x20 true
CASE height calc-size(auto, size) = 0 240x20 true
CASE min-width calc-size(auto, size) = 0 240x20 true
CASE max-width calc-size(auto, size) = 0 70x80 false
CASE max-height calc-size(auto, size) = 0 240x20 false
CASE flex-basis calc-size(auto, size) = 0 240x100 true
CASE margin-left calc-size(auto, size) = 70 170x20 false
CASE width calc-size( max-content , size ) = 0 320x10 true
CASE height calc-size( max-content , size ) = 0 240x20 true
CASE min-width calc-size( max-content , size ) = 0 320x10 true
CASE max-width calc-size( max-content , size ) = 0 240x20 true
CASE max-height calc-size( max-content , size ) = 0 240x20 true
CASE flex-basis calc-size( max-content , size ) = 0 240x100 true
CASE margin-left calc-size( max-content , size ) = 70 170x20 false
CASE width CALC-SIZE(min-content,size) = 0 40x80 true
CASE height CALC-SIZE(min-content,size) = 0 240x20 true
CASE min-width CALC-SIZE(min-content,size) = 0 240x20 true
CASE max-width CALC-SIZE(min-content,size) = 0 40x80 true
CASE max-height CALC-SIZE(min-content,size) = 0 240x20 true
CASE flex-basis CALC-SIZE(min-content,size) = 0 40x100 true
CASE margin-left CALC-SIZE(min-content,size) = 70 170x20 false
CASE width calc-size(fit-content, size) = 0 240x20 true
CASE height calc-size(fit-content, size) = 0 240x20 true
CASE min-width calc-size(fit-content, size) = 0 240x20 true
CASE max-width calc-size(fit-content, size) = 0 240x20 true
CASE max-height calc-size(fit-content, size) = 0 240x20 true
CASE flex-basis calc-size(fit-content, size) = 0 240x100 true
CASE margin-left calc-size(fit-content, size) = 70 170x20 false
CASE width calc-size(auto, 30px) = 0 30x80 true
CASE height calc-size(auto, 30px) = 0 240x30 true
CASE min-width calc-size(auto, 30px) = 0 240x20 true
CASE max-width calc-size(auto, 30px) = 0 70x80 false
CASE max-height calc-size(auto, 30px) = 0 240x20 false
CASE flex-basis calc-size(auto, 30px) = 0 40x100 true
CASE margin-left calc-size(auto, 30px) = 70 170x20 false
CASE width calc-size(any, 30px) = 0 30x80 true
CASE height calc-size(any, 30px) = 0 240x30 true
CASE min-width calc-size(any, 30px) = 0 240x20 true
CASE max-width calc-size(any, 30px) = 0 30x80 true
CASE max-height calc-size(any, 30px) = 0 240x20 true
CASE flex-basis calc-size(any, 30px) = 0 40x100 true
CASE margin-left calc-size(any, 30px) = 70 170x20 false
CASE width calc-size(auto, 50%) = 0 120x30 true
CASE height calc-size(auto, 50%) = 0 240x50 true
CASE min-width calc-size(auto, 50%) = 0 240x20 true
CASE max-width calc-size(auto, 50%) = 0 70x80 false
CASE max-height calc-size(auto, 50%) = 0 240x20 false
CASE flex-basis calc-size(auto, 50%) = 0 120x100 true
CASE margin-left calc-size(auto, 50%) = 70 170x20 false
CASE width calc-size(any, 10px + 20%) = 0 58x80 true
CASE height calc-size(any, 10px + 20%) = 0 240x30 true
CASE min-width calc-size(any, 10px + 20%) = 0 240x20 true
CASE max-width calc-size(any, 10px + 20%) = 0 58x80 true
CASE max-height calc-size(any, 10px + 20%) = 0 240x20 true
CASE flex-basis calc-size(any, 10px + 20%) = 0 58x100 true
CASE margin-left calc-size(any, 10px + 20%) = 70 170x20 false
CASE width calc-size(50%, size / 2) = 0 60x80 true
CASE height calc-size(50%, size / 2) = 0 240x25 true
CASE min-width calc-size(50%, size / 2) = 0 240x20 true
CASE max-width calc-size(50%, size / 2) = 0 60x80 true
CASE max-height calc-size(50%, size / 2) = 0 240x20 true
CASE flex-basis calc-size(50%, size / 2) = 0 60x100 true
CASE margin-left calc-size(50%, size / 2) = 70 170x20 false
CASE width calc-size(100px, size + 10px) = 0 110x40 true
CASE height calc-size(100px, size + 10px) = 0 240x110 true
CASE min-width calc-size(100px, size + 10px) = 0 240x20 true
CASE max-width calc-size(100px, size + 10px) = 0 110x40 true
CASE max-height calc-size(100px, size + 10px) = 0 240x20 true
CASE flex-basis calc-size(100px, size + 10px) = 0 110x100 true
CASE margin-left calc-size(100px, size + 10px) = 70 170x20 false
CASE width calc-size(100px, max(size, 120px) - size / 4) = 0 95x40 true
CASE height calc-size(100px, max(size, 120px) - size / 4) = 0 240x95 true
CASE min-width calc-size(100px, max(size, 120px) - size / 4) = 0 240x20 true
CASE max-width calc-size(100px, max(size, 120px) - size / 4) = 0 95x40 true
CASE max-height calc-size(100px, max(size, 120px) - size / 4) = 0 240x20 true
CASE flex-basis calc-size(100px, max(size, 120px) - size / 4) = 0 95x100 true
CASE margin-left calc-size(100px, max(size, 120px) - size / 4) = 70 170x20 false
CASE width calc-size(calc(20px + 10%), size * 2) = 0 88x40 true
CASE height calc-size(calc(20px + 10%), size * 2) = 0 240x60 true
CASE min-width calc-size(calc(20px + 10%), size * 2) = 0 240x20 true
CASE max-width calc-size(calc(20px + 10%), size * 2) = 0 88x40 true
CASE max-height calc-size(calc(20px + 10%), size * 2) = 0 240x20 true
CASE flex-basis calc-size(calc(20px + 10%), size * 2) = 0 88x100 true
CASE margin-left calc-size(calc(20px + 10%), size * 2) = 70 170x20 false
CASE width calc-size(30px, size) = 0 30x80 true
CASE height calc-size(30px, size) = 0 240x30 true
CASE min-width calc-size(30px, size) = 0 240x20 true
CASE max-width calc-size(30px, size) = 0 30x80 true
CASE max-height calc-size(30px, size) = 0 240x20 true
CASE flex-basis calc-size(30px, size) = 0 40x100 true
CASE margin-left calc-size(30px, size) = 70 170x20 false
CASE width calc-size(calc-size(auto, size), size) = 0 240x20 true
CASE height calc-size(calc-size(auto, size), size) = 0 240x20 true
CASE min-width calc-size(calc-size(auto, size), size) = 0 240x20 true
CASE max-width calc-size(calc-size(auto, size), size) = 0 70x80 false
CASE max-height calc-size(calc-size(auto, size), size) = 0 240x20 false
CASE flex-basis calc-size(calc-size(auto, size), size) = 0 240x100 true
CASE margin-left calc-size(calc-size(auto, size), size) = 70 170x20 false
CASE width calc-size(size, 1px) = 0 70x80 false
CASE height calc-size(size, 1px) = 0 240x70 false
CASE min-width calc-size(size, 1px) = 0 240x20 false
CASE max-width calc-size(size, 1px) = 0 70x80 false
CASE max-height calc-size(size, 1px) = 0 240x20 false
CASE flex-basis calc-size(size, 1px) = 0 70x100 false
CASE margin-left calc-size(size, 1px) = 70 170x20 false
CASE width calc-size(any, size) = 0 70x80 false
CASE height calc-size(any, size) = 0 240x70 false
CASE min-width calc-size(any, size) = 0 240x20 false
CASE max-width calc-size(any, size) = 0 70x80 false
CASE max-height calc-size(any, size) = 0 240x20 false
CASE flex-basis calc-size(any, size) = 0 70x100 false
CASE margin-left calc-size(any, size) = 70 170x20 false
CASE width calc-size(auto) = 0 70x80 false
CASE height calc-size(auto) = 0 240x70 false
CASE min-width calc-size(auto) = 0 240x20 false
CASE max-width calc-size(auto) = 0 70x80 false
CASE max-height calc-size(auto) = 0 240x20 false
CASE flex-basis calc-size(auto) = 0 70x100 false
CASE margin-left calc-size(auto) = 70 170x20 false
CASE width calc-size(auto, ) = 0 70x80 false
CASE height calc-size(auto, ) = 0 240x70 false
CASE min-width calc-size(auto, ) = 0 240x20 false
CASE max-width calc-size(auto, ) = 0 70x80 false
CASE max-height calc-size(auto, ) = 0 240x20 false
CASE flex-basis calc-size(auto, ) = 0 70x100 false
CASE margin-left calc-size(auto, ) = 70 170x20 false
CASE width calc-size(, 1px) = 0 70x80 false
CASE height calc-size(, 1px) = 0 240x70 false
CASE min-width calc-size(, 1px) = 0 240x20 false
CASE max-width calc-size(, 1px) = 0 70x80 false
CASE max-height calc-size(, 1px) = 0 240x20 false
CASE flex-basis calc-size(, 1px) = 0 70x100 false
CASE margin-left calc-size(, 1px) = 70 170x20 false
CASE width calc-size() = 0 70x80 false
CASE height calc-size() = 0 240x70 false
CASE min-width calc-size() = 0 240x20 false
CASE max-width calc-size() = 0 70x80 false
CASE max-height calc-size() = 0 240x20 false
CASE flex-basis calc-size() = 0 70x100 false
CASE margin-left calc-size() = 70 170x20 false
CASE width calc-size(none, 1px) = 0 70x80 false
CASE height calc-size(none, 1px) = 0 240x70 false
CASE min-width calc-size(none, 1px) = 0 240x20 false
CASE max-width calc-size(none, 1px) = 0 70x80 false
CASE max-height calc-size(none, 1px) = 0 240x20 false
CASE flex-basis calc-size(none, 1px) = 0 70x100 false
CASE margin-left calc-size(none, 1px) = 70 170x20 false
CASE width calc-size(auto, size) 1px = 0 70x80 false
CASE height calc-size(auto, size) 1px = 0 240x70 false
CASE min-width calc-size(auto, size) 1px = 0 240x20 false
CASE max-width calc-size(auto, size) 1px = 0 70x80 false
CASE max-height calc-size(auto, size) 1px = 0 240x20 false
CASE flex-basis calc-size(auto, size) 1px = 0 70x100 false
CASE margin-left calc-size(auto, size) 1px = 70 170x20 false
CASE width calc-size(auto, 3) = 0 70x80 false
CASE height calc-size(auto, 3) = 0 240x70 false
CASE min-width calc-size(auto, 3) = 0 240x20 false
CASE max-width calc-size(auto, 3) = 0 70x80 false
CASE max-height calc-size(auto, 3) = 0 240x20 false
CASE flex-basis calc-size(auto, 3) = 0 70x100 false
CASE margin-left calc-size(auto, 3) = 70 170x20 false
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-calc-size-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-calc-size-host-test: FAIL"
exit 1
