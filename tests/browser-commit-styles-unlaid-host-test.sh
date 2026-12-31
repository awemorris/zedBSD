#!/bin/sh
# Verifies that commitStyles() writes the values as they are before the layout: an auto height stays auto, so that the box grows with what is
# added to it later, and a percentage or a keyword stays one, while the tracks of a grid are the ones the layout gave them.
# The expected values are what Chromium 156 gives.
# Last line: browser-commit-styles-unlaid-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-commit-styles-unlaid-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-commit-styles-unlaid-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-commit-styles-unlaid.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0}
#box{width:200px}
#box p{margin:0;height:100px}
</style><div id=box><p></p></div>
<script>
var box=document.getElementById('box');
/* Writes the value an animation has at its half and at its end. */
[['height','0px','auto'],['height','0px','50%'],['height','0px','100px'],['height','auto','100px'],['height','0px','max-content'],['width','0px','auto'],['width','0px','50%'],['width','0px','200px'],['width','0px','calc(50% + 10px)'],['maxHeight','0px','50%'],['flexBasis','0px','auto'],['lineHeight','10px','normal'],['fontSize','10px','20px'],['zIndex','auto','3'],['opacity','0','1'],['transform','none','translate(10px, 5%) rotate(45deg)'],['color','red','blue'],['gridTemplateRows','0fr','1fr']].forEach(function(c){
 [.5,1].forEach(function(at){
  var frame={},animation;
  frame[c[0]]=[c[1],c[2]];
  box.removeAttribute('style');
  if(c[0]==='gridTemplateRows')box.style.display='grid';
  animation=box.animate(frame,{duration:100,fill:'forwards'});
  animation.pause();
  animation.currentTime=100*at;
  animation.commitStyles();
  animation.cancel();
  console.log('CASE '+c.join(' ')+' at '+at+' = '+box.getAttribute('style'));
 });
});
/* A box opened to its whole height holds what comes later. */
box.removeAttribute('style');
var opened=box.animate({height:['0px','auto']},{duration:100,fill:'forwards'});
opened.finish();
opened.commitStyles();
opened.cancel();
box.appendChild(document.createElement('p'));
console.log('CASE opened, then filled = '+box.offsetHeight);
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE height 0px auto at 0.5 = height: auto;
CASE height 0px auto at 1 = height: auto;
CASE height 0px 50% at 0.5 = height: 25%;
CASE height 0px 50% at 1 = height: 50%;
CASE height 0px 100px at 0.5 = height: 50px;
CASE height 0px 100px at 1 = height: 100px;
CASE height auto 100px at 0.5 = height: 100px;
CASE height auto 100px at 1 = height: 100px;
CASE height 0px max-content at 0.5 = height: max-content;
CASE height 0px max-content at 1 = height: max-content;
CASE width 0px auto at 0.5 = width: auto;
CASE width 0px auto at 1 = width: auto;
CASE width 0px 50% at 0.5 = width: 25%;
CASE width 0px 50% at 1 = width: 50%;
CASE width 0px 200px at 0.5 = width: 100px;
CASE width 0px 200px at 1 = width: 200px;
CASE width 0px calc(50% + 10px) at 0.5 = width: calc(25% + 5px);
CASE width 0px calc(50% + 10px) at 1 = width: calc(50% + 10px);
CASE maxHeight 0px 50% at 0.5 = max-height: 25%;
CASE maxHeight 0px 50% at 1 = max-height: 50%;
CASE flexBasis 0px auto at 0.5 = flex-basis: auto;
CASE flexBasis 0px auto at 1 = flex-basis: auto;
CASE lineHeight 10px normal at 0.5 = line-height: normal;
CASE lineHeight 10px normal at 1 = line-height: normal;
CASE fontSize 10px 20px at 0.5 = font-size: 15px;
CASE fontSize 10px 20px at 1 = font-size: 20px;
CASE zIndex auto 3 at 0.5 = z-index: 3;
CASE zIndex auto 3 at 1 = z-index: 3;
CASE opacity 0 1 at 0.5 = opacity: 0.5;
CASE opacity 0 1 at 1 = opacity: 1;
CASE transform none translate(10px, 5%) rotate(45deg) at 0.5 = transform: translate(5px, 2.5%) rotate(22.5deg);
CASE transform none translate(10px, 5%) rotate(45deg) at 1 = transform: translate(10px, 5%) rotate(45deg);
CASE color red blue at 0.5 = color: rgb(128, 0, 128);
CASE color red blue at 1 = color: rgb(0, 0, 255);
CASE gridTemplateRows 0fr 1fr at 0.5 = display: grid; grid-template-rows: 100px;
CASE gridTemplateRows 0fr 1fr at 1 = display: grid; grid-template-rows: 100px;
CASE opened, then filled = 200
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-commit-styles-unlaid-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-commit-styles-unlaid-host-test: FAIL"
exit 1
