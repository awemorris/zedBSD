#!/bin/sh
# Verifies iterationStart, where in its iterations a script's animation begins: what it shows (in the style and in the layout), its progress
# and its iteration at each time, and that one with a delay shows its start, or nothing, until it begins and then moves on from there.
# The expected values are what Chromium 156 gives.
# Last line: browser-animation-iteration-start-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-iteration-start-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-animation-iteration-start-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-animation-iteration-start.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0}
div{position:absolute;width:10px;height:10px}
</style>
<script>
function make(timing){
 var box=document.body.appendChild(document.createElement('div'));
 return {box:box,animation:box.animate({marginLeft:['0px','100px']},timing)};
}
function shown(made){
 var timing=made.animation.effect.getComputedTiming();
 return [getComputedStyle(made.box).marginLeft,made.box.getBoundingClientRect().left,timing.progress,timing.currentIteration].map(function(v){return v===null?'none':Math.round(parseFloat(v)*100)/100}).join(' ');
}
/* Held at a time. */
var held=[];
onload=function(){
[0,.25,1,1.5,2.75].forEach(function(start){
[['once',{duration:100}],['there and back',{duration:100,iterations:2,direction:'alternate'}],['back, one and a half',{duration:100,iterations:1.5,direction:'reverse'}],['delayed and filled',{duration:100,delay:50,fill:'both'}],['delayed',{duration:100,delay:50}],['endless',{duration:100,delay:50,iterations:Infinity}],['ahead',{duration:100,delay:-30,direction:'alternate-reverse',iterations:3,fill:'forwards'}]].forEach(function(kind){
[0,25,50,60,130,170,300].forEach(function(at){
 var made=make(Object.assign({iterationStart:start},kind[1]));
 made.animation.pause();
 made.animation.currentTime=at;
 held.push(['start '+start+' '+kind[0]+' at '+at,made]);
})})});
[-1,NaN,Infinity].forEach(function(start){
 var name='made';
 try{make({duration:100,iterationStart:start})}catch(error){name=error.name}
 console.log('CASE start '+start+' = '+name);
});
/* Running: each is looked at before its delay is over and after it. */
var running=[['filled',make({duration:2000,delay:700,iterationStart:.5,fill:'backwards'})],['not filled',make({duration:2000,delay:700,iterationStart:.5})]];
running.push(['backwards',make({duration:2000,delay:700,iterationStart:.5,fill:'backwards'})]);
running[2][1].animation.currentTime=1000;
running[2][1].animation.playbackRate=-1;
function look(when){
 running.forEach(function(entry){
  var at=entry[1].animation.currentTime,left=entry[1].box.getBoundingClientRect().left,want=at<700?(entry[0]==='not filled'?0:50):50+(at-700)/20;
  console.log('CASE running '+entry[0]+' '+when+' = '+(at<700?'waits':'runs')+' '+(Math.abs(left-want)<8?'in its place':'at '+left+' and not '+want));
 });
}
setTimeout(function(){
 held.forEach(function(entry){console.log('CASE '+entry[0]+' = '+shown(entry[1]))});
 look('first');
},200);
setTimeout(function(){look('later')},1200);
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE start -1 = TypeError
CASE start NaN = TypeError
CASE start Infinity = TypeError
CASE start 0 once at 0 = 0 0 0 0
CASE start 0 once at 25 = 25 25 0.25 0
CASE start 0 once at 50 = 50 50 0.5 0
CASE start 0 once at 60 = 60 60 0.6 0
CASE start 0 once at 130 = 0 0 none none
CASE start 0 once at 170 = 0 0 none none
CASE start 0 once at 300 = 0 0 none none
CASE start 0 there and back at 0 = 0 0 0 0
CASE start 0 there and back at 25 = 25 25 0.25 0
CASE start 0 there and back at 50 = 50 50 0.5 0
CASE start 0 there and back at 60 = 60 60 0.6 0
CASE start 0 there and back at 130 = 70 70 0.7 1
CASE start 0 there and back at 170 = 30 30 0.3 1
CASE start 0 there and back at 300 = 0 0 none none
CASE start 0 back, one and a half at 0 = 100 100 1 0
CASE start 0 back, one and a half at 25 = 75 75 0.75 0
CASE start 0 back, one and a half at 50 = 50 50 0.5 0
CASE start 0 back, one and a half at 60 = 40 40 0.4 0
CASE start 0 back, one and a half at 130 = 70 70 0.7 1
CASE start 0 back, one and a half at 170 = 0 0 none none
CASE start 0 back, one and a half at 300 = 0 0 none none
CASE start 0 delayed and filled at 0 = 0 0 0 0
CASE start 0 delayed and filled at 25 = 0 0 0 0
CASE start 0 delayed and filled at 50 = 0 0 0 0
CASE start 0 delayed and filled at 60 = 10 10 0.1 0
CASE start 0 delayed and filled at 130 = 80 80 0.8 0
CASE start 0 delayed and filled at 170 = 100 100 1 0
CASE start 0 delayed and filled at 300 = 100 100 1 0
CASE start 0 delayed at 0 = 0 0 none none
CASE start 0 delayed at 25 = 0 0 none none
CASE start 0 delayed at 50 = 0 0 0 0
CASE start 0 delayed at 60 = 10 10 0.1 0
CASE start 0 delayed at 130 = 80 80 0.8 0
CASE start 0 delayed at 170 = 0 0 none none
CASE start 0 delayed at 300 = 0 0 none none
CASE start 0 endless at 0 = 0 0 none none
CASE start 0 endless at 25 = 0 0 none none
CASE start 0 endless at 50 = 0 0 0 0
CASE start 0 endless at 60 = 10 10 0.1 0
CASE start 0 endless at 130 = 80 80 0.8 0
CASE start 0 endless at 170 = 20 20 0.2 1
CASE start 0 endless at 300 = 50 50 0.5 2
CASE start 0 ahead at 0 = 70 70 0.7 0
CASE start 0 ahead at 25 = 45 45 0.45 0
CASE start 0 ahead at 50 = 20 20 0.2 0
CASE start 0 ahead at 60 = 10 10 0.1 0
CASE start 0 ahead at 130 = 60 60 0.6 1
CASE start 0 ahead at 170 = 100 100 1 2
CASE start 0 ahead at 300 = 0 0 0 2
CASE start 0.25 once at 0 = 25 25 0.25 0
CASE start 0.25 once at 25 = 50 50 0.5 0
CASE start 0.25 once at 50 = 75 75 0.75 0
CASE start 0.25 once at 60 = 85 85 0.85 0
CASE start 0.25 once at 130 = 0 0 none none
CASE start 0.25 once at 170 = 0 0 none none
CASE start 0.25 once at 300 = 0 0 none none
CASE start 0.25 there and back at 0 = 25 25 0.25 0
CASE start 0.25 there and back at 25 = 50 50 0.5 0
CASE start 0.25 there and back at 50 = 75 75 0.75 0
CASE start 0.25 there and back at 60 = 85 85 0.85 0
CASE start 0.25 there and back at 130 = 45 45 0.45 1
CASE start 0.25 there and back at 170 = 5 5 0.05 1
CASE start 0.25 there and back at 300 = 0 0 none none
CASE start 0.25 back, one and a half at 0 = 75 75 0.75 0
CASE start 0.25 back, one and a half at 25 = 50 50 0.5 0
CASE start 0.25 back, one and a half at 50 = 25 25 0.25 0
CASE start 0.25 back, one and a half at 60 = 15 15 0.15 0
CASE start 0.25 back, one and a half at 130 = 45 45 0.45 1
CASE start 0.25 back, one and a half at 170 = 0 0 none none
CASE start 0.25 back, one and a half at 300 = 0 0 none none
CASE start 0.25 delayed and filled at 0 = 25 25 0.25 0
CASE start 0.25 delayed and filled at 25 = 25 25 0.25 0
CASE start 0.25 delayed and filled at 50 = 25 25 0.25 0
CASE start 0.25 delayed and filled at 60 = 35 35 0.35 0
CASE start 0.25 delayed and filled at 130 = 5 5 0.05 1
CASE start 0.25 delayed and filled at 170 = 25 25 0.25 1
CASE start 0.25 delayed and filled at 300 = 25 25 0.25 1
CASE start 0.25 delayed at 0 = 0 0 none none
CASE start 0.25 delayed at 25 = 0 0 none none
CASE start 0.25 delayed at 50 = 25 25 0.25 0
CASE start 0.25 delayed at 60 = 35 35 0.35 0
CASE start 0.25 delayed at 130 = 5 5 0.05 1
CASE start 0.25 delayed at 170 = 0 0 none none
CASE start 0.25 delayed at 300 = 0 0 none none
CASE start 0.25 endless at 0 = 0 0 none none
CASE start 0.25 endless at 25 = 0 0 none none
CASE start 0.25 endless at 50 = 25 25 0.25 0
CASE start 0.25 endless at 60 = 35 35 0.35 0
CASE start 0.25 endless at 130 = 5 5 0.05 1
CASE start 0.25 endless at 170 = 45 45 0.45 1
CASE start 0.25 endless at 300 = 75 75 0.75 2
CASE start 0.25 ahead at 0 = 45 45 0.45 0
CASE start 0.25 ahead at 25 = 20 20 0.2 0
CASE start 0.25 ahead at 50 = 5 5 0.05 1
CASE start 0.25 ahead at 60 = 15 15 0.15 1
CASE start 0.25 ahead at 130 = 85 85 0.85 1
CASE start 0.25 ahead at 170 = 75 75 0.75 2
CASE start 0.25 ahead at 300 = 25 25 0.25 3
CASE start 1 once at 0 = 0 0 0 1
CASE start 1 once at 25 = 25 25 0.25 1
CASE start 1 once at 50 = 50 50 0.5 1
CASE start 1 once at 60 = 60 60 0.6 1
CASE start 1 once at 130 = 0 0 none none
CASE start 1 once at 170 = 0 0 none none
CASE start 1 once at 300 = 0 0 none none
CASE start 1 there and back at 0 = 100 100 1 1
CASE start 1 there and back at 25 = 75 75 0.75 1
CASE start 1 there and back at 50 = 50 50 0.5 1
CASE start 1 there and back at 60 = 40 40 0.4 1
CASE start 1 there and back at 130 = 30 30 0.3 2
CASE start 1 there and back at 170 = 70 70 0.7 2
CASE start 1 there and back at 300 = 0 0 none none
CASE start 1 back, one and a half at 0 = 100 100 1 1
CASE start 1 back, one and a half at 25 = 75 75 0.75 1
CASE start 1 back, one and a half at 50 = 50 50 0.5 1
CASE start 1 back, one and a half at 60 = 40 40 0.4 1
CASE start 1 back, one and a half at 130 = 70 70 0.7 2
CASE start 1 back, one and a half at 170 = 0 0 none none
CASE start 1 back, one and a half at 300 = 0 0 none none
CASE start 1 delayed and filled at 0 = 0 0 0 1
CASE start 1 delayed and filled at 25 = 0 0 0 1
CASE start 1 delayed and filled at 50 = 0 0 0 1
CASE start 1 delayed and filled at 60 = 10 10 0.1 1
CASE start 1 delayed and filled at 130 = 80 80 0.8 1
CASE start 1 delayed and filled at 170 = 100 100 1 1
CASE start 1 delayed and filled at 300 = 100 100 1 1
CASE start 1 delayed at 0 = 0 0 none none
CASE start 1 delayed at 25 = 0 0 none none
CASE start 1 delayed at 50 = 0 0 0 1
CASE start 1 delayed at 60 = 10 10 0.1 1
CASE start 1 delayed at 130 = 80 80 0.8 1
CASE start 1 delayed at 170 = 0 0 none none
CASE start 1 delayed at 300 = 0 0 none none
CASE start 1 endless at 0 = 0 0 none none
CASE start 1 endless at 25 = 0 0 none none
CASE start 1 endless at 50 = 0 0 0 1
CASE start 1 endless at 60 = 10 10 0.1 1
CASE start 1 endless at 130 = 80 80 0.8 1
CASE start 1 endless at 170 = 20 20 0.2 2
CASE start 1 endless at 300 = 50 50 0.5 3
CASE start 1 ahead at 0 = 30 30 0.3 1
CASE start 1 ahead at 25 = 55 55 0.55 1
CASE start 1 ahead at 50 = 80 80 0.8 1
CASE start 1 ahead at 60 = 90 90 0.9 1
CASE start 1 ahead at 130 = 40 40 0.4 2
CASE start 1 ahead at 170 = 0 0 0 3
CASE start 1 ahead at 300 = 100 100 1 3
CASE start 1.5 once at 0 = 50 50 0.5 1
CASE start 1.5 once at 25 = 75 75 0.75 1
CASE start 1.5 once at 50 = 0 0 0 2
CASE start 1.5 once at 60 = 10 10 0.1 2
CASE start 1.5 once at 130 = 0 0 none none
CASE start 1.5 once at 170 = 0 0 none none
CASE start 1.5 once at 300 = 0 0 none none
CASE start 1.5 there and back at 0 = 50 50 0.5 1
CASE start 1.5 there and back at 25 = 25 25 0.25 1
CASE start 1.5 there and back at 50 = 0 0 0 2
CASE start 1.5 there and back at 60 = 10 10 0.1 2
CASE start 1.5 there and back at 130 = 80 80 0.8 2
CASE start 1.5 there and back at 170 = 80 80 0.8 3
CASE start 1.5 there and back at 300 = 0 0 none none
CASE start 1.5 back, one and a half at 0 = 50 50 0.5 1
CASE start 1.5 back, one and a half at 25 = 25 25 0.25 1
CASE start 1.5 back, one and a half at 50 = 100 100 1 2
CASE start 1.5 back, one and a half at 60 = 90 90 0.9 2
CASE start 1.5 back, one and a half at 130 = 20 20 0.2 2
CASE start 1.5 back, one and a half at 170 = 0 0 none none
CASE start 1.5 back, one and a half at 300 = 0 0 none none
CASE start 1.5 delayed and filled at 0 = 50 50 0.5 1
CASE start 1.5 delayed and filled at 25 = 50 50 0.5 1
CASE start 1.5 delayed and filled at 50 = 50 50 0.5 1
CASE start 1.5 delayed and filled at 60 = 60 60 0.6 1
CASE start 1.5 delayed and filled at 130 = 30 30 0.3 2
CASE start 1.5 delayed and filled at 170 = 50 50 0.5 2
CASE start 1.5 delayed and filled at 300 = 50 50 0.5 2
CASE start 1.5 delayed at 0 = 0 0 none none
CASE start 1.5 delayed at 25 = 0 0 none none
CASE start 1.5 delayed at 50 = 50 50 0.5 1
CASE start 1.5 delayed at 60 = 60 60 0.6 1
CASE start 1.5 delayed at 130 = 30 30 0.3 2
CASE start 1.5 delayed at 170 = 0 0 none none
CASE start 1.5 delayed at 300 = 0 0 none none
CASE start 1.5 endless at 0 = 0 0 none none
CASE start 1.5 endless at 25 = 0 0 none none
CASE start 1.5 endless at 50 = 50 50 0.5 1
CASE start 1.5 endless at 60 = 60 60 0.6 1
CASE start 1.5 endless at 130 = 30 30 0.3 2
CASE start 1.5 endless at 170 = 70 70 0.7 2
CASE start 1.5 endless at 300 = 0 0 0 4
CASE start 1.5 ahead at 0 = 80 80 0.8 1
CASE start 1.5 ahead at 25 = 95 95 0.95 2
CASE start 1.5 ahead at 50 = 70 70 0.7 2
CASE start 1.5 ahead at 60 = 60 60 0.6 2
CASE start 1.5 ahead at 130 = 10 10 0.1 3
CASE start 1.5 ahead at 170 = 50 50 0.5 3
CASE start 1.5 ahead at 300 = 50 50 0.5 4
CASE start 2.75 once at 0 = 75 75 0.75 2
CASE start 2.75 once at 25 = 0 0 0 3
CASE start 2.75 once at 50 = 25 25 0.25 3
CASE start 2.75 once at 60 = 35 35 0.35 3
CASE start 2.75 once at 130 = 0 0 none none
CASE start 2.75 once at 170 = 0 0 none none
CASE start 2.75 once at 300 = 0 0 none none
CASE start 2.75 there and back at 0 = 75 75 0.75 2
CASE start 2.75 there and back at 25 = 100 100 1 3
CASE start 2.75 there and back at 50 = 75 75 0.75 3
CASE start 2.75 there and back at 60 = 65 65 0.65 3
CASE start 2.75 there and back at 130 = 5 5 0.05 4
CASE start 2.75 there and back at 170 = 45 45 0.45 4
CASE start 2.75 there and back at 300 = 0 0 none none
CASE start 2.75 back, one and a half at 0 = 25 25 0.25 2
CASE start 2.75 back, one and a half at 25 = 100 100 1 3
CASE start 2.75 back, one and a half at 50 = 75 75 0.75 3
CASE start 2.75 back, one and a half at 60 = 65 65 0.65 3
CASE start 2.75 back, one and a half at 130 = 95 95 0.95 4
CASE start 2.75 back, one and a half at 170 = 0 0 none none
CASE start 2.75 back, one and a half at 300 = 0 0 none none
CASE start 2.75 delayed and filled at 0 = 75 75 0.75 2
CASE start 2.75 delayed and filled at 25 = 75 75 0.75 2
CASE start 2.75 delayed and filled at 50 = 75 75 0.75 2
CASE start 2.75 delayed and filled at 60 = 85 85 0.85 2
CASE start 2.75 delayed and filled at 130 = 55 55 0.55 3
CASE start 2.75 delayed and filled at 170 = 75 75 0.75 3
CASE start 2.75 delayed and filled at 300 = 75 75 0.75 3
CASE start 2.75 delayed at 0 = 0 0 none none
CASE start 2.75 delayed at 25 = 0 0 none none
CASE start 2.75 delayed at 50 = 75 75 0.75 2
CASE start 2.75 delayed at 60 = 85 85 0.85 2
CASE start 2.75 delayed at 130 = 55 55 0.55 3
CASE start 2.75 delayed at 170 = 0 0 none none
CASE start 2.75 delayed at 300 = 0 0 none none
CASE start 2.75 endless at 0 = 0 0 none none
CASE start 2.75 endless at 25 = 0 0 none none
CASE start 2.75 endless at 50 = 75 75 0.75 2
CASE start 2.75 endless at 60 = 85 85 0.85 2
CASE start 2.75 endless at 130 = 55 55 0.55 3
CASE start 2.75 endless at 170 = 95 95 0.95 3
CASE start 2.75 endless at 300 = 25 25 0.25 5
CASE start 2.75 ahead at 0 = 5 5 0.05 3
CASE start 2.75 ahead at 25 = 30 30 0.3 3
CASE start 2.75 ahead at 50 = 55 55 0.55 3
CASE start 2.75 ahead at 60 = 65 65 0.65 3
CASE start 2.75 ahead at 130 = 65 65 0.65 4
CASE start 2.75 ahead at 170 = 25 25 0.25 4
CASE start 2.75 ahead at 300 = 75 75 0.75 5
CASE running filled first = waits in its place
CASE running not filled first = waits in its place
CASE running backwards first = runs in its place
CASE running filled later = runs in its place
CASE running not filled later = runs in its place
CASE running backwards later = waits in its place
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=2500 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-animation-iteration-start-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-animation-iteration-start-host-test: FAIL"
exit 1
