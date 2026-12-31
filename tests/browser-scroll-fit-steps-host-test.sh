#!/bin/sh
# Verifies that a box scrolled to its end, which grows a part of a pixel at a time until all of its content fits, is back at the start and
# reports no more to scroll over than its content.
# The expected values are what Chromium 156 gives.
# Last line: browser-scroll-fit-steps-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-fit-steps-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-scroll-fit-steps-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-scroll-fit-steps.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0}
.outer{width:100px;overflow:auto}
.inner{width:50px}
</style><div id=root></div>
<script>
var root=document.getElementById('root');
function frame(){return new Promise(function(done){requestAnimationFrame(function(){requestAnimationFrame(done)})})}
/* Scrolls to the end, gives the box each height in turn (again scrolling to its end when asked), and tells where it is after each. */
async function measure(name,inner,heights,again){
 root.innerHTML='<div class=outer style="height:30px"><div class=inner style="height:'+inner+'px"></div></div>';
 var outer=root.firstChild,places=[];
 outer.scrollTop=1e6;
 for(var height of heights){
  outer.style.height=height+'px';
  if(again)outer.scrollTop=1e6;
  await frame();
  places.push(Math.round(outer.scrollTop)+'/'+outer.scrollHeight+'/'+outer.clientHeight);
 }
 console.log('CASE '+name+' = '+places.join(' '));
}
(async function(){
await measure('last part',100,[99.3,100]);
await measure('small part',100,[99.8,100]);
await measure('steps',100,[97.2,97.9,98.6,99.3,100]);
await measure('steps again to the end',100,[97.2,97.9,98.6,99.3,100],1);
await measure('past the content',100,[99.3,120]);
await measure('content of a part',100.6,[99.9,100.6]);
await measure('grown on',100,[99.3,100,130]);
await measure('half way',200,[99.3,150.6,150.9]);
})();
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE last part = 1/100/99 0/100/100
CASE small part = 0/100/100 0/100/100
CASE steps = 3/100/97 2/100/98 1/100/99 1/100/99 0/100/100
CASE steps again to the end = 3/100/97 2/100/98 1/100/99 1/100/99 0/100/100
CASE past the content = 1/100/99 0/120/120
CASE content of a part = 1/101/100 0/101/101
CASE grown on = 1/100/99 0/100/100 0/130/130
CASE half way = 101/200/99 49/200/151 49/200/151
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=2500 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-scroll-fit-steps-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-scroll-fit-steps-host-test: FAIL"
exit 1
