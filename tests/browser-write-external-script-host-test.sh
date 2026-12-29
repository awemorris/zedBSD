#!/bin/sh
# Checks when a script with a file that document.write wrote runs: after the
# script that wrote it, with what follows it in the written text and in later
# writes not parsed before; not so for an async one or one of another type.
# Also one written in two pieces, one that writes another, one that is missing
# and one in a frame.
# Last line: browser-write-external-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-write-external-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-write-external-script-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-write-external-script.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><script>function R(n,v){console.log("RES "+n+"="+v)} addEventListener("error",function(e){if(e.message)R("err",e.message)})</script>
<script>R("s",1);document.write('<script src="dw1.js"><\/script><script>R("inl",typeof W1)<\/script><p id=after>');document.write("<i id=second></i>");R("e",typeof W1+" "+!!document.getElementById("after")+" "+!!document.getElementById("second"));</script><script>R("next",typeof W1+" "+!!document.getElementById("second"))</script>
<script>document.write('<script>document.write("<script src=dw2.js><\\/script><b id=b1></b>");R("in",typeof W2+" "+!!document.getElementById("b1"))<\/script><b id=b2></b>');R("out",typeof W2+" "+!!document.getElementById("b2"))</script>
<script>R("two",typeof W2+" "+!!document.getElementById("b1")+" "+!!document.getElementById("b2"));
document.write('<script async src="dw3.js"><\/script><b id=b3></b>');R("async",!!document.getElementById("b3"));
document.write('<script type="text/template" src="dw3.js"><\/script><b id=b4></b>');R("template",!!document.getElementById("b4"));
document.write('<script src="missing.js" onerror="R(&quot;onerror&quot;,1)"><\/script><b id=b5></b>');R("miss",!!document.getElementById("b5"));</script>
<script>R("miss2",!!document.getElementById("b5"));var g=document.createElement("div");document.write("<scr");document.write('ipt src="dw4.js"></scr'+'ipt>');</script>
<b id=tail></b><script>R("order",[].map.call(document.querySelectorAll("p,i,b"),function(n){return n.id}).join());
onload=function(){R("done",typeof W3)}</script>
<iframe srcdoc="<script>document.write('<script src=dw5.js></scr'+'ipt>');parent.R('frame',typeof W5)</script><script>parent.R('frame2',typeof W5)</script>"></iframe>
HTML
cat > "$work/dw1.js" <<'JS'
var W1=1;R("w1",!!document.getElementById("after"));document.write("<b id=bw></b>");R("w1b",!!document.getElementById("bw"));
JS
cat > "$work/dw2.js" <<'JS'
var W2=1;document.write("<script src=dw6.js><\/script>");R("w2",typeof W6)
JS
cat > "$work/dw3.js" <<'JS'
var W3=1
JS
cat > "$work/dw4.js" <<'JS'
R("w4",!!document.getElementById("tail"))
JS
cat > "$work/dw5.js" <<'JS'
var W5=1
JS
cat > "$work/dw6.js" <<'JS'
var W6=1;R("w6",!!document.getElementById("b1"))
JS

# What another browser gives for the same page.
cat > "$work/want.txt" <<'TEXT'
s=1
e=undefined false false
w1=false
w1b=true
inl=number
next=number true
in=undefined false
out=undefined false
w2=undefined
w6=false
two=number true true
async=true
template=true
miss=false
onerror=1
miss2=true
w4=false
order=bw,after,second,b1,b2,b3,b4,b5,tail
frame=undefined
frame2=number
done=number
TEXT

"$browser" --run --settle-ms=2000 "$work/page.html" > "$work/page.log" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }
sed -n 's/^RES //p' "$work/page.log" > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
