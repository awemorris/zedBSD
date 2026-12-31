#!/bin/sh
# Verifies the limits of an item that are sizes of its content (max-height: min-content, min-width: max-content and the like): one that
# stretches in a flex row or in a grid's area, or that grows in a column, stops at the height of its content, a grid's item and its column
# keep to the widths of the content, and a picture takes them from its own size and ratio.  The boxes are of fixed sizes, so no font matters.
# The expected values are what Chromium 156 gives.
# Last line: browser-content-limits-stretched-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-limits-stretched-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-content-limits-stretched-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-content-limits-stretched.XXXXXX") || exit 1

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
var root=document.getElementById('root');
var words='<p>'+'<i></i> '.repeat(6)+'</p>';
var keys=['min-content','max-content','fit-content'];
function measure(name,html){
 root.innerHTML='<div class=c>'+html+'</div>';
 var sizes=[].map.call(root.querySelectorAll('.c *:not(i)'),function(e){return e.offsetWidth+'x'+e.offsetHeight});
 console.log('CASE '+name+' = '+sizes.join(' '));
}
/* A box of six words that would be higher, or lower, than its content. */
[['row','display:flex;height:120px'],['tall row','display:flex;min-height:120px'],['wrap','display:flex;flex-wrap:wrap;height:120px'],['column','display:flex;flex-direction:column;height:120px'],['grid','display:grid;height:120px'],['grid rows','display:grid;grid-template-rows:100px'],['block','']].forEach(function(o){
keys.forEach(function(k){
[['most','max-height:'+k],['most grown','flex:1;max-height:'+k],['most of the whole','height:100%;max-height:'+k],['least','height:5px;min-height:'+k]].forEach(function(s){
[['block',''],['row','display:flex;'],['column','display:flex;flex-direction:column;']].forEach(function(t){
/* The height of a flex row that is given holds against its content's in Chromium. */
if(t[0]==='row'&&/whole|least/.test(s[0]))return;
measure([o[0],k,s[0],t[0]].join(' '),'<div style="'+o[1]+'"><div style="'+t[1]+s[1]+'">'+words+'</div></div>');
})})})});
/* The widths of a grid's item and of its columns. */
[['one','display:grid'],['two','display:grid;grid-template-columns:auto auto'],['start','display:grid;justify-content:start'],['narrowest','display:grid;grid-template-columns:min-content']].forEach(function(o){
keys.forEach(function(k){
[['widest','max-width:'+k],['widest given','width:200px;max-width:'+k],['narrow','width:10px;min-width:'+k],['least','min-width:'+k]].forEach(function(s){
measure('grid '+o[0]+' '+k+' '+s[0],'<div style="'+o[1]+'"><div style="'+s[1]+'">'+words+'</div><p style="height:30px"></p></div>');
})})});
/* A picture of 40 by 20. */
keys.forEach(function(k){
['max-width:K','width:100%;max-width:K','width:200px;max-width:K','width:200px;height:50px;max-width:K','height:50px;max-width:K','max-height:K','height:100px;max-height:K','width:100px;height:100px;max-height:K','width:100px;max-height:K','min-width:K','width:10px;min-width:K','width:10px;height:50px;min-width:K','height:5px;min-height:K','width:100px;height:5px;min-height:K','width:100%;max-width:K;max-height:10px','min-width:K;max-width:20px'].forEach(function(c){
c=c.replace(/K/g,k);
measure('picture '+c,'<canvas width=40 height=20 style="'+c+'"></canvas>');
measure('picture floated '+c,'<div style="float:left"><canvas width=40 height=20 style="'+c+'"></canvas></div>');
})});
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE row min-content most block = 240x120 240x10 240x10
CASE row min-content most row = 240x120 240x120 240x120
CASE row min-content most column = 240x120 240x10 240x10
CASE row min-content most grown block = 240x120 240x10 240x10
CASE row min-content most grown row = 240x120 240x120 240x120
CASE row min-content most grown column = 240x120 240x10 240x10
CASE row min-content most of the whole block = 240x120 240x10 240x10
CASE row min-content most of the whole column = 240x120 240x10 240x10
CASE row min-content least block = 240x120 240x10 240x10
CASE row min-content least column = 240x120 240x10 240x10
CASE row max-content most block = 240x120 240x10 240x10
CASE row max-content most row = 240x120 240x120 240x120
CASE row max-content most column = 240x120 240x10 240x10
CASE row max-content most grown block = 240x120 240x10 240x10
CASE row max-content most grown row = 240x120 240x120 240x120
CASE row max-content most grown column = 240x120 240x10 240x10
CASE row max-content most of the whole block = 240x120 240x10 240x10
CASE row max-content most of the whole column = 240x120 240x10 240x10
CASE row max-content least block = 240x120 240x10 240x10
CASE row max-content least column = 240x120 240x10 240x10
CASE row fit-content most block = 240x120 240x10 240x10
CASE row fit-content most row = 240x120 240x120 240x120
CASE row fit-content most column = 240x120 240x10 240x10
CASE row fit-content most grown block = 240x120 240x10 240x10
CASE row fit-content most grown row = 240x120 240x120 240x120
CASE row fit-content most grown column = 240x120 240x10 240x10
CASE row fit-content most of the whole block = 240x120 240x10 240x10
CASE row fit-content most of the whole column = 240x120 240x10 240x10
CASE row fit-content least block = 240x120 240x10 240x10
CASE row fit-content least column = 240x120 240x10 240x10
CASE tall row min-content most block = 240x120 240x10 240x10
CASE tall row min-content most row = 240x120 240x120 240x120
CASE tall row min-content most column = 240x120 240x10 240x10
CASE tall row min-content most grown block = 240x120 240x10 240x10
CASE tall row min-content most grown row = 240x120 240x120 240x120
CASE tall row min-content most grown column = 240x120 240x10 240x10
CASE tall row min-content most of the whole block = 240x120 240x10 240x10
CASE tall row min-content most of the whole column = 240x120 240x10 240x10
CASE tall row min-content least block = 240x120 240x10 240x10
CASE tall row min-content least column = 240x120 240x10 240x10
CASE tall row max-content most block = 240x120 240x10 240x10
CASE tall row max-content most row = 240x120 240x120 240x120
CASE tall row max-content most column = 240x120 240x10 240x10
CASE tall row max-content most grown block = 240x120 240x10 240x10
CASE tall row max-content most grown row = 240x120 240x120 240x120
CASE tall row max-content most grown column = 240x120 240x10 240x10
CASE tall row max-content most of the whole block = 240x120 240x10 240x10
CASE tall row max-content most of the whole column = 240x120 240x10 240x10
CASE tall row max-content least block = 240x120 240x10 240x10
CASE tall row max-content least column = 240x120 240x10 240x10
CASE tall row fit-content most block = 240x120 240x10 240x10
CASE tall row fit-content most row = 240x120 240x120 240x120
CASE tall row fit-content most column = 240x120 240x10 240x10
CASE tall row fit-content most grown block = 240x120 240x10 240x10
CASE tall row fit-content most grown row = 240x120 240x120 240x120
CASE tall row fit-content most grown column = 240x120 240x10 240x10
CASE tall row fit-content most of the whole block = 240x120 240x10 240x10
CASE tall row fit-content most of the whole column = 240x120 240x10 240x10
CASE tall row fit-content least block = 240x120 240x10 240x10
CASE tall row fit-content least column = 240x120 240x10 240x10
CASE wrap min-content most block = 240x120 240x10 240x10
CASE wrap min-content most row = 240x120 240x120 240x120
CASE wrap min-content most column = 240x120 240x10 240x10
CASE wrap min-content most grown block = 240x120 240x10 240x10
CASE wrap min-content most grown row = 240x120 240x120 240x120
CASE wrap min-content most grown column = 240x120 240x10 240x10
CASE wrap min-content most of the whole block = 240x120 240x10 240x10
CASE wrap min-content most of the whole column = 240x120 240x10 240x10
CASE wrap min-content least block = 240x120 240x10 240x10
CASE wrap min-content least column = 240x120 240x10 240x10
CASE wrap max-content most block = 240x120 240x10 240x10
CASE wrap max-content most row = 240x120 240x120 240x120
CASE wrap max-content most column = 240x120 240x10 240x10
CASE wrap max-content most grown block = 240x120 240x10 240x10
CASE wrap max-content most grown row = 240x120 240x120 240x120
CASE wrap max-content most grown column = 240x120 240x10 240x10
CASE wrap max-content most of the whole block = 240x120 240x10 240x10
CASE wrap max-content most of the whole column = 240x120 240x10 240x10
CASE wrap max-content least block = 240x120 240x10 240x10
CASE wrap max-content least column = 240x120 240x10 240x10
CASE wrap fit-content most block = 240x120 240x10 240x10
CASE wrap fit-content most row = 240x120 240x120 240x120
CASE wrap fit-content most column = 240x120 240x10 240x10
CASE wrap fit-content most grown block = 240x120 240x10 240x10
CASE wrap fit-content most grown row = 240x120 240x120 240x120
CASE wrap fit-content most grown column = 240x120 240x10 240x10
CASE wrap fit-content most of the whole block = 240x120 240x10 240x10
CASE wrap fit-content most of the whole column = 240x120 240x10 240x10
CASE wrap fit-content least block = 240x120 240x10 240x10
CASE wrap fit-content least column = 240x120 240x10 240x10
CASE column min-content most block = 240x120 240x10 240x10
CASE column min-content most row = 240x120 240x10 240x10
CASE column min-content most column = 240x120 240x10 240x10
CASE column min-content most grown block = 240x120 240x10 240x10
CASE column min-content most grown row = 240x120 240x10 240x10
CASE column min-content most grown column = 240x120 240x10 240x10
CASE column min-content most of the whole block = 240x120 240x10 240x10
CASE column min-content most of the whole column = 240x120 240x10 240x10
CASE column min-content least block = 240x120 240x10 240x10
CASE column min-content least column = 240x120 240x10 240x10
CASE column max-content most block = 240x120 240x10 240x10
CASE column max-content most row = 240x120 240x10 240x10
CASE column max-content most column = 240x120 240x10 240x10
CASE column max-content most grown block = 240x120 240x10 240x10
CASE column max-content most grown row = 240x120 240x10 240x10
CASE column max-content most grown column = 240x120 240x10 240x10
CASE column max-content most of the whole block = 240x120 240x10 240x10
CASE column max-content most of the whole column = 240x120 240x10 240x10
CASE column max-content least block = 240x120 240x10 240x10
CASE column max-content least column = 240x120 240x10 240x10
CASE column fit-content most block = 240x120 240x10 240x10
CASE column fit-content most row = 240x120 240x10 240x10
CASE column fit-content most column = 240x120 240x10 240x10
CASE column fit-content most grown block = 240x120 240x10 240x10
CASE column fit-content most grown row = 240x120 240x10 240x10
CASE column fit-content most grown column = 240x120 240x10 240x10
CASE column fit-content most of the whole block = 240x120 240x10 240x10
CASE column fit-content most of the whole column = 240x120 240x10 240x10
CASE column fit-content least block = 240x120 240x10 240x10
CASE column fit-content least column = 240x120 240x10 240x10
CASE grid min-content most block = 240x120 240x10 240x10
CASE grid min-content most row = 240x120 240x120 240x120
CASE grid min-content most column = 240x120 240x10 240x10
CASE grid min-content most grown block = 240x120 240x10 240x10
CASE grid min-content most grown row = 240x120 240x120 240x120
CASE grid min-content most grown column = 240x120 240x10 240x10
CASE grid min-content most of the whole block = 240x120 240x10 240x10
CASE grid min-content most of the whole column = 240x120 240x10 240x10
CASE grid min-content least block = 240x120 240x10 240x10
CASE grid min-content least column = 240x120 240x10 240x10
CASE grid max-content most block = 240x120 240x10 240x10
CASE grid max-content most row = 240x120 240x120 240x120
CASE grid max-content most column = 240x120 240x10 240x10
CASE grid max-content most grown block = 240x120 240x10 240x10
CASE grid max-content most grown row = 240x120 240x120 240x120
CASE grid max-content most grown column = 240x120 240x10 240x10
CASE grid max-content most of the whole block = 240x120 240x10 240x10
CASE grid max-content most of the whole column = 240x120 240x10 240x10
CASE grid max-content least block = 240x120 240x10 240x10
CASE grid max-content least column = 240x120 240x10 240x10
CASE grid fit-content most block = 240x120 240x10 240x10
CASE grid fit-content most row = 240x120 240x120 240x120
CASE grid fit-content most column = 240x120 240x10 240x10
CASE grid fit-content most grown block = 240x120 240x10 240x10
CASE grid fit-content most grown row = 240x120 240x120 240x120
CASE grid fit-content most grown column = 240x120 240x10 240x10
CASE grid fit-content most of the whole block = 240x120 240x10 240x10
CASE grid fit-content most of the whole column = 240x120 240x10 240x10
CASE grid fit-content least block = 240x120 240x10 240x10
CASE grid fit-content least column = 240x120 240x10 240x10
CASE grid rows min-content most block = 240x100 240x10 240x10
CASE grid rows min-content most row = 240x100 240x100 240x100
CASE grid rows min-content most column = 240x100 240x10 240x10
CASE grid rows min-content most grown block = 240x100 240x10 240x10
CASE grid rows min-content most grown row = 240x100 240x100 240x100
CASE grid rows min-content most grown column = 240x100 240x10 240x10
CASE grid rows min-content most of the whole block = 240x100 240x10 240x10
CASE grid rows min-content most of the whole column = 240x100 240x10 240x10
CASE grid rows min-content least block = 240x100 240x10 240x10
CASE grid rows min-content least column = 240x100 240x10 240x10
CASE grid rows max-content most block = 240x100 240x10 240x10
CASE grid rows max-content most row = 240x100 240x100 240x100
CASE grid rows max-content most column = 240x100 240x10 240x10
CASE grid rows max-content most grown block = 240x100 240x10 240x10
CASE grid rows max-content most grown row = 240x100 240x100 240x100
CASE grid rows max-content most grown column = 240x100 240x10 240x10
CASE grid rows max-content most of the whole block = 240x100 240x10 240x10
CASE grid rows max-content most of the whole column = 240x100 240x10 240x10
CASE grid rows max-content least block = 240x100 240x10 240x10
CASE grid rows max-content least column = 240x100 240x10 240x10
CASE grid rows fit-content most block = 240x100 240x10 240x10
CASE grid rows fit-content most row = 240x100 240x100 240x100
CASE grid rows fit-content most column = 240x100 240x10 240x10
CASE grid rows fit-content most grown block = 240x100 240x10 240x10
CASE grid rows fit-content most grown row = 240x100 240x100 240x100
CASE grid rows fit-content most grown column = 240x100 240x10 240x10
CASE grid rows fit-content most of the whole block = 240x100 240x10 240x10
CASE grid rows fit-content most of the whole column = 240x100 240x10 240x10
CASE grid rows fit-content least block = 240x100 240x10 240x10
CASE grid rows fit-content least column = 240x100 240x10 240x10
CASE block min-content most block = 240x10 240x10 240x10
CASE block min-content most row = 240x10 240x10 240x10
CASE block min-content most column = 240x10 240x10 240x10
CASE block min-content most grown block = 240x10 240x10 240x10
CASE block min-content most grown row = 240x10 240x10 240x10
CASE block min-content most grown column = 240x10 240x10 240x10
CASE block min-content most of the whole block = 240x10 240x10 240x10
CASE block min-content most of the whole column = 240x10 240x10 240x10
CASE block min-content least block = 240x10 240x10 240x10
CASE block min-content least column = 240x10 240x10 240x10
CASE block max-content most block = 240x10 240x10 240x10
CASE block max-content most row = 240x10 240x10 240x10
CASE block max-content most column = 240x10 240x10 240x10
CASE block max-content most grown block = 240x10 240x10 240x10
CASE block max-content most grown row = 240x10 240x10 240x10
CASE block max-content most grown column = 240x10 240x10 240x10
CASE block max-content most of the whole block = 240x10 240x10 240x10
CASE block max-content most of the whole column = 240x10 240x10 240x10
CASE block max-content least block = 240x10 240x10 240x10
CASE block max-content least column = 240x10 240x10 240x10
CASE block fit-content most block = 240x10 240x10 240x10
CASE block fit-content most row = 240x10 240x10 240x10
CASE block fit-content most column = 240x10 240x10 240x10
CASE block fit-content most grown block = 240x10 240x10 240x10
CASE block fit-content most grown row = 240x10 240x10 240x10
CASE block fit-content most grown column = 240x10 240x10 240x10
CASE block fit-content most of the whole block = 240x10 240x10 240x10
CASE block fit-content most of the whole column = 240x10 240x10 240x10
CASE block fit-content least block = 240x10 240x10 240x10
CASE block fit-content least column = 240x10 240x10 240x10
CASE grid one min-content widest = 240x90 40x60 40x60 240x30
CASE grid one min-content widest given = 240x90 40x60 40x60 240x30
CASE grid one min-content narrow = 240x90 40x60 40x60 240x30
CASE grid one min-content least = 240x40 240x10 240x10 240x30
CASE grid one max-content widest = 240x40 240x10 240x10 240x30
CASE grid one max-content widest given = 240x50 200x20 200x20 240x30
CASE grid one max-content narrow = 240x40 240x10 240x10 240x30
CASE grid one max-content least = 240x40 240x10 240x10 240x30
CASE grid one fit-content widest = 240x40 240x10 240x10 240x30
CASE grid one fit-content widest given = 240x50 200x20 200x20 240x30
CASE grid one fit-content narrow = 240x40 240x10 240x10 240x30
CASE grid one fit-content least = 240x40 240x10 240x10 240x30
CASE grid two min-content widest = 240x60 40x60 40x60 100x30
CASE grid two min-content widest given = 240x60 40x60 40x60 100x30
CASE grid two min-content narrow = 240x60 40x60 40x60 100x30
CASE grid two min-content least = 240x30 240x30 240x10 0x30
CASE grid two max-content widest = 240x30 240x30 240x10 0x30
CASE grid two max-content widest given = 240x30 200x30 200x20 20x30
CASE grid two max-content narrow = 240x30 240x30 240x10 0x30
CASE grid two max-content least = 240x30 240x30 240x10 0x30
CASE grid two fit-content widest = 240x30 240x30 240x10 0x30
CASE grid two fit-content widest given = 240x30 200x30 200x20 20x30
CASE grid two fit-content narrow = 240x30 240x30 240x10 0x30
CASE grid two fit-content least = 240x30 240x30 240x10 0x30
CASE grid start min-content widest = 240x90 40x60 40x60 40x30
CASE grid start min-content widest given = 240x90 40x60 40x60 40x30
CASE grid start min-content narrow = 240x90 40x60 40x60 40x30
CASE grid start min-content least = 240x40 240x10 240x10 240x30
CASE grid start max-content widest = 240x40 240x10 240x10 240x30
CASE grid start max-content widest given = 240x50 200x20 200x20 200x30
CASE grid start max-content narrow = 240x40 240x10 240x10 240x30
CASE grid start max-content least = 240x40 240x10 240x10 240x30
CASE grid start fit-content widest = 240x40 240x10 240x10 240x30
CASE grid start fit-content widest given = 240x50 200x20 200x20 200x30
CASE grid start fit-content narrow = 240x40 240x10 240x10 240x30
CASE grid start fit-content least = 240x40 240x10 240x10 240x30
CASE grid narrowest min-content widest = 240x90 40x60 40x60 40x30
CASE grid narrowest min-content widest given = 240x90 40x60 40x60 40x30
CASE grid narrowest min-content narrow = 240x90 40x60 40x60 40x30
CASE grid narrowest min-content least = 240x90 40x60 40x60 40x30
CASE grid narrowest max-content widest = 240x90 40x60 40x60 40x30
CASE grid narrowest max-content widest given = 240x50 200x20 200x20 200x30
CASE grid narrowest max-content narrow = 240x40 240x10 240x10 240x30
CASE grid narrowest max-content least = 240x40 240x10 240x10 240x30
CASE grid narrowest fit-content widest = 240x90 40x60 40x60 40x30
CASE grid narrowest fit-content widest given = 240x90 40x60 40x60 40x30
CASE grid narrowest fit-content narrow = 240x90 40x60 40x60 40x30
CASE grid narrowest fit-content least = 240x90 40x60 40x60 40x30
CASE picture max-width:min-content = 40x20
CASE picture floated max-width:min-content = 40x20 40x20
CASE picture width:100%;max-width:min-content = 40x20
CASE picture floated width:100%;max-width:min-content = 40x20 40x20
CASE picture width:200px;max-width:min-content = 40x20
CASE picture floated width:200px;max-width:min-content = 40x20 40x20
CASE picture width:200px;height:50px;max-width:min-content = 100x50
CASE picture floated width:200px;height:50px;max-width:min-content = 100x50 100x50
CASE picture height:50px;max-width:min-content = 100x50
CASE picture floated height:50px;max-width:min-content = 100x50 100x50
CASE picture max-height:min-content = 40x20
CASE picture floated max-height:min-content = 40x20 40x20
CASE picture height:100px;max-height:min-content = 40x20
CASE picture floated height:100px;max-height:min-content = 40x20 40x20
CASE picture width:100px;height:100px;max-height:min-content = 100x50
CASE picture floated width:100px;height:100px;max-height:min-content = 100x50 100x50
CASE picture width:100px;max-height:min-content = 100x50
CASE picture floated width:100px;max-height:min-content = 100x50 100x50
CASE picture min-width:min-content = 40x20
CASE picture floated min-width:min-content = 40x20 40x20
CASE picture width:10px;min-width:min-content = 40x20
CASE picture floated width:10px;min-width:min-content = 40x20 40x20
CASE picture width:10px;height:50px;min-width:min-content = 100x50
CASE picture floated width:10px;height:50px;min-width:min-content = 100x50 100x50
CASE picture height:5px;min-height:min-content = 40x20
CASE picture floated height:5px;min-height:min-content = 40x20 40x20
CASE picture width:100px;height:5px;min-height:min-content = 100x50
CASE picture floated width:100px;height:5px;min-height:min-content = 100x50 100x50
CASE picture width:100%;max-width:min-content;max-height:10px = 20x10
CASE picture floated width:100%;max-width:min-content;max-height:10px = 20x10 20x10
CASE picture min-width:min-content;max-width:20px = 40x20
CASE picture floated min-width:min-content;max-width:20px = 40x20 40x20
CASE picture max-width:max-content = 40x20
CASE picture floated max-width:max-content = 40x20 40x20
CASE picture width:100%;max-width:max-content = 40x20
CASE picture floated width:100%;max-width:max-content = 40x20 40x20
CASE picture width:200px;max-width:max-content = 40x20
CASE picture floated width:200px;max-width:max-content = 40x20 40x20
CASE picture width:200px;height:50px;max-width:max-content = 100x50
CASE picture floated width:200px;height:50px;max-width:max-content = 100x50 100x50
CASE picture height:50px;max-width:max-content = 100x50
CASE picture floated height:50px;max-width:max-content = 100x50 100x50
CASE picture max-height:max-content = 40x20
CASE picture floated max-height:max-content = 40x20 40x20
CASE picture height:100px;max-height:max-content = 40x20
CASE picture floated height:100px;max-height:max-content = 40x20 40x20
CASE picture width:100px;height:100px;max-height:max-content = 100x50
CASE picture floated width:100px;height:100px;max-height:max-content = 100x50 100x50
CASE picture width:100px;max-height:max-content = 100x50
CASE picture floated width:100px;max-height:max-content = 100x50 100x50
CASE picture min-width:max-content = 40x20
CASE picture floated min-width:max-content = 40x20 40x20
CASE picture width:10px;min-width:max-content = 40x20
CASE picture floated width:10px;min-width:max-content = 40x20 40x20
CASE picture width:10px;height:50px;min-width:max-content = 100x50
CASE picture floated width:10px;height:50px;min-width:max-content = 100x50 100x50
CASE picture height:5px;min-height:max-content = 40x20
CASE picture floated height:5px;min-height:max-content = 40x20 40x20
CASE picture width:100px;height:5px;min-height:max-content = 100x50
CASE picture floated width:100px;height:5px;min-height:max-content = 100x50 100x50
CASE picture width:100%;max-width:max-content;max-height:10px = 20x10
CASE picture floated width:100%;max-width:max-content;max-height:10px = 20x10 20x10
CASE picture min-width:max-content;max-width:20px = 40x20
CASE picture floated min-width:max-content;max-width:20px = 40x20 40x20
CASE picture max-width:fit-content = 40x20
CASE picture floated max-width:fit-content = 40x20 40x20
CASE picture width:100%;max-width:fit-content = 40x20
CASE picture floated width:100%;max-width:fit-content = 40x20 40x20
CASE picture width:200px;max-width:fit-content = 40x20
CASE picture floated width:200px;max-width:fit-content = 40x20 40x20
CASE picture width:200px;height:50px;max-width:fit-content = 100x50
CASE picture floated width:200px;height:50px;max-width:fit-content = 100x50 100x50
CASE picture height:50px;max-width:fit-content = 100x50
CASE picture floated height:50px;max-width:fit-content = 100x50 100x50
CASE picture max-height:fit-content = 40x20
CASE picture floated max-height:fit-content = 40x20 40x20
CASE picture height:100px;max-height:fit-content = 40x20
CASE picture floated height:100px;max-height:fit-content = 40x20 40x20
CASE picture width:100px;height:100px;max-height:fit-content = 100x50
CASE picture floated width:100px;height:100px;max-height:fit-content = 100x50 100x50
CASE picture width:100px;max-height:fit-content = 100x50
CASE picture floated width:100px;max-height:fit-content = 100x50 100x50
CASE picture min-width:fit-content = 40x20
CASE picture floated min-width:fit-content = 40x20 40x20
CASE picture width:10px;min-width:fit-content = 40x20
CASE picture floated width:10px;min-width:fit-content = 40x20 40x20
CASE picture width:10px;height:50px;min-width:fit-content = 100x50
CASE picture floated width:10px;height:50px;min-width:fit-content = 100x50 100x50
CASE picture height:5px;min-height:fit-content = 40x20
CASE picture floated height:5px;min-height:fit-content = 40x20 40x20
CASE picture width:100px;height:5px;min-height:fit-content = 100x50
CASE picture floated width:100px;height:5px;min-height:fit-content = 100x50 100x50
CASE picture width:100%;max-width:fit-content;max-height:10px = 20x10
CASE picture floated width:100%;max-width:fit-content;max-height:10px = 20x10 20x10
CASE picture min-width:fit-content;max-width:20px = 40x20
CASE picture floated min-width:fit-content;max-width:20px = 40x20 40x20
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-content-limits-stretched-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-content-limits-stretched-host-test: FAIL"
exit 1
