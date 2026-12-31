#!/bin/sh
# Verifies the widths that a box takes from its content where a percentage inside is of that very width: an item of a flex row that does not
# shrink breaks its lines in the narrowest width of the row, a maximum in percent does not cut a width given or made of the content, and an
# item of a grid counts for the width its keyword stands for.  The boxes are of fixed sizes, so no font matters.
# The expected values are what Chromium 156 gives.
# Last line: browser-cyclic-percent-widths-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cyclic-percent-widths-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-cyclic-percent-widths-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-cyclic-percent-widths.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
*{box-sizing:border-box}
body{margin:0;font:0/0 sans-serif}
i{display:inline-block;width:40px;height:10px}
p{margin:0}
.c{width:240px;height:160px}
</style><div id=root></div>
<script>
var out=[],root=document.getElementById('root');
function words(n){return '<i></i> '.repeat(n)}
function measure(name,outer,middle,inner,count){
 root.innerHTML='<div class=c><div style="'+outer+'">'+(middle===null?'':'<div style="'+middle+'">')+'<p style="'+inner+'">'+words(count)+'</p>'+(middle===null?'':'</div>')+'</div></div>';
 var sizes=[].map.call(root.querySelectorAll('.c *:not(i)'),function(e){return e.offsetWidth+'x'+e.offsetHeight});
 console.log('CASE '+name+' = '+sizes.join(' '));
}
/* An item that does not shrink, in a row that is an item itself or is as wide as its content. */
[['grid','display:grid'],['flex','display:flex'],['fit','width:fit-content']].forEach(function(o){
[['row','display:flex'],['wrap','display:flex;flex-wrap:wrap']].forEach(function(m){
[['whole','width:100%;flex-shrink:0'],['none','width:100%;flex:none'],['half','width:50%;flex-shrink:0'],['basis','flex:0 0 100%'],['maximum','max-width:100%;flex-shrink:0'],['bare','flex-shrink:0']].forEach(function(i){
measure(o[0]+' '+m[0]+' '+i[0],o[1],m[1],i[1],12);
})})});
/* The narrowest width of a row by the basis and the factors of its item. */
['flex:none','flex:0 0 60px','flex:0 1 60px','flex:1 0 200px','flex:1 1 200px','flex:0 0 200px;max-width:80px','width:200px;flex:0 0 60px','width:50%;flex:none','width:max-content;flex:none'].forEach(function(i){
measure('narrowest '+i,'display:flex;width:min-content',null,i,4);
measure('narrowest wrap '+i,'display:flex;flex-wrap:wrap;width:min-content',null,i,4);
});
/* A width with a limit in percent, in a box as wide as its content. */
[['fit','width:fit-content'],['float','float:left'],['narrowest','width:min-content'],['grid','display:grid;justify-content:start'],['inline grid','display:inline-grid'],['flex','display:inline-flex']].forEach(function(o){
[['block',''],['flex','display:flex;']].forEach(function(m){
[['widest','width:max-content;max-width:100%'],['widest half','width:max-content;max-width:50%'],['narrowest','width:min-content;min-width:100%'],['pixels','width:120px;max-width:100%'],['calc','width:max-content;max-width:calc(100% - 20px)'],['keyword','width:min-content']].forEach(function(i){
measure(o[0]+' > '+m[0]+' '+i[0],o[1],m[1]+i[1],'',12);
})})});
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE grid row whole = 240x20 240x20 240x20
CASE grid row none = 240x20 240x20 240x20
CASE grid row half = 240x40 240x40 120x40
CASE grid row basis = 240x20 240x20 240x20
CASE grid row maximum = 240x20 240x20 240x20
CASE grid row bare = 240x10 240x10 480x10
CASE grid wrap whole = 240x20 240x20 240x20
CASE grid wrap none = 240x20 240x20 240x20
CASE grid wrap half = 240x40 240x40 120x40
CASE grid wrap basis = 240x20 240x20 240x20
CASE grid wrap maximum = 240x20 240x20 240x20
CASE grid wrap bare = 240x10 240x10 480x10
CASE flex row whole = 240x20 240x20 240x20
CASE flex row none = 240x20 240x20 240x20
CASE flex row half = 240x40 240x40 120x40
CASE flex row basis = 240x20 240x20 240x20
CASE flex row maximum = 240x20 240x20 240x20
CASE flex row bare = 240x10 240x10 480x10
CASE flex wrap whole = 240x20 240x20 240x20
CASE flex wrap none = 240x20 240x20 240x20
CASE flex wrap half = 240x40 240x40 120x40
CASE flex wrap basis = 240x20 240x20 240x20
CASE flex wrap maximum = 240x20 240x20 240x20
CASE flex wrap bare = 240x10 240x10 480x10
CASE fit row whole = 240x20 240x20 240x20
CASE fit row none = 240x20 240x20 240x20
CASE fit row half = 240x40 240x40 120x40
CASE fit row basis = 240x20 240x20 240x20
CASE fit row maximum = 240x20 240x20 240x20
CASE fit row bare = 240x10 240x10 480x10
CASE fit wrap whole = 240x20 240x20 240x20
CASE fit wrap none = 240x20 240x20 240x20
CASE fit wrap half = 240x40 240x40 120x40
CASE fit wrap basis = 240x20 240x20 240x20
CASE fit wrap maximum = 240x20 240x20 240x20
CASE fit wrap bare = 240x10 240x10 480x10
CASE narrowest flex:none = 40x10 160x10
CASE narrowest wrap flex:none = 40x10 160x10
CASE narrowest flex:0 0 60px = 60x40 60x40
CASE narrowest wrap flex:0 0 60px = 40x40 60x40
CASE narrowest flex:0 1 60px = 40x40 40x40
CASE narrowest wrap flex:0 1 60px = 40x40 40x40
CASE narrowest flex:1 0 200px = 200x10 200x10
CASE narrowest wrap flex:1 0 200px = 40x10 200x10
CASE narrowest flex:1 1 200px = 40x40 40x40
CASE narrowest wrap flex:1 1 200px = 40x40 40x40
CASE narrowest flex:0 0 200px;max-width:80px = 80x20 80x20
CASE narrowest wrap flex:0 0 200px;max-width:80px = 40x20 80x20
CASE narrowest width:200px;flex:0 0 60px = 60x40 60x40
CASE narrowest wrap width:200px;flex:0 0 60px = 200x40 60x40
CASE narrowest width:50%;flex:none = 40x40 20x40
CASE narrowest wrap width:50%;flex:none = 40x40 20x40
CASE narrowest width:max-content;flex:none = 160x10 160x10
CASE narrowest wrap width:max-content;flex:none = 160x10 160x10
CASE fit > block widest = 480x10 480x10 480x10
CASE fit > block widest half = 480x20 240x20 240x20
CASE fit > block narrowest = 40x120 40x120 40x120
CASE fit > block pixels = 120x40 120x40 120x40
CASE fit > block calc = 480x20 460x20 460x20
CASE fit > block keyword = 40x120 40x120 40x120
CASE fit > flex widest = 480x10 480x10 480x10
CASE fit > flex widest half = 480x20 240x20 240x20
CASE fit > flex narrowest = 40x120 40x120 40x120
CASE fit > flex pixels = 120x40 120x40 120x40
CASE fit > flex calc = 480x20 460x20 460x20
CASE fit > flex keyword = 40x120 40x120 40x120
CASE float > block widest = 480x10 480x10 480x10
CASE float > block widest half = 480x20 240x20 240x20
CASE float > block narrowest = 40x120 40x120 40x120
CASE float > block pixels = 120x40 120x40 120x40
CASE float > block calc = 480x20 460x20 460x20
CASE float > block keyword = 40x120 40x120 40x120
CASE float > flex widest = 480x10 480x10 480x10
CASE float > flex widest half = 480x20 240x20 240x20
CASE float > flex narrowest = 40x120 40x120 40x120
CASE float > flex pixels = 120x40 120x40 120x40
CASE float > flex calc = 480x20 460x20 460x20
CASE float > flex keyword = 40x120 40x120 40x120
CASE narrowest > block widest = 480x10 480x10 480x10
CASE narrowest > block widest half = 480x20 240x20 240x20
CASE narrowest > block narrowest = 40x120 40x120 40x120
CASE narrowest > block pixels = 120x40 120x40 120x40
CASE narrowest > block calc = 480x20 460x20 460x20
CASE narrowest > block keyword = 40x120 40x120 40x120
CASE narrowest > flex widest = 480x10 480x10 480x10
CASE narrowest > flex widest half = 480x20 240x20 240x20
CASE narrowest > flex narrowest = 40x120 40x120 40x120
CASE narrowest > flex pixels = 120x40 120x40 120x40
CASE narrowest > flex calc = 480x20 460x20 460x20
CASE narrowest > flex keyword = 40x120 40x120 40x120
CASE grid > block widest = 240x10 480x10 480x10
CASE grid > block widest half = 240x20 240x20 240x20
CASE grid > block narrowest = 240x120 40x120 40x120
CASE grid > block pixels = 240x40 120x40 120x40
CASE grid > block calc = 240x20 460x20 460x20
CASE grid > block keyword = 240x120 40x120 40x120
CASE grid > flex widest = 240x10 480x10 480x10
CASE grid > flex widest half = 240x20 240x20 240x20
CASE grid > flex narrowest = 240x120 40x120 40x120
CASE grid > flex pixels = 240x40 120x40 120x40
CASE grid > flex calc = 240x20 460x20 460x20
CASE grid > flex keyword = 240x120 40x120 40x120
CASE inline grid > block widest = 480x10 480x10 480x10
CASE inline grid > block widest half = 480x20 240x20 240x20
CASE inline grid > block narrowest = 40x120 40x120 40x120
CASE inline grid > block pixels = 120x40 120x40 120x40
CASE inline grid > block calc = 480x20 460x20 460x20
CASE inline grid > block keyword = 40x120 40x120 40x120
CASE inline grid > flex widest = 480x10 480x10 480x10
CASE inline grid > flex widest half = 480x20 240x20 240x20
CASE inline grid > flex narrowest = 40x120 40x120 40x120
CASE inline grid > flex pixels = 120x40 120x40 120x40
CASE inline grid > flex calc = 480x20 460x20 460x20
CASE inline grid > flex keyword = 40x120 40x120 40x120
CASE flex > block widest = 480x10 480x10 480x10
CASE flex > block widest half = 480x20 240x20 240x20
CASE flex > block narrowest = 40x120 40x120 40x120
CASE flex > block pixels = 120x40 120x40 120x40
CASE flex > block calc = 480x20 460x20 460x20
CASE flex > block keyword = 40x120 40x120 40x120
CASE flex > flex widest = 480x10 480x10 480x10
CASE flex > flex widest half = 480x20 240x20 240x20
CASE flex > flex narrowest = 40x120 40x120 40x120
CASE flex > flex pixels = 120x40 120x40 120x40
CASE flex > flex calc = 480x20 460x20 460x20
CASE flex > flex keyword = 40x120 40x120 40x120
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-cyclic-percent-widths-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-cyclic-percent-widths-host-test: FAIL"
exit 1
