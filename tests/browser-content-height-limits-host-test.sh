#!/bin/sh
# Verifies that a min-height or a max-height of min-content, max-content or fit-content holds a box to the height of its content: a block, an
# inline-block, a float, a positioned box, a flex or a grid container and an item of one, also when the content arrives later.
# The expected values are what Chromium 156 gives.
# Last line: browser-content-height-limits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-height-limits-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-content-height-limits-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-content-height-limits.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
*{box-sizing:border-box}
.c{position:relative;width:140px;height:110px}
.t{overflow:hidden}
p{margin:0;height:40px}
</style><div id=root></div>
<script>
var cases=[
 ['block none','height:0;min-height:K'],
 ['block thin','height:4px;min-height:K'],
 ['block taller','height:60px;min-height:K'],
 ['block frame','height:4px;padding:3px;border:1px solid;min-height:K'],
 ['content-box','box-sizing:content-box;height:4px;padding:3px;min-height:K'],
 ['percent height','height:10%;min-height:K'],
 ['under a maximum','max-height:10px;min-height:K'],
 ['maximum','height:80px;max-height:K'],
 ['maximum of a shorter','height:10px;max-height:K'],
 ['maximum and minimum','height:80px;min-height:60px;max-height:K'],
 ['inline-block','display:inline-block;height:0;min-height:K'],
 ['float','float:left;height:0;min-height:K'],
 ['positioned','position:absolute;height:0;min-height:K'],
 ['flex row','display:flex;height:0;min-height:K'],
 ['flex column','display:flex;flex-direction:column;height:0;min-height:K'],
 ['flex column taller','display:flex;flex-direction:column;height:70px;min-height:K'],
 ['flex column maximum','display:flex;flex-direction:column;height:70px;max-height:K'],
 ['grid','display:grid;height:0;min-height:K'],
 ['contained','contain:size;height:4px;min-height:K'],
 ['ratio','width:50px;aspect-ratio:5;min-height:K'],
 ['in a flex row','height:0;min-height:K','display:flex'],
 ['in a flex column','height:0;min-height:K','display:flex;flex-direction:column'],
 ['in a grid','height:0;min-height:K','display:grid']
];
var keys=['min-content','max-content','fit-content'],boxes=[];
cases.forEach(function(q){keys.forEach(function(k){[0,1].forEach(function(late){
 var c=document.createElement('div'),w=document.createElement('div'),t=document.createElement('div');
 c.className='c';t.className='t';t.style.cssText=q[1].replace('K',k);w.style.cssText=q[2]||'height:100px';
 w.append(t);c.append(w);document.getElementById('root').append(c);
 if(!late)t.append(document.createElement('p'));
 boxes.push([q[0],t,late]);
})})});
document.body.offsetHeight;
boxes.forEach(function(b){if(b[2])b[1].append(document.createElement('p'))});
cases.forEach(function(q){
 var seen={};
 boxes.forEach(function(b){if(b[0]===q[0])seen[b[1].offsetHeight+' (content '+b[1].firstChild.offsetHeight+')']=1});
 console.log('CASE '+q[0]+' = '+Object.keys(seen).join(' / '));
});
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE block none = 40 (content 40)
CASE block thin = 40 (content 40)
CASE block taller = 60 (content 40)
CASE block frame = 48 (content 40)
CASE content-box = 46 (content 40)
CASE percent height = 40 (content 40)
CASE under a maximum = 40 (content 40)
CASE maximum = 40 (content 40)
CASE maximum of a shorter = 10 (content 40)
CASE maximum and minimum = 60 (content 40)
CASE inline-block = 40 (content 40)
CASE float = 40 (content 40)
CASE positioned = 40 (content 40)
CASE flex row = 40 (content 40)
CASE flex column = 40 (content 40)
CASE flex column taller = 70 (content 40)
CASE flex column maximum = 40 (content 40)
CASE grid = 40 (content 40)
CASE contained = 4 (content 40)
CASE ratio = 10 (content 40)
CASE in a flex row = 40 (content 40)
CASE in a flex column = 40 (content 40)
CASE in a grid = 40 (content 40)
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-content-height-limits-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-content-height-limits-host-test: FAIL"
exit 1
