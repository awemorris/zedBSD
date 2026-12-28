#!/bin/sh
# Checks the containing block a positioned or filtered inline box makes for
# the boxes out of the flow inside it: from the start padding edge of its first
# line to the end padding edge of its last, in each direction, around blocks,
# with no content, on one long line, in a shadow tree or around a slot, after a
# change of the page and for an anchor placed early.
# Boxes with a transform, containment, perspective or opacity make none.  The
# expected places are Chromium's, within one pixel (the fonts' heights).
# Last line: browser-inline-containing-block-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-containing-block-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-inline-containing-block}
name=browser-inline-containing-block-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body{margin:20px;font:16px/24px sans-serif}
.w{position:relative;width:200px;margin:0 0 30px 10px}
.s{position:relative;padding:3px 7px 4px 9px;border:solid #888;border-width:1px 2px 3px 4px}
.a{position:absolute}
.t{position:absolute;left:0;top:0;width:10px;height:10px}
.e{position:absolute;right:0;bottom:0;width:10px;height:10px}
.f{position:absolute;inset:0}
i{display:inline-block;width:60px;height:10px}
b{display:inline-block;width:20px;height:10px}
</style><body>
<div class=w id=offsets><b></b><span class=s id=s1><i></i><em class=a style="left:5px;top:100%;width:10px;height:10px"></em><em class=e></em><em class=f></em><em class=a style="width:50%;height:50%"></em><em class=a style="left:10%;top:10%;width:100%;height:100%"></em></span></div>
<div class=w id=wraps><b></b><span class=s><i></i><i></i><i></i><i></i><em class=t></em><em class=e></em><em class=f></em><em class=a style="width:50%;height:50%;left:0;top:0"></em></span></div>
<div class=w id=backwards><b></b><b></b><b></b><b></b><span class=s style=padding:0;border:0><i></i><i></i><i></i><i></i><b></b><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=rtlblock dir=rtl><b></b><span class=s><i></i><i></i><i></i><i></i><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=rtlinline><b></b><span class=s dir=rtl><i></i><i></i><i></i><i></i><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=ltrinrtl dir=rtl><b></b><span class=s dir=ltr><i></i><i></i><i></i><i></i><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=empty><b></b><span class=s style=padding:0;border:0><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=blocks><b></b><span class=s><i></i><div style="height:30px;width:50px"><em class=t></em></div><i></i><em class=t></em><em class=e></em><em class=f></em></span></div>
<div class=w id=nested><b></b><span class=s style="left:11px;top:7px"><i></i><span class=s style="left:3px;top:2px"><b></b><em class=t></em></span><em class=f></em></span></div>
<div class=w id=filter><b></b><span class=s style="filter:opacity(.5);position:static"><i></i><em class=f></em><em style="position:fixed;inset:0"></em></span></div>
<div class=w id=willchange><b></b><span class=s style="will-change:position;position:static"><i></i><em class=f></em></span></div>
<div class=w id=transform><b></b><span class=s style="transform:translate(5px,5px);position:static"><i></i><em class=f></em></span></div>
<div class=w id=wctransform><b></b><span class=s style="will-change:transform;position:static"><i></i><em class=f></em></span></div>
<div class=w id=contain><b></b><span class=s style="contain:layout;position:static"><i></i><em class=f></em></span></div>
<div class=w id=sticky><b></b><span class=s style="position:sticky;top:0"><i></i><em class=f></em></span></div>
<div class=w id=scroller style="overflow:auto;height:60px"><b></b><span class=s><i></i><em class=a style="top:100%;left:5px;width:30px;height:90px"></em></span></div>
<div class=w id=through><b></b><span class=s><i></i><span><span><em class=f></em></span></span><span style="display:inline-block;width:20px;height:9px"><em class=f></em></span></span></div>
<div class=w id=backdrop><b></b><span class=s style="backdrop-filter:blur(1px);position:static"><i></i><em class=f></em></span></div>
<div class=w id=perspective><b></b><span class=s style="perspective:10px;position:static"><i></i><em class=f></em></span></div>
<div class=w id=paint><b></b><span class=s style="contain:paint;position:static"><i></i><em class=f></em></span></div>
<div class=w id=opacity><b></b><span class=s style="opacity:.5;position:static"><i></i><em class=f></em></span></div>
<div class=w id=auto><b></b><span class=s></span><span class=s style="border:0;padding:0"><b></b><em class=f></em><em class=a style="margin:auto;inset:0;width:4px;height:4px"></em></span></div>
<div class=w id=over><b></b><span class=s dir=rtl><i></i><em class=a style="left:0;right:0;top:0;width:10px;height:10px"></em></span></div>
<div class=w id=overrtl dir=rtl><b></b><span class=s dir=ltr><i></i><em class=a style="left:0;right:0;top:0;width:10px;height:10px"></em></span></div>
<div class=w id=clone><b></b><span class=s style="box-decoration-break:clone;-webkit-box-decoration-break:clone"><i></i><i></i><i></i><i></i><em class=f></em></span></div>
<div class=w id=blockonly><b></b><span class=s><div style="height:30px;width:50px"></div><em class=f></em></span></div>
<div class=w id=moved><b></b><span class=s style="left:9px;top:3px"><i></i><div style="height:30px;width:50px"><em class=f></em></div><i></i></span></div>
<div class=w id=breaks><b></b><span class=s><i></i><br><i></i><br><em class=f></em></span></div>
<div class=w id=inner><b></b><span class=s><i></i><em style="position:absolute;inset:4px;filter:blur(0)"><em style="position:fixed;inset:1px"></em></em></span></div>
<div class=w id=margins><b></b><span class=s style="margin:0 5px 0 6px"><i></i><i></i><i></i><i></i><em class=f></em></span></div>
<div class=w id=many><b></b><span class=s><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i><em class=f></em><em class=e></em></span></div>
<div class=w id=between><i></i><i></i><i></i><i></i><i></i><i></i><i></i><span class=s><i></i><span style="display:inline-block;width:40px;height:10px"><span class=s style="padding:0;border:0"><b></b><em class=t></em></span></span><em class=f></em></span><span class=s><i></i><em class=f></em></span><span class=s style="padding:0;border:0"><em class=f></em></span></div>
<div class=w id=anchored><em class=a style="position-anchor:--late;left:anchor(left);top:anchor(bottom);width:10px;height:10px"></em><b></b><i></i><i></i><span class=s><i></i><em class=a style="anchor-name:--late;left:10px;top:5px;width:8px;height:8px"></em></span></div>
<div class=w id=bare><a style="position:relative"><div style="height:20px"></div><em class=f></em></a></div>
<div class=w id=barefirst><a style="position:relative"><em class=f></em><div style="height:20px"></div></a></div>
<div class=w id=barecorner><a style="position:relative"><em class=e></em><div style="height:20px"></div></a></div>
<div class=w id=baredeep><a style="position:relative"><div style="height:20px"><em class=a style="right:0;top:0;width:10px;height:10px"></em></div></a></div>
<div class=w id=barefilter><a style="filter:blur(0)"><div style="height:20px"><em class=f></em></div></a></div>
<div class=w id=oneline style="white-space:nowrap"><i></i><span style="position:relative"><em class=t></em></span><b></b><span style="position:relative"><span style="position:relative"><em class=t></em></span><b></b><em class=f></em></span><span style="position:relative"><em class=t></em></span><span class=s style="padding:0 3px;border:0"><b></b><em class=f></em></span><span style="position:relative"><em class=t></em></span><span style="position:relative"><span></span><span style="position:relative"><em class=t></em></span><b></b></span><span style="position:relative"><em class=t></em></span></div>
<div class=w id=lines><i></i><span style="position:relative"><em class=t></em></span><i></i><span style="position:relative"><em class=t></em></span><i></i><br><span style="position:relative"><em class=t></em></span><i></i><i></i><span style="position:relative"><em class=t></em></span><i></i><i></i><span style="position:relative"><em class=t></em></span><span style="position:relative"><i></i><em class=f></em></span><br><span style="position:relative"><em class=t></em></span><i></i><span style="position:relative"><em class=t></em></span></div>
<div class=w id=innerfirst><i></i><span style="position:relative"><span style="position:relative"><em class=t></em></span><br><i></i></span></div>
<div class=w id=innerdeep><i></i><i></i><span style="position:relative"><span style="position:relative"><span style="position:relative"><em class=t></em></span><br></span><i></i><span style="position:relative"><em class=t></em></span></span></div>
<div class=w id=shadowhost></div>
<div class=w id=shadowslot></div>
<div class=w id=changes><b></b><span class=s><i></i><span id=late></span><em class=f></em><em class=a style="left:0;top:100%;width:9px;height:9px"></em></span></div>
<pre id=out></pre>
<script>
function shadowed(id,host,inner,light){
var o=document.createElement('div');o.style.cssText='display:inline-block;position:relative';document.getElementById(id).appendChild(o);
var h=document.createElement('x-a');h.style.cssText=host;h.innerHTML=light;o.appendChild(h);
h.attachShadow({mode:'open'}).innerHTML='<style>em{position:absolute;inset:0}i{display:inline-block;width:60px;height:10px}</style>'+inner;
return h}
var hosts=[shadowed('shadowhost','position:relative','<i></i><em></em>',''),
shadowed('shadowslot','','<span style="position:relative"><slot></slot><em></em></span>','<i></i>')];
onload=function(){
var out=[];
function say(t){out.push(t);console.log('AT '+t)}
function r(e,w){var q=e.getBoundingClientRect();return [q.left-w.left,q.top-w.top,q.width,q.height].map(Math.round).join(' ')}
document.querySelectorAll('.w').forEach(function(d){var w=d.getBoundingClientRect();
d.querySelectorAll('em').forEach(function(e,i){say(d.id+' '+i+' '+r(e,w)+' '+(e.offsetParent&&(e.offsetParent===d?'block':e.offsetParent.tagName)))})});
hosts.forEach(function(h,i){say('shadow '+i+' '+r(h.shadowRoot.querySelector('em'),h.parentNode.getBoundingClientRect()))});
say('scroller height '+document.getElementById('scroller').scrollHeight);
var late=document.getElementById('late'),d=document.getElementById('changes'),s=d.querySelector('.s');
function now(t){var w=d.getBoundingClientRect();say(t+' '+[].map.call(d.querySelectorAll('em'),function(e){return r(e,w)}).join(' '))}
late.innerHTML='<i></i>';now('grow');late.innerHTML='<i></i><i></i><i></i>';now('wrap');late.innerHTML='';now('back');
s.style.left='8px';now('shift');s.style.position='static';now('static');s.style.position='';now('again');
d.insertAdjacentHTML('beforebegin','<p style="height:13px;margin:0"></p>');now('pushed');s.style.padding='0';now('pad');
document.getElementById('out').textContent=out.map(function(t){return 'AT '+t}).join('\n');
};
</script>
HTML

timeout 60 "$browser" --run "$work/test.html" > "$work/test.out" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }
grep -o 'AT .*' "$work/test.out" > "$work/got"
cat > "$work/want" <<'WANT'
AT offsets 0 29 24 10 10 SPAN
AT offsets 1 90 14 10 10 SPAN
AT offsets 2 24 0 76 24 SPAN
AT offsets 3 93 0 38 12 SPAN
AT offsets 4 32 2 76 24 SPAN
AT wraps 0 24 0 10 10 SPAN
AT wraps 1 117 38 10 10 SPAN
AT wraps 2 24 0 103 48 SPAN
AT wraps 3 24 0 52 24 SPAN
AT backwards 0 80 3 10 10 SPAN
AT backwards 1 130 34 10 10 SPAN
AT backwards 2 80 3 60 41 SPAN
AT rtlblock 0 71 0 10 10 SPAN
AT rtlblock 1 168 38 10 10 SPAN
AT rtlblock 2 71 0 107 48 SPAN
AT rtlinline 0 20 0 10 10 SPAN
AT rtlinline 1 123 38 10 10 SPAN
AT rtlinline 2 20 0 113 48 SPAN
AT ltrinrtl 0 71 0 10 10 SPAN
AT ltrinrtl 1 170 38 10 10 SPAN
AT ltrinrtl 2 71 0 109 48 SPAN
AT empty 0 20 3 10 10 SPAN
AT empty 1 10 10 10 10 SPAN
AT empty 2 20 3 0 17 SPAN
AT blocks 0 24 0 10 10 SPAN
AT blocks 1 24 0 10 10 SPAN
AT blocks 2 57 68 10 10 SPAN
AT blocks 3 24 0 43 78 SPAN
AT nested 0 111 9 10 10 SPAN
AT nested 1 35 7 118 24 SPAN
AT filter 0 24 0 76 24 SPAN
AT filter 1 24 0 76 24 SPAN
AT willchange 0 24 0 76 24 SPAN
AT transform 0 0 0 200 24 block
AT wctransform 0 0 0 200 24 block
AT contain 0 0 0 200 24 block
AT sticky 0 24 0 76 24 SPAN
AT scroller 0 29 24 30 90 SPAN
AT through 0 24 0 96 24 SPAN
AT through 1 24 0 96 24 SPAN
AT backdrop 0 24 0 76 24 SPAN
AT perspective 0 0 0 200 24 block
AT paint 0 0 0 200 24 block
AT opacity 0 0 0 200 24 block
AT auto 0 42 3 20 17 SPAN
AT auto 1 50 10 4 4 SPAN
AT over 0 92 0 10 10 SPAN
AT overrtl 0 98 0 10 10 SPAN
AT clone 0 24 0 116 48 SPAN
AT blockonly 0 24 0 0 78 SPAN
AT moved 0 33 3 43 78 SPAN
AT breaks 0 24 0 0 72 SPAN
AT inner 0 28 4 68 16 SPAN
AT inner 1 29 5 66 14 EM
AT margins 0 30 0 97 48 SPAN
AT many 0 24 0 43 264 SPAN
AT many 1 57 254 10 10 SPAN
AT between 0 133 51 10 10 SPAN
AT between 1 64 48 116 24 SPAN
AT between 2 4 72 76 24 SPAN
AT between 3 82 75 0 17 SPAN
AT anchored 0 14 37 10 10 block
AT anchored 1 14 29 8 8 SPAN
AT bare 0 0 0 200 20 A
AT barefirst 0 0 0 200 20 A
AT barecorner 0 190 10 10 10 A
AT baredeep 0 190 0 10 10 A
AT barefilter 0 0 0 200 20 A
AT oneline 0 60 3 10 10 SPAN
AT oneline 1 80 3 10 10 SPAN
AT oneline 2 80 3 20 17 SPAN
AT oneline 3 100 3 10 10 SPAN
AT oneline 4 100 3 26 17 SPAN
AT oneline 5 126 3 10 10 SPAN
AT oneline 6 126 3 10 10 SPAN
AT oneline 7 146 3 10 10 SPAN
AT lines 0 60 3 10 10 SPAN
AT lines 1 120 3 10 10 SPAN
AT lines 2 0 27 10 10 SPAN
AT lines 3 120 27 10 10 SPAN
AT lines 4 60 51 10 10 SPAN
AT lines 5 60 51 60 17 SPAN
AT lines 6 0 75 10 10 SPAN
AT lines 7 60 75 10 10 SPAN
AT innerfirst 0 60 3 10 10 SPAN
AT innerdeep 0 120 3 10 10 SPAN
AT innerdeep 1 60 27 10 10 SPAN
AT changes 0 24 0 76 24 SPAN
AT changes 1 24 24 9 9 SPAN
AT shadow 0 0 3 60 17
AT shadow 1 0 3 60 17
AT scroller height 114
AT grow 24 0 136 24 24 24 9 9
AT wrap 24 0 103 48 24 48 9 9
AT back 24 0 76 24 24 24 9 9
AT shift 32 0 76 24 32 24 9 9
AT static 0 0 200 24 0 24 9 9
AT again 32 0 76 24 32 24 9 9
AT pushed 32 0 76 24 32 24 9 9
AT pad 32 3 60 17 32 20 9 9
WANT

# Line by line, the numbers within one of each other and the words the same.
if awk '
NR == FNR { want[FNR] = $0; wanted = FNR; next }
{
	seen = FNR
	bad = split(want[FNR], part, " ") != NF
	for (i = 1; i <= NF && !bad; i++) {
		if ($i ~ /^-?[0-9]+$/ && part[i] ~ /^-?[0-9]+$/)
			bad = $i - part[i] > 1 || part[i] - $i > 1
		else
			bad = $i != part[i]
	}
	if (bad) {
		print "want " want[FNR]
		print "got  " $0
		failed = 1
	}
}
END {
	if (seen != wanted) {
		print "lines: want " wanted ", got " seen + 0
		failed = 1
	}
	exit failed
}' "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
