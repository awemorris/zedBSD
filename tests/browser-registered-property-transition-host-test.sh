#!/bin/sh
# Checks the transitions of registered custom properties: lengths, colors and
# angles a quarter of the way (a delay of minus a quarter of the duration),
# what var() takes of them, the lists all and a name, a change back, the end,
# changes of the registration, an inherited property and its children, an
# element like the one that moves, an unregistered property, the events of a
# property that uses one and has a transition of its own, and when the value
# kept for the next change goes.
# Last line: browser-registered-property-transition-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-registered-property-transition-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-registered-property-transition}
name=browser-registered-property-transition-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# Runs a page and compares its CHK lines with the wanted ones.
check() {
	label=$1
	page=$2
	want=$3
	timeout 60 "$browser" --run --settle-ms=900 --width=1000 --height=600 "$page" > "$work/$label.out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	grep '^CHK ' "$work/$label.out" > "$work/$label.got"
	if cmp -s "$want" "$work/$label.got"; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		diff "$want" "$work/$label.got" | head -n 6 | cut -c 1-400
		failed=1
	fi
}

# 1. A quarter of the way, what var() takes, all, a change back, !important and an unregistered property.
cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --x{syntax:"<length>";inherits:false;initial-value:0px}
@property --c{syntax:"<color>";inherits:false;initial-value:black}
@property --g{syntax:"<angle>";inherits:false;initial-value:0deg}
.t{--x:100px;--c:rgb(0,0,0);--g:0deg;--u:100px;width:var(--x);height:var(--x)}
#a{transition:--x 100s -25s linear,--c 100s -25s linear,--g 100s -25s linear,--u 100s -25s linear;
background-image:linear-gradient(var(--g),red,blue)}
#l{transition:all 100s -25s linear}
#w{transition:--x 100s -25s linear,width 100s -50s linear}
#m{--x:100px !important;transition:--x 100s -25s linear}
</style>
<div id=a class=t></div><div id=b class=t></div><div id=l class=t></div><div id=w class=t></div><div id=m class=t></div>
<script>
function V(e,n){return getComputedStyle(e).getPropertyValue(n)}
function all(t){console.log('CHK',t,'a='+V(a,'--x')+','+V(a,'width')+','+V(a,'--c')+','+V(a,'--g')+','+V(a,'--u'),
'b='+V(b,'--x')+','+V(b,'width'),'l='+V(l,'--x')+','+V(l,'width'),'w='+V(w,'--x')+','+V(w,'width')+','+V(w,'height'),'m='+V(m,'--x'))}
all('first');
a.style.cssText='--x:200px;--c:rgb(200,100,0);--g:100deg;--u:200px';
l.style.setProperty('--x','200px');w.style.setProperty('--x','200px');m.style.setProperty('--x','200px','important');
all('changed');
console.log('CHK','gradient',V(a,'background-image'));
a.style.setProperty('--x','100px');
all('back');
</script>
HTML
cat > "$work/values.want" <<'WANT'
CHK first a=100px,100px,rgb(0, 0, 0),0deg,100px b=100px,100px l=100px,100px w=100px,100px,100px m=100px
CHK changed a=125px,125px,rgb(50, 25, 0),25deg,200px b=100px,100px l=125px,125px w=125px,150px,125px m=125px
CHK gradient linear-gradient(25deg, rgb(255, 0, 0), rgb(0, 0, 255))
CHK back a=118.75px,118.75px,rgb(50, 25, 0),25deg,200px b=100px,100px l=125px,125px w=125px,150px,125px m=125px
WANT
check values "$work/values.html" "$work/values.want"

# 2. An inherited property: its children take what the parent shows, in the same computation, and start no transition of their
# own for it; a child like another one is the same.
cat > "$work/inherit.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --i{syntax:"<length>";inherits:true;initial-value:0px}
#p{--i:100px;transition:--i 100s -25s linear}
.c{width:var(--i);transition:--i 100s -25s linear}
.d{width:var(--i)}
</style>
<div id=p><div class=c id=c1><div class=d id=g></div></div><div class=c id=c2></div><div class=d id=d1></div><div class=d id=d2></div></div>
<script>
function V(e){return getComputedStyle(e).getPropertyValue('--i')+'/'+getComputedStyle(e).width}
function all(t){console.log('CHK',t,[p,c1,g,c2,d1,d2].map(e=>V(e).split('/')[0]).join(' '),[c1,g,c2,d1,d2].map(e=>getComputedStyle(e).width).join(' '))}
all('first');
p.style.setProperty('--i','200px');
all('changed');
requestAnimationFrame(()=>requestAnimationFrame(()=>{
var v=[p,c1,g,c2,d1,d2].map(e=>getComputedStyle(e).getPropertyValue('--i'));
console.log('CHK','frames same='+v.every(x=>x===v[0]),'moving='+(parseFloat(v[0])>=125&&parseFloat(v[0])<127));
}));
</script>
HTML
cat > "$work/inherit.want" <<'WANT'
CHK first 100px 100px 100px 100px 100px 100px 100px 100px 100px 100px 100px
CHK changed 125px 125px 125px 125px 125px 125px 125px 125px 125px 125px 125px
CHK frames same=true moving=true
WANT
check inherit "$work/inherit.html" "$work/inherit.want"

# 3. Changes of the registration: a new initial value moves the elements without a value of their own; without the rule the value
# is its text at once.
cat > "$work/registry.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style id=r>@property --y{syntax:"<length>";inherits:false;initial-value:0px}</style>
<style>#a{transition:--y 100s -25s linear}#b{--y:100px;transition:--y 100s -25s linear}</style>
<div id=a></div><div id=b></div>
<script>
function V(e){return getComputedStyle(e).getPropertyValue('--y')}
function all(t){console.log('CHK',t,V(a),V(b))}
all('first');
r.textContent='@property --y{syntax:"<length>";inherits:false;initial-value:100px}';
all('initial');
b.style.setProperty('--y','200px');
all('changed');
r.textContent='';
all('removed');
</script>
HTML
cat > "$work/registry.want" <<'WANT'
CHK first 0px 100px
CHK initial 25px 100px
CHK changed 25px 125px
CHK removed  200px
WANT
check registry "$work/registry.html" "$work/registry.want"

# 4. The end, and the events of a property that uses one and has a transition of its own: one of each, and nothing left to move.
cat > "$work/end.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --x{syntax:"<length>";inherits:false;initial-value:0px}
#a{--x:100px;width:var(--x);height:var(--x);transition:--x 0.2s linear,width 0.2s linear}
</style>
<div id=a></div>
<script>
var n={};
['transitionrun','transitionstart','transitionend','transitioncancel'].forEach(t=>a.addEventListener(t,e=>{var k=t+':'+e.propertyName;n[k]=(n[k]||0)+1;}));
function V(p){return getComputedStyle(a).getPropertyValue(p)}
requestAnimationFrame(()=>{V('--x');a.style.setProperty('--x','200px');});
setTimeout(()=>{
console.log('CHK','end',V('--x'),V('width'),V('height'));
console.log('CHK','events',['transitionrun:width','transitionstart:width','transitionend:width','transitioncancel:width'].map(k=>n[k]||0).join(' '));
a.style.transition='none';a.style.setProperty('--x','300px');
console.log('CHK','after',V('--x'),V('width'),V('height'));
},600);
</script>
HTML
cat > "$work/end.want" <<'WANT'
CHK end 200px 200px 200px
CHK events 1 1 1 0
CHK after 300px 300px 300px
WANT
check end "$work/end.html" "$work/end.want"

# 5. Many children of an inherited property that moves, computed together after a change (the pool's lanes among them), show the
# parent's value in the same frame; an element added with the shape of the one that moves shows its own value, and one that did
# not change keeps its own.
cat > "$work/many.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --i{syntax:"<length>";inherits:true;initial-value:0px}
@property --x{syntax:"<length>";inherits:false;initial-value:0px}
#p{--i:100px;transition:--i 100s -25s linear}
.d{width:var(--i);height:1px}
.t{--x:100px;width:var(--x);height:1px;transition:--x 100s -25s linear}
.t.on{--x:200px}
</style>
<div id=p></div><div id=s1 class=t></div><div id=s2 class=t></div>
<script>
for(var k=0;k<3000;k++){var e=document.createElement('div');e.className='d';p.appendChild(e);}
function W(e){return getComputedStyle(e).width}
function count(){var o={};p.querySelectorAll('.d').forEach(e=>{var w=W(e);o[w]=(o[w]||0)+1});return JSON.stringify(o)}
requestAnimationFrame(()=>{
console.log('CHK','first',count(),W(s1),W(s2));
p.style.setProperty('--i','200px');s1.classList.add('on');
var s3=document.createElement('div');s3.className='t on';document.body.appendChild(s3);
document.body.offsetHeight;
console.log('CHK','changed',count(),W(s1),W(s2),W(s3));
});
</script>
HTML
cat > "$work/many.want" <<'WANT'
CHK first {"100px":3000} 100px 100px
CHK changed {"125px":3000} 125px 100px 200px
WANT
check many "$work/many.html" "$work/many.want"

# 6. A property that uses a registered one and has a shorter transition of its own: one of each of its events while the
# registered one goes on moving, and it then takes the moving value.
cat > "$work/short.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --x{syntax:"<length>";inherits:false;initial-value:0px}
#a{--x:100px;width:var(--x);height:var(--x);transition:--x 100s -25s linear,width 0.1s linear}
</style>
<div id=a></div>
<script>
var n={};
['transitionrun','transitionstart','transitionend','transitioncancel'].forEach(t=>a.addEventListener(t,e=>{var k=t+':'+e.propertyName;n[k]=(n[k]||0)+1;}));
requestAnimationFrame(()=>{getComputedStyle(a).width;a.style.setProperty('--x','200px');});
setTimeout(()=>{
var w=parseFloat(getComputedStyle(a).width),h=parseFloat(getComputedStyle(a).height);
console.log('CHK','width',w===h,w>=125&&w<127);
console.log('CHK','events',['transitionrun:width','transitionstart:width','transitionend:width','transitioncancel:width','transitionrun:height'].map(k=>n[k]||0).join(' '));
},600);
</script>
HTML
cat > "$work/short.want" <<'WANT'
CHK width true true
CHK events 1 1 1 0 0
WANT
check short "$work/short.html" "$work/short.want"

# 7. A change the sheets make without a layout between starts from the value the element had, and what was kept of an element goes
# when it leaves the document, is not displayed, its transition names the property no more, or the property is registered no more;
# a long list of lengths is taken at once (lists do not mix).
cat > "$work/kept.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style id=r>@property --y{syntax:"<length>";inherits:false;initial-value:0px}</style>
<style>@property --z{syntax:"<length>+";inherits:false;initial-value:0px}
div{--z:0px;transition:--y 100s -25s linear,--z 100s -25s linear}</style>
<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div><div id=f></div>
<script>
function V(e,n){return getComputedStyle(e).getPropertyValue(n||'--y')}
function set(e,v){e.style.setProperty('--y',v)}
[a,b,c,d,e].forEach(x=>set(x,'100px'));
console.log('CHK','first',[a,b,c,d,e].map(x=>V(x)).join(' '));
var x=a;x.remove();set(x,'200px');document.body.appendChild(x);
console.log('CHK','removed',V(x));
b.style.display='none';V(b);set(b,'200px');var hidden=V(b);b.style.display='';
console.log('CHK','hidden',hidden,V(b));
c.style.display='none';V(c);set(c,'200px');c.style.display='';
console.log('CHK','shown',V(c));
d.style.transition='none';set(d,'200px');var still=V(d);d.style.transition='';
console.log('CHK','unnamed',still,V(d));
V(f);f.style.setProperty('--z',Array(300).fill('1px').join(' '));
var long=V(f,'--z').split(' ').length;f.style.setProperty('--z','100px');var one=V(f,'--z');f.style.setProperty('--z','200px');
console.log('CHK','long',long,one,V(f,'--z'));
r.textContent='';
var gone=V(e);set(e,'200px');var text=V(e);document.body.offsetHeight;
r.textContent='@property --y{syntax:"<length>";inherits:false;initial-value:0px}';
console.log('CHK','registry',gone,text,V(e));
var s=document.createElement('style');s.textContent='@property --i{syntax:"<length>";inherits:false;initial-value:100px}#g{transition:--i 100s steps(2,start)}';
document.head.appendChild(s);var g=document.createElement('div');g.id='g';document.body.appendChild(g);
var old=V(g,'--i');
s=document.createElement('style');s.textContent='@property --i{syntax:"<length>";inherits:false;initial-value:200px}';document.head.appendChild(s);
console.log('CHK','sheets',old,V(g,'--i'));
</script>
HTML
cat > "$work/kept.want" <<'WANT'
CHK first 100px 100px 100px 100px 100px
CHK removed 200px
CHK hidden 200px 200px
CHK shown 200px
CHK unnamed 200px 200px
CHK long 300 100px 200px
CHK registry 100px 200px 200px
CHK sheets 100px 150px
WANT
check kept "$work/kept.html" "$work/kept.want"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
