#!/bin/sh
# Checks an IntersectionObserver's delay, trackVisibility and an entry's
# isVisible on the Linux host: what is drawn over a target, faded, filtered or
# turned is not seen, in the page and in a frame; a target scrolled into view
# is told; a change within the delay of the last look is told once, after the
# delay.  The expected lines of the first page are what a current Chromium
# prints, except the shares of the targets cut by the viewport's height.
# Last line: browser-intersection-visible-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-intersection-visible-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-intersection-visible-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-intersection-visible.XXXXXX") || exit 1
fi
failures=0

cat > "$work/seen.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}div{position:absolute}.t{width:100px;height:100px;left:10px;background:#ddd}</style>
<div class=t id=plain style="top:0"></div><div class=t id=cov style="top:110px"></div><div style="top:150px;left:50px;width:20px;height:20px;background:red"></div>
<div class=t id=covtransp style="top:220px"></div><div style="top:230px;left:50px;width:20px;height:20px;opacity:0"></div>
<div class=t id=op style="top:330px;opacity:.99"></div><div class=t id=rot style="top:440px;transform:rotate(10deg)"></div><div class=t id=tr style="top:550px;transform:translate(3px,2px)"></div><div class=t id=sc style="top:660px;transform:scale(1.2);transform-origin:0 0"></div>
<div class=t id=filt style="top:0;left:150px;filter:blur(1px)"></div><div class=t id=off style="top:5000px"></div><div class=t id=nopaint style="top:110px;left:150px;background:none"></div><div class=t id=pe style="top:220px;left:150px"></div><div style="top:230px;left:160px;width:20px;height:20px;pointer-events:none"></div>
<div class=t id=hid style="top:330px;left:150px;visibility:hidden"></div><div class=t id=child style="top:440px;left:150px"><div style="width:50px;height:50px;background:red"></div></div><div style="top:550px;left:150px;opacity:.5"><div class=t id=inop style="left:0"></div></div><div class=t id=part style="top:660px;left:950px"></div><div class=t id=ds style="top:660px;left:150px;filter:drop-shadow(0 0 1px red)"></div><div class=t id=covfar style="top:660px;left:300px"></div><div style="top:660px;left:399.5px;width:20px;height:20px"></div>
<script>
function T(n,f){try{console.log(n+' = '+f())}catch(e){console.log(n+' THROW '+e.name+': '+e.message)}}
T('nodelay',()=>new IntersectionObserver(()=>{},{trackVisibility:true}));
T('d99',()=>new IntersectionObserver(()=>{},{trackVisibility:true,delay:99}));
T('d0',()=>new IntersectionObserver(()=>{},{delay:-5}).delay);
T('d7',()=>new IntersectionObserver(()=>{},{delay:'7.9'}).delay);
T('def',()=>{let i=new IntersectionObserver(()=>{});return [i.delay,i.trackVisibility,i.scrollMargin,i.rootMargin]});
T('sm',()=>new IntersectionObserver(()=>{},{scrollMargin:'10px 5%'}).scrollMargin);
T('sm bad',()=>new IntersectionObserver(()=>{},{scrollMargin:'x'}));
T('rm bad',()=>new IntersectionObserver(()=>{},{rootMargin:'x'}));
T('names',()=>['delay','trackVisibility'].every(n=>Object.getOwnPropertyNames(IntersectionObserver.prototype).includes(n))&&Object.getOwnPropertyNames(IntersectionObserverEntry.prototype).includes('isVisible'));
var n=0;var io=new IntersectionObserver(es=>{n++;for(const e of es)console.log(n+' '+e.target.id+' isI='+e.isIntersecting+' vis='+e.isVisible+' r='+(['sc','part','ds','covfar'].includes(e.target.id)?'-':e.intersectionRatio))},{trackVisibility:true,delay:100});
console.log('opts '+[io.delay,io.trackVisibility]);document.querySelectorAll('.t').forEach(e=>io.observe(e));
setTimeout(()=>{plain.style.opacity='.5';console.log('--op change')},1000);
setTimeout(()=>{console.log('--move cover');let c=document.createElement('div');c.style.cssText='top:20px;left:20px;width:9px;height:9px';document.body.append(c);plain.style.opacity=''},1600);
var io1=new IntersectionObserver(es=>console.log('v1 isVisible='+es[0].isVisible));io1.observe(plain);
</script>
HTML

cat > "$work/seen.want" <<'WANT'
nodelay THROW NotSupportedError: Failed to construct 'IntersectionObserver': To enable the 'trackVisibility' option, you must also use a 'delay' option with a value of at least 100. Visibility is more expensive to compute than the basic intersection; enabling this option may negatively affect your page's performance. Please make sure you *really* need visibility tracking before enabling the 'trackVisibility' option.
d99 THROW NotSupportedError: Failed to construct 'IntersectionObserver': To enable the 'trackVisibility' option, you must also use a 'delay' option with a value of at least 100. Visibility is more expensive to compute than the basic intersection; enabling this option may negatively affect your page's performance. Please make sure you *really* need visibility tracking before enabling the 'trackVisibility' option.
d0 = -5
d7 = 7
def = 0,false,0px 0px 0px 0px,0px 0px 0px 0px
sm = 10px 5% 10px 5%
sm bad THROW SyntaxError: Failed to construct 'IntersectionObserver': scrollMargin must be specified in absolute length units or percent.
rm bad THROW SyntaxError: Failed to construct 'IntersectionObserver': rootMargin must be specified in absolute length units or percent.
names = true
opts 100,true
v1 isVisible=false
1 plain isI=true vis=true r=1
1 cov isI=true vis=false r=1
1 covtransp isI=true vis=true r=1
1 op isI=true vis=false r=1
1 rot isI=true vis=false r=1
1 tr isI=true vis=true r=1
1 sc isI=true vis=true r=-
1 filt isI=true vis=false r=1
1 off isI=false vis=false r=0
1 nopaint isI=true vis=true r=1
1 pe isI=true vis=false r=1
1 hid isI=true vis=false r=1
1 child isI=true vis=true r=1
1 inop isI=true vis=false r=1
1 part isI=true vis=true r=-
1 ds isI=true vis=false r=-
1 covfar isI=true vis=false r=-
--op change
2 plain isI=true vis=false r=1
--move cover
WANT

# A frame's targets: seen; under a box of the page over the iframe; in a faded iframe; covered inside the frame.
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}iframe,div{position:absolute;border:0}iframe{width:200px;height:120px;top:0}</style>
<iframe id=a style="left:0"></iframe><iframe id=b style="left:220px"></iframe><iframe id=c style="left:440px;opacity:.5"></iframe><iframe id=d style="left:660px"></iframe>
<div style="left:300px;top:10px;width:30px;height:30px;background:red"></div>
<script>
var inner='<style>body{margin:0}div{position:absolute;width:100px;height:80px;top:0;left:0}</style><div id=t></div>';
a.srcdoc=inner;b.srcdoc=inner;c.srcdoc=inner;d.srcdoc=inner+'<div style="left:50px;top:40px"></div>';
var left=4;
[a,b,c,d].forEach(f=>f.onload=()=>{let w=f.contentWindow;new w.IntersectionObserver(es=>console.log('frame '+f.id+' isI='+es[0].isIntersecting+' vis='+es[0].isVisible),{trackVisibility:true,delay:100}).observe(f.contentDocument.getElementById('t'))});
</script>
HTML

cat > "$work/frame.want" <<'WANT'
frame a isI=true vis=true
frame b isI=true vis=false
frame c isI=true vis=false
frame d isI=true vis=false
WANT

# A target scrolled into view, then changed within the delay of the look that told it.
cat > "$work/later.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;height:4000px}div{position:absolute;left:0;width:100px;height:100px;background:#ddd}</style>
<div id=t style="top:3000px"></div>
<script>
var seen=0,at=0;
new IntersectionObserver(es=>{for(const e of es){seen++;console.log('later '+seen+' isI='+e.isIntersecting+' vis='+e.isVisible);
if(seen==1)setTimeout(()=>scrollTo(0,2900),10);
if(seen==2){at=e.time;setTimeout(()=>{t.style.opacity='.5';},5);setTimeout(()=>{t.style.opacity='.4';},15);}
if(seen==3)console.log('later after the delay = '+(e.time-at>=100));}},{trackVisibility:true,delay:100}).observe(t);
</script>
HTML

cat > "$work/later.want" <<'WANT'
later 1 isI=false vis=false
later 2 isI=true vis=true
later 3 isI=true vis=false
later after the delay = true
WANT

for mode in "" --threads; do
	for page in seen frame later; do
		log=$work/$page$mode.log
		timeout 60 "$browser" --run $mode --settle-ms=3000 ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/$page.html" > "$log" 2>&1
		status=$?
		cp "$log" "$work/$page$mode.got"
		# The frames report in the order they load.
		if [ "$page" = frame ]; then
			sort -o "$work/$page$mode.got" "$work/$page$mode.got"
		fi
		if [ "$status" -ne 0 ] || ! cmp -s "$work/$page.want" "$work/$page$mode.got"; then
			echo "FAIL: $page ${mode:-(one thread)} (exit $status, $log)"
			diff "$work/$page.want" "$work/$page$mode.got" | head -20
			failures=$((failures + 1))
		else
			echo "ok: $page ${mode:-(one thread)}"
		fi
	done
done

if [ "$failures" -eq 0 ]; then
	echo "browser-intersection-visible-host-test: PASS"
	exit 0
fi
echo "browser-intersection-visible-host-test: FAIL"
exit 1
