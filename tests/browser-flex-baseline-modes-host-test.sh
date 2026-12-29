#!/bin/sh
# Checks flex items aligned by their first and last baselines in rows and
# columns of horizontal and vertical writing modes, wrapped, reversed and
# right to left, with items of every writing mode, empty ones and ones with
# margins.  Each flex line is the items' offsets across the container from its
# left or top edge; each size line is a shrunk container's size and its items'
# places.
# Last line: browser-flex-baseline-modes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-baseline-modes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-flex-baseline-modes}
[ -x "$browser" ] || { echo "browser-flex-baseline-modes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:0/0 monospace}.c{display:flex;width:200px;height:200px;position:relative}.i{flex:none}u{display:inline-block}</style><div id=r></div><script>
var CM={h:'horizontal-tb',rl:'vertical-rl',lr:'vertical-lr',sl:'sideways-lr',sr:'sideways-rl',rt:'vertical-rl;text-orientation:sideways',lt:'vertical-lr;text-orientation:sideways'};
function V(m){return m!='h'}
/* item: {m,a,b,p:[t,r,b,l],g:[margins],e:empty} */
function ihtml(i,al){var s='';if(i.a){var f=function(t){return '<u style="'+(V(i.m)?'width:'+t+'px;height:10px':'height:'+t+'px;width:10px')+'"></u>'};s=f(i.a)+(i.b?'<br>'+f(i.b):'')}
return '<div class=i style="text-orientation:mixed;writing-mode:'+CM[i.m]+';padding:'+i.p.join('px ')+'px;margin:'+(i.g||[0,0,0,0]).map(function(v){return v=='auto'?v:v+'px'}).join(' ')+';align-self:'+al(i)+(i.w?';width:'+i.w+'px;height:'+i.h+'px':'')+'">'+s+'</div>'}
function size(i){var t=(i.a||0)+(i.b||0),n=i.a?10:0,w=V(i.m)?t:n,h=V(i.m)?n:t;if(i.w){w=i.w;h=i.h}return [w+i.p[1]+i.p[3],h+i.p[0]+i.p[2]]}
function base(cm,i,ax,last,rtl){ /* [distance of baseline from left/top border edge, side(0 left/top,1 right/bottom)] */
 var s=size(i),len=ax=='x'?s[0]:s[1],own=V(i.m)?'x':'y',central=cm=='rl'||cm=='lr',d;
 if(own==ax){
  var side=(i.m=='rl'||i.m=='rt'||i.m=='sr')?1:0;
  if(i.a){var pre=last&&i.b?i.a:0,t=last&&i.b?i.b:i.a;
   if(i.m=='h')d=i.p[0]+pre+t;
   else if(i.m=='rl')d=len-(i.p[1]+pre+t/2);
   else if(i.m=='lr')d=i.p[3]+pre+t/2;
   else if(i.m=='sl')d=i.p[3]+pre+t;
   else if(i.m=='lt')d=i.p[3]+pre;
   else d=len-(i.p[1]+pre+t);
  } else d=central?len/2:(ax=='x'?(SLR(cm,i)?len:0):len);
  return [d,last?1-side:side]}
 d=central?len/2:(ax=='x'?(SLR(cm,i)?len:0):len);
 var st;if(ax=='y')st=V(cm)?((cm=='sl')!=rtl?1:0):0;else st=V(cm)?((cm=='rl'||cm=='rt'||cm=='sr')?1:0):(rtl?1:0);
 return [d,last?1-st:st]}
function SLR(cm,i){return false}
var L=[],lg=console.log.bind(console);console.log=function(x){L.push(x);lg(x)};var bad=0,n=0,out=[];
function T(name,cm,dir,wr,rtl,items,kind){var last=kind=='last baseline';
 r.innerHTML='<div class=c style="writing-mode:'+CM[cm]+';flex-direction:'+dir+';flex-wrap:'+wr+(rtl?';direction:rtl':'')+'">'+items.map(function(i){return ihtml(i,function(){return kind+(i.x||'')}).replace('writing-mode','direction:ltr;writing-mode')}).join('')+'</div>';
 var row=dir=='row',ax=row?(V(cm)?'x':'y'):(V(cm)?'y':'x'),B=items.map(function(i){var b=base(cm,i,ax,last,rtl);if(wr=='wrap-reverse')b[1]=1-b[1];return b});
 var max=[0,0].map(function(){return -1e9});
 items.forEach(function(i,k){var s=size(i)[ax=='x'?0:1],g=i.g||[0,0,0,0],m0=ax=='x'?g[3]:g[0],m1=ax=='x'?g[1]:g[2],b=B[k];b[2]=m0+b[0];b[3]=s-b[0]+m1;max[b[1]]=Math.max(max[b[1]],b[1]?b[3]:b[2])});
 var c=r.firstChild.getBoundingClientRect(),got=[].map.call(r.firstChild.children,function(e){var q=e.getBoundingClientRect();return ax=='x'?q.left-c.left:q.top-c.top});
 var want=items.map(function(i,k){var b=B[k];return b[1]?200-max[1]-b[0]:max[0]-b[0]});
 n++;console.log('flex '+[name,cm,dir,wr,rtl?'rtl':'ltr',kind].join(' ')+' = '+got);var ok=got.join()==want.join();if(!ok)bad++;out.push((ok?'ok ':'BAD ')+name+' '+cm+' '+dir+' '+wr+(rtl?' rtl':'')+' '+kind+' got '+got+' model '+want)}
var P=[1,2,3,4],Z=[0,0,0,0];
function it(m,a,b,e){return Object.assign({m:m,a:a,b:b,p:P},e)}
var S={hh:[it('h',10,6),it('h',20,8)],'h rl':[it('h',10,6),it('rl',20,8)],'h lr':[it('h',10,6),it('lr',20,8)],'rl rl':[it('rl',10,6),it('rl',20,8)],'rl lr':[it('rl',10,6),it('lr',20,8)],'sl sl':[it('sl',10,6),it('sl',20,8)],'sr sr':[it('sr',10,6),it('sr',20,8)],'rt rl':[it('rt',10,6),it('rl',20,8)],'h empty':[it('h',10,6),it('h',0,0,{w:30,h:24})],'rl empty':[it('rl',10,6),it('rl',0,0,{w:30,h:24})],margins:[it('h',10,6,{g:[5,6,7,8]}),it('h',20,8,{g:[2,3,4,9]}),it('rl',12,4,{g:[2,3,4,9]})]};
for(var cm of ['h','rl','lr','rt'])for(var dir of ['row','column'])for(var wr of ['nowrap','wrap-reverse'])for(var rtl of [false,true])for(var k of ['baseline','last baseline'])for(var s in S){if(cm!='h'&&dir=='column'&&rtl)continue;if(s=='sr sr'&&(cm=='rl'||cm=='rt')&&dir=='row')continue;if(s=='sl sl'&&cm=='lr'&&dir=='row')continue;T(s,cm,dir,wr,rtl,S[s],k)}

function Z2(name,st,items,kind){r.innerHTML='<div class=c style="width:auto;height:auto;display:inline-flex;'+st+'">'+items.map(function(i){return ihtml(i,function(){return kind})}).join('')+'</div>';var c=r.firstChild.getBoundingClientRect();
console.log('size '+name+' = '+c.width+'x'+c.height+' '+[].map.call(r.firstChild.children,function(e){var q=e.getBoundingClientRect();return (q.left-c.left)+','+(q.top-c.top)}).join(' '))}
var tr=it('h',10,6),R2=[it('h',10,30),it('h',30,4)];
for(var k of ['baseline','last baseline']){Z2('row '+k,'',R2,k);Z2('row reverse '+k,'flex-wrap:wrap-reverse',R2,k);Z2('row wrap '+k,'flex-wrap:wrap;width:36px',R2.concat(R2),k);Z2('column '+k,'flex-direction:column',S['rl lr'],k);Z2('column rl '+k,'flex-direction:column',S['h rl'],k);Z2('column rl '+k+' rtl','flex-direction:column;direction:rtl',S['rl rl'],k);Z2('vertical row '+k,'writing-mode:vertical-rl',S['rl lr'],k);Z2('vertical column '+k,'writing-mode:vertical-lr;flex-direction:column',[it('h',10,30),it('h',30,4)],k)}
Z2('auto margin','height:100px',[it('h',10,6,{g:['auto',0,0,0]}),it('h',20,8),it('h',12,4)],'baseline');
Z2('stretch','',[it('h',10,30),it('h',30,4)],'stretch');
var pr=document.createElement('pre');r.innerHTML='';pr.id='o';pr.textContent='n '+n+' bad '+bad+'\n'+L.join('\n');document.body.append(pr);
</script>
HTML

cat > "$work/expected" <<'WANT'
flex hh h row nowrap ltr baseline = 10,0
flex h rl h row nowrap ltr baseline = 3,0
flex h lr h row nowrap ltr baseline = 3,0
flex rl rl h row nowrap ltr baseline = 0,0
flex rl lr h row nowrap ltr baseline = 0,0
flex sl sl h row nowrap ltr baseline = 0,0
flex sr sr h row nowrap ltr baseline = 0,0
flex rt rl h row nowrap ltr baseline = 0,0
flex h empty h row nowrap ltr baseline = 17,0
flex rl empty h row nowrap ltr baseline = 14,0
flex margins h row nowrap ltr baseline = 12,2,9
flex hh h row nowrap ltr last baseline = 180,168
flex h rl h row nowrap ltr last baseline = 180,183
flex h lr h row nowrap ltr last baseline = 180,183
flex rl rl h row nowrap ltr last baseline = 186,186
flex rl lr h row nowrap ltr last baseline = 186,186
flex sl sl h row nowrap ltr last baseline = 186,186
flex sr sr h row nowrap ltr last baseline = 186,186
flex rt rl h row nowrap ltr last baseline = 186,186
flex h empty h row nowrap ltr last baseline = 180,169
flex rl empty h row nowrap ltr last baseline = 186,172
flex margins h row nowrap ltr last baseline = 173,161,176
flex hh h row nowrap rtl baseline = 10,0
flex h rl h row nowrap rtl baseline = 3,0
flex h lr h row nowrap rtl baseline = 3,0
flex rl rl h row nowrap rtl baseline = 0,0
flex rl lr h row nowrap rtl baseline = 0,0
flex sl sl h row nowrap rtl baseline = 0,0
flex sr sr h row nowrap rtl baseline = 0,0
flex rt rl h row nowrap rtl baseline = 0,0
flex h empty h row nowrap rtl baseline = 17,0
flex rl empty h row nowrap rtl baseline = 14,0
flex margins h row nowrap rtl baseline = 12,2,9
flex hh h row nowrap rtl last baseline = 180,168
flex h rl h row nowrap rtl last baseline = 180,183
flex h lr h row nowrap rtl last baseline = 180,183
flex rl rl h row nowrap rtl last baseline = 186,186
flex rl lr h row nowrap rtl last baseline = 186,186
flex sl sl h row nowrap rtl last baseline = 186,186
flex sr sr h row nowrap rtl last baseline = 186,186
flex rt rl h row nowrap rtl last baseline = 186,186
flex h empty h row nowrap rtl last baseline = 180,169
flex rl empty h row nowrap rtl last baseline = 186,172
flex margins h row nowrap rtl last baseline = 173,161,176
flex hh h row wrap-reverse ltr baseline = 178,168
flex h rl h row wrap-reverse ltr baseline = 180,177
flex h lr h row wrap-reverse ltr baseline = 180,177
flex rl rl h row wrap-reverse ltr baseline = 186,186
flex rl lr h row wrap-reverse ltr baseline = 186,186
flex sl sl h row wrap-reverse ltr baseline = 186,186
flex sr sr h row wrap-reverse ltr baseline = 186,186
flex rt rl h row wrap-reverse ltr baseline = 186,186
flex h empty h row wrap-reverse ltr baseline = 180,163
flex rl empty h row wrap-reverse ltr baseline = 186,172
flex margins h row wrap-reverse ltr baseline = 173,163,170
flex hh h row wrap-reverse ltr last baseline = 12,0
flex h rl h row wrap-reverse ltr last baseline = 0,3
flex h lr h row wrap-reverse ltr last baseline = 0,3
flex rl rl h row wrap-reverse ltr last baseline = 0,0
flex rl lr h row wrap-reverse ltr last baseline = 0,0
flex sl sl h row wrap-reverse ltr last baseline = 0,0
flex sr sr h row wrap-reverse ltr last baseline = 0,0
flex rt rl h row wrap-reverse ltr last baseline = 0,0
flex h empty h row wrap-reverse ltr last baseline = 11,0
flex rl empty h row wrap-reverse ltr last baseline = 14,0
flex margins h row wrap-reverse ltr last baseline = 14,2,17
flex hh h row wrap-reverse rtl baseline = 178,168
flex h rl h row wrap-reverse rtl baseline = 180,177
flex h lr h row wrap-reverse rtl baseline = 180,177
flex rl rl h row wrap-reverse rtl baseline = 186,186
flex rl lr h row wrap-reverse rtl baseline = 186,186
flex sl sl h row wrap-reverse rtl baseline = 186,186
flex sr sr h row wrap-reverse rtl baseline = 186,186
flex rt rl h row wrap-reverse rtl baseline = 186,186
flex h empty h row wrap-reverse rtl baseline = 180,163
flex rl empty h row wrap-reverse rtl baseline = 186,172
flex margins h row wrap-reverse rtl baseline = 173,163,170
flex hh h row wrap-reverse rtl last baseline = 12,0
flex h rl h row wrap-reverse rtl last baseline = 0,3
flex h lr h row wrap-reverse rtl last baseline = 0,3
flex rl rl h row wrap-reverse rtl last baseline = 0,0
flex rl lr h row wrap-reverse rtl last baseline = 0,0
flex sl sl h row wrap-reverse rtl last baseline = 0,0
flex sr sr h row wrap-reverse rtl last baseline = 0,0
flex rt rl h row wrap-reverse rtl last baseline = 0,0
flex h empty h row wrap-reverse rtl last baseline = 11,0
flex rl empty h row wrap-reverse rtl last baseline = 14,0
flex margins h row wrap-reverse rtl last baseline = 14,2,17
flex hh h column nowrap ltr baseline = 0,0
flex h rl h column nowrap ltr baseline = 0,166
flex h lr h column nowrap ltr baseline = 14,0
flex rl rl h column nowrap ltr baseline = 173,166
flex rl lr h column nowrap ltr baseline = 178,0
flex sl sl h column nowrap ltr baseline = 10,0
flex sr sr h column nowrap ltr baseline = 168,166
flex rt rl h column nowrap ltr baseline = 178,166
flex h empty h column nowrap ltr baseline = 0,0
flex rl empty h column nowrap ltr baseline = 149,164
flex margins h column nowrap ltr baseline = 9,9,175
flex hh h column nowrap ltr last baseline = 184,184
flex h rl h column nowrap ltr last baseline = 184,0
flex h lr h column nowrap ltr last baseline = 184,156
flex rl rl h column nowrap ltr last baseline = 1,0
flex rl lr h column nowrap ltr last baseline = 0,166
flex sl sl h column nowrap ltr last baseline = 178,166
flex sr sr h column nowrap ltr last baseline = 0,0
flex rt rl h column nowrap ltr last baseline = 4,0
flex h empty h column nowrap ltr last baseline = 164,164
flex rl empty h column nowrap ltr last baseline = 0,7
flex margins h column nowrap ltr last baseline = 178,178,9
flex hh h column nowrap rtl baseline = 184,184
flex h rl h column nowrap rtl baseline = 184,162
flex h lr h column nowrap rtl baseline = 184,0
flex rl rl h column nowrap rtl baseline = 173,166
flex rl lr h column nowrap rtl baseline = 178,0
flex sl sl h column nowrap rtl baseline = 10,0
flex sr sr h column nowrap rtl baseline = 168,166
flex rt rl h column nowrap rtl baseline = 178,166
flex h empty h column nowrap rtl baseline = 164,164
flex rl empty h column nowrap rtl baseline = 149,164
flex margins h column nowrap rtl baseline = 178,178,164
flex hh h column nowrap rtl last baseline = 0,0
flex h rl h column nowrap rtl last baseline = 8,0
flex h lr h column nowrap rtl last baseline = 0,166
flex rl rl h column nowrap rtl last baseline = 1,0
flex rl lr h column nowrap rtl last baseline = 0,166
flex sl sl h column nowrap rtl last baseline = 178,166
flex sr sr h column nowrap rtl last baseline = 0,0
flex rt rl h column nowrap rtl last baseline = 4,0
flex h empty h column nowrap rtl last baseline = 0,0
flex rl empty h column nowrap rtl last baseline = 0,7
flex margins h column nowrap rtl last baseline = 15,15,9
flex hh h column wrap-reverse ltr baseline = 184,184
flex h rl h column wrap-reverse ltr baseline = 184,0
flex h lr h column wrap-reverse ltr baseline = 180,166
flex rl rl h column wrap-reverse ltr baseline = 7,0
flex rl lr h column wrap-reverse ltr baseline = 0,166
flex sl sl h column wrap-reverse ltr baseline = 176,166
flex sr sr h column wrap-reverse ltr baseline = 2,0
flex rt rl h column wrap-reverse ltr baseline = 12,0
flex h empty h column wrap-reverse ltr baseline = 164,164
flex rl empty h column wrap-reverse ltr baseline = 0,15
flex margins h column wrap-reverse ltr baseline = 178,178,9
flex hh h column wrap-reverse ltr last baseline = 0,0
flex h rl h column wrap-reverse ltr last baseline = 0,166
flex h lr h column wrap-reverse ltr last baseline = 28,0
flex rl rl h column wrap-reverse ltr last baseline = 167,166
flex rl lr h column wrap-reverse ltr last baseline = 178,0
flex sl sl h column wrap-reverse ltr last baseline = 12,0
flex sr sr h column wrap-reverse ltr last baseline = 166,166
flex rt rl h column wrap-reverse ltr last baseline = 170,166
flex h empty h column wrap-reverse ltr last baseline = 0,0
flex rl empty h column wrap-reverse ltr last baseline = 157,164
flex margins h column wrap-reverse ltr last baseline = 9,9,175
flex hh h column wrap-reverse rtl baseline = 0,0
flex h rl h column wrap-reverse rtl baseline = 22,0
flex h lr h column wrap-reverse rtl baseline = 0,166
flex rl rl h column wrap-reverse rtl baseline = 7,0
flex rl lr h column wrap-reverse rtl baseline = 0,166
flex sl sl h column wrap-reverse rtl baseline = 176,166
flex sr sr h column wrap-reverse rtl baseline = 2,0
flex rt rl h column wrap-reverse rtl baseline = 12,0
flex h empty h column wrap-reverse rtl baseline = 0,0
flex rl empty h column wrap-reverse rtl baseline = 0,15
flex margins h column wrap-reverse rtl baseline = 23,23,9
flex hh h column wrap-reverse rtl last baseline = 184,184
flex h rl h column wrap-reverse rtl last baseline = 174,166
flex h lr h column wrap-reverse rtl last baseline = 184,0
flex rl rl h column wrap-reverse rtl last baseline = 167,166
flex rl lr h column wrap-reverse rtl last baseline = 178,0
flex sl sl h column wrap-reverse rtl last baseline = 12,0
flex sr sr h column wrap-reverse rtl last baseline = 166,166
flex rt rl h column wrap-reverse rtl last baseline = 170,166
flex h empty h column wrap-reverse rtl last baseline = 164,164
flex rl empty h column wrap-reverse rtl last baseline = 157,164
flex margins h column wrap-reverse rtl last baseline = 178,178,172
flex hh rl row nowrap ltr baseline = 184,184
flex h rl rl row nowrap ltr baseline = 180,166
flex h lr rl row nowrap ltr baseline = 184,0
flex rl rl rl row nowrap ltr baseline = 173,166
flex rl lr rl row nowrap ltr baseline = 178,0
flex sl sl rl row nowrap ltr baseline = 10,0
flex rt rl rl row nowrap ltr baseline = 178,166
flex h empty rl row nowrap ltr baseline = 174,164
flex rl empty rl row nowrap ltr baseline = 167,164
flex margins rl row nowrap ltr baseline = 178,178,172
flex hh rl row nowrap ltr last baseline = 0,0
flex h rl rl row nowrap ltr last baseline = 0,0
flex h lr rl row nowrap ltr last baseline = 0,166
flex rl rl rl row nowrap ltr last baseline = 1,0
flex rl lr rl row nowrap ltr last baseline = 0,166
flex sl sl rl row nowrap ltr last baseline = 178,166
flex rt rl rl row nowrap ltr last baseline = 4,0
flex h empty rl row nowrap ltr last baseline = 10,0
flex rl empty rl row nowrap ltr last baseline = 11,0
flex margins rl row nowrap ltr last baseline = 9,9,11
flex hh rl row nowrap rtl baseline = 184,184
flex h rl rl row nowrap rtl baseline = 180,166
flex h lr rl row nowrap rtl baseline = 184,0
flex rl rl rl row nowrap rtl baseline = 173,166
flex rl lr rl row nowrap rtl baseline = 178,0
flex sl sl rl row nowrap rtl baseline = 10,0
flex rt rl rl row nowrap rtl baseline = 178,166
flex h empty rl row nowrap rtl baseline = 174,164
flex rl empty rl row nowrap rtl baseline = 167,164
flex margins rl row nowrap rtl baseline = 178,178,172
flex hh rl row nowrap rtl last baseline = 0,0
flex h rl rl row nowrap rtl last baseline = 0,0
flex h lr rl row nowrap rtl last baseline = 0,166
flex rl rl rl row nowrap rtl last baseline = 1,0
flex rl lr rl row nowrap rtl last baseline = 0,166
flex sl sl rl row nowrap rtl last baseline = 178,166
flex rt rl rl row nowrap rtl last baseline = 4,0
flex h empty rl row nowrap rtl last baseline = 10,0
flex rl empty rl row nowrap rtl last baseline = 11,0
flex margins rl row nowrap rtl last baseline = 9,9,11
flex hh rl row wrap-reverse ltr baseline = 0,0
flex h rl rl row wrap-reverse ltr baseline = 14,0
flex h lr rl row wrap-reverse ltr baseline = 0,166
flex rl rl rl row wrap-reverse ltr baseline = 7,0
flex rl lr rl row wrap-reverse ltr baseline = 0,166
flex sl sl rl row wrap-reverse ltr baseline = 176,166
flex rt rl rl row wrap-reverse ltr baseline = 12,0
flex h empty rl row wrap-reverse ltr baseline = 10,0
flex rl empty rl row wrap-reverse ltr baseline = 3,0
flex margins rl row wrap-reverse ltr baseline = 15,15,9
flex hh rl row wrap-reverse ltr last baseline = 184,184
flex h rl rl row wrap-reverse ltr last baseline = 166,166
flex h lr rl row wrap-reverse ltr last baseline = 184,0
flex rl rl rl row wrap-reverse ltr last baseline = 167,166
flex rl lr rl row wrap-reverse ltr last baseline = 178,0
flex sl sl rl row wrap-reverse ltr last baseline = 12,0
flex rt rl rl row wrap-reverse ltr last baseline = 170,166
flex h empty rl row wrap-reverse ltr last baseline = 174,164
flex rl empty rl row wrap-reverse ltr last baseline = 175,164
flex margins rl row wrap-reverse ltr last baseline = 173,173,175
flex hh rl row wrap-reverse rtl baseline = 0,0
flex h rl rl row wrap-reverse rtl baseline = 14,0
flex h lr rl row wrap-reverse rtl baseline = 0,166
flex rl rl rl row wrap-reverse rtl baseline = 7,0
flex rl lr rl row wrap-reverse rtl baseline = 0,166
flex sl sl rl row wrap-reverse rtl baseline = 176,166
flex rt rl rl row wrap-reverse rtl baseline = 12,0
flex h empty rl row wrap-reverse rtl baseline = 10,0
flex rl empty rl row wrap-reverse rtl baseline = 3,0
flex margins rl row wrap-reverse rtl baseline = 15,15,9
flex hh rl row wrap-reverse rtl last baseline = 184,184
flex h rl rl row wrap-reverse rtl last baseline = 166,166
flex h lr rl row wrap-reverse rtl last baseline = 184,0
flex rl rl rl row wrap-reverse rtl last baseline = 167,166
flex rl lr rl row wrap-reverse rtl last baseline = 178,0
flex sl sl rl row wrap-reverse rtl last baseline = 12,0
flex rt rl rl row wrap-reverse rtl last baseline = 170,166
flex h empty rl row wrap-reverse rtl last baseline = 174,164
flex rl empty rl row wrap-reverse rtl last baseline = 175,164
flex margins rl row wrap-reverse rtl last baseline = 173,173,175
flex hh rl column nowrap ltr baseline = 10,0
flex h rl rl column nowrap ltr baseline = 0,4
flex h lr rl column nowrap ltr baseline = 0,4
flex rl rl rl column nowrap ltr baseline = 0,0
flex rl lr rl column nowrap ltr baseline = 0,0
flex sl sl rl column nowrap ltr baseline = 0,0
flex sr sr rl column nowrap ltr baseline = 0,0
flex rt rl rl column nowrap ltr baseline = 0,0
flex h empty rl column nowrap ltr baseline = 3,0
flex rl empty rl column nowrap ltr baseline = 7,0
flex margins rl column nowrap ltr baseline = 12,2,16
flex hh rl column nowrap ltr last baseline = 180,168
flex h rl rl column nowrap ltr last baseline = 176,186
flex h lr rl column nowrap ltr last baseline = 176,186
flex rl rl rl column nowrap ltr last baseline = 186,186
flex rl lr rl column nowrap ltr last baseline = 186,186
flex sl sl rl column nowrap ltr last baseline = 186,186
flex sr sr rl column nowrap ltr last baseline = 186,186
flex rt rl rl column nowrap ltr last baseline = 186,186
flex h empty rl column nowrap ltr last baseline = 169,172
flex rl empty rl column nowrap ltr last baseline = 179,172
flex margins rl column nowrap ltr last baseline = 172,160,182
flex hh rl column wrap-reverse ltr baseline = 178,168
flex h rl rl column wrap-reverse ltr baseline = 180,184
flex h lr rl column wrap-reverse ltr baseline = 180,184
flex rl rl rl column wrap-reverse ltr baseline = 186,186
flex rl lr rl column wrap-reverse ltr baseline = 186,186
flex sl sl rl column wrap-reverse ltr baseline = 186,186
flex sr sr rl column wrap-reverse ltr baseline = 186,186
flex rt rl rl column wrap-reverse ltr baseline = 186,186
flex h empty rl column wrap-reverse ltr baseline = 175,172
flex rl empty rl column wrap-reverse ltr baseline = 179,172
flex margins rl column wrap-reverse ltr baseline = 173,163,177
flex hh rl column wrap-reverse ltr last baseline = 12,0
flex h rl rl column wrap-reverse ltr last baseline = 0,10
flex h lr rl column wrap-reverse ltr last baseline = 0,10
flex rl rl rl column wrap-reverse ltr last baseline = 0,0
flex rl lr rl column wrap-reverse ltr last baseline = 0,0
flex sl sl rl column wrap-reverse ltr last baseline = 0,0
flex sr sr rl column wrap-reverse ltr last baseline = 0,0
flex rt rl rl column wrap-reverse ltr last baseline = 0,0
flex h empty rl column wrap-reverse ltr last baseline = 0,3
flex rl empty rl column wrap-reverse ltr last baseline = 7,0
flex margins rl column wrap-reverse ltr last baseline = 14,2,24
flex hh lr row nowrap ltr baseline = 0,0
flex h rl lr row nowrap ltr baseline = 0,166
flex h lr lr row nowrap ltr baseline = 6,0
flex rl rl lr row nowrap ltr baseline = 173,166
flex rl lr lr row nowrap ltr baseline = 178,0
flex sr sr lr row nowrap ltr baseline = 168,166
flex rt rl lr row nowrap ltr baseline = 178,166
flex h empty lr row nowrap ltr baseline = 10,0
flex rl empty lr row nowrap ltr baseline = 167,164
flex margins lr row nowrap ltr baseline = 9,9,175
flex hh lr row nowrap ltr last baseline = 184,184
flex h rl lr row nowrap ltr last baseline = 184,0
flex h lr lr row nowrap ltr last baseline = 184,164
flex rl rl lr row nowrap ltr last baseline = 1,0
flex rl lr lr row nowrap ltr last baseline = 0,166
flex sr sr lr row nowrap ltr last baseline = 0,0
flex rt rl lr row nowrap ltr last baseline = 4,0
flex h empty lr row nowrap ltr last baseline = 174,164
flex rl empty lr row nowrap ltr last baseline = 11,0
flex margins lr row nowrap ltr last baseline = 178,178,9
flex hh lr row nowrap rtl baseline = 0,0
flex h rl lr row nowrap rtl baseline = 0,166
flex h lr lr row nowrap rtl baseline = 6,0
flex rl rl lr row nowrap rtl baseline = 173,166
flex rl lr lr row nowrap rtl baseline = 178,0
flex sr sr lr row nowrap rtl baseline = 168,166
flex rt rl lr row nowrap rtl baseline = 178,166
flex h empty lr row nowrap rtl baseline = 10,0
flex rl empty lr row nowrap rtl baseline = 167,164
flex margins lr row nowrap rtl baseline = 9,9,175
flex hh lr row nowrap rtl last baseline = 184,184
flex h rl lr row nowrap rtl last baseline = 184,0
flex h lr lr row nowrap rtl last baseline = 184,164
flex rl rl lr row nowrap rtl last baseline = 1,0
flex rl lr lr row nowrap rtl last baseline = 0,166
flex sr sr lr row nowrap rtl last baseline = 0,0
flex rt rl lr row nowrap rtl last baseline = 4,0
flex h empty lr row nowrap rtl last baseline = 174,164
flex rl empty lr row nowrap rtl last baseline = 11,0
flex margins lr row nowrap rtl last baseline = 178,178,9
flex hh lr row wrap-reverse ltr baseline = 184,184
flex h rl lr row wrap-reverse ltr baseline = 184,0
flex h lr lr row wrap-reverse ltr baseline = 172,166
flex rl rl lr row wrap-reverse ltr baseline = 7,0
flex rl lr lr row wrap-reverse ltr baseline = 0,166
flex sr sr lr row wrap-reverse ltr baseline = 2,0
flex rt rl lr row wrap-reverse ltr baseline = 12,0
flex h empty lr row wrap-reverse ltr baseline = 174,164
flex rl empty lr row wrap-reverse ltr baseline = 3,0
flex margins lr row wrap-reverse ltr baseline = 178,178,9
flex hh lr row wrap-reverse ltr last baseline = 0,0
flex h rl lr row wrap-reverse ltr last baseline = 0,166
flex h lr lr row wrap-reverse ltr last baseline = 20,0
flex rl rl lr row wrap-reverse ltr last baseline = 167,166
flex rl lr lr row wrap-reverse ltr last baseline = 178,0
flex sr sr lr row wrap-reverse ltr last baseline = 166,166
flex rt rl lr row wrap-reverse ltr last baseline = 170,166
flex h empty lr row wrap-reverse ltr last baseline = 10,0
flex rl empty lr row wrap-reverse ltr last baseline = 175,164
flex margins lr row wrap-reverse ltr last baseline = 9,9,175
flex hh lr row wrap-reverse rtl baseline = 184,184
flex h rl lr row wrap-reverse rtl baseline = 184,0
flex h lr lr row wrap-reverse rtl baseline = 172,166
flex rl rl lr row wrap-reverse rtl baseline = 7,0
flex rl lr lr row wrap-reverse rtl baseline = 0,166
flex sr sr lr row wrap-reverse rtl baseline = 2,0
flex rt rl lr row wrap-reverse rtl baseline = 12,0
flex h empty lr row wrap-reverse rtl baseline = 174,164
flex rl empty lr row wrap-reverse rtl baseline = 3,0
flex margins lr row wrap-reverse rtl baseline = 178,178,9
flex hh lr row wrap-reverse rtl last baseline = 0,0
flex h rl lr row wrap-reverse rtl last baseline = 0,166
flex h lr lr row wrap-reverse rtl last baseline = 20,0
flex rl rl lr row wrap-reverse rtl last baseline = 167,166
flex rl lr lr row wrap-reverse rtl last baseline = 178,0
flex sr sr lr row wrap-reverse rtl last baseline = 166,166
flex rt rl lr row wrap-reverse rtl last baseline = 170,166
flex h empty lr row wrap-reverse rtl last baseline = 10,0
flex rl empty lr row wrap-reverse rtl last baseline = 175,164
flex margins lr row wrap-reverse rtl last baseline = 9,9,175
flex hh lr column nowrap ltr baseline = 10,0
flex h rl lr column nowrap ltr baseline = 0,4
flex h lr lr column nowrap ltr baseline = 0,4
flex rl rl lr column nowrap ltr baseline = 0,0
flex rl lr lr column nowrap ltr baseline = 0,0
flex sl sl lr column nowrap ltr baseline = 0,0
flex sr sr lr column nowrap ltr baseline = 0,0
flex rt rl lr column nowrap ltr baseline = 0,0
flex h empty lr column nowrap ltr baseline = 3,0
flex rl empty lr column nowrap ltr baseline = 7,0
flex margins lr column nowrap ltr baseline = 12,2,16
flex hh lr column nowrap ltr last baseline = 180,168
flex h rl lr column nowrap ltr last baseline = 176,186
flex h lr lr column nowrap ltr last baseline = 176,186
flex rl rl lr column nowrap ltr last baseline = 186,186
flex rl lr lr column nowrap ltr last baseline = 186,186
flex sl sl lr column nowrap ltr last baseline = 186,186
flex sr sr lr column nowrap ltr last baseline = 186,186
flex rt rl lr column nowrap ltr last baseline = 186,186
flex h empty lr column nowrap ltr last baseline = 169,172
flex rl empty lr column nowrap ltr last baseline = 179,172
flex margins lr column nowrap ltr last baseline = 172,160,182
flex hh lr column wrap-reverse ltr baseline = 178,168
flex h rl lr column wrap-reverse ltr baseline = 180,184
flex h lr lr column wrap-reverse ltr baseline = 180,184
flex rl rl lr column wrap-reverse ltr baseline = 186,186
flex rl lr lr column wrap-reverse ltr baseline = 186,186
flex sl sl lr column wrap-reverse ltr baseline = 186,186
flex sr sr lr column wrap-reverse ltr baseline = 186,186
flex rt rl lr column wrap-reverse ltr baseline = 186,186
flex h empty lr column wrap-reverse ltr baseline = 175,172
flex rl empty lr column wrap-reverse ltr baseline = 179,172
flex margins lr column wrap-reverse ltr baseline = 173,163,177
flex hh lr column wrap-reverse ltr last baseline = 12,0
flex h rl lr column wrap-reverse ltr last baseline = 0,10
flex h lr lr column wrap-reverse ltr last baseline = 0,10
flex rl rl lr column wrap-reverse ltr last baseline = 0,0
flex rl lr lr column wrap-reverse ltr last baseline = 0,0
flex sl sl lr column wrap-reverse ltr last baseline = 0,0
flex sr sr lr column wrap-reverse ltr last baseline = 0,0
flex rt rl lr column wrap-reverse ltr last baseline = 0,0
flex h empty lr column wrap-reverse ltr last baseline = 0,3
flex rl empty lr column wrap-reverse ltr last baseline = 7,0
flex margins lr column wrap-reverse ltr last baseline = 14,2,24
flex hh rt row nowrap ltr baseline = 184,184
flex h rl rt row nowrap ltr baseline = 184,162
flex h lr rt row nowrap ltr baseline = 184,0
flex rl rl rt row nowrap ltr baseline = 173,166
flex rl lr rt row nowrap ltr baseline = 178,0
flex sl sl rt row nowrap ltr baseline = 10,0
flex rt rl rt row nowrap ltr baseline = 178,166
flex h empty rt row nowrap ltr baseline = 164,164
flex rl empty rt row nowrap ltr baseline = 149,164
flex margins rt row nowrap ltr baseline = 178,178,164
flex hh rt row nowrap ltr last baseline = 0,0
flex h rl rt row nowrap ltr last baseline = 8,0
flex h lr rt row nowrap ltr last baseline = 0,166
flex rl rl rt row nowrap ltr last baseline = 1,0
flex rl lr rt row nowrap ltr last baseline = 0,166
flex sl sl rt row nowrap ltr last baseline = 178,166
flex rt rl rt row nowrap ltr last baseline = 4,0
flex h empty rt row nowrap ltr last baseline = 0,0
flex rl empty rt row nowrap ltr last baseline = 0,7
flex margins rt row nowrap ltr last baseline = 15,15,9
flex hh rt row nowrap rtl baseline = 184,184
flex h rl rt row nowrap rtl baseline = 184,162
flex h lr rt row nowrap rtl baseline = 184,0
flex rl rl rt row nowrap rtl baseline = 173,166
flex rl lr rt row nowrap rtl baseline = 178,0
flex sl sl rt row nowrap rtl baseline = 10,0
flex rt rl rt row nowrap rtl baseline = 178,166
flex h empty rt row nowrap rtl baseline = 164,164
flex rl empty rt row nowrap rtl baseline = 149,164
flex margins rt row nowrap rtl baseline = 178,178,164
flex hh rt row nowrap rtl last baseline = 0,0
flex h rl rt row nowrap rtl last baseline = 8,0
flex h lr rt row nowrap rtl last baseline = 0,166
flex rl rl rt row nowrap rtl last baseline = 1,0
flex rl lr rt row nowrap rtl last baseline = 0,166
flex sl sl rt row nowrap rtl last baseline = 178,166
flex rt rl rt row nowrap rtl last baseline = 4,0
flex h empty rt row nowrap rtl last baseline = 0,0
flex rl empty rt row nowrap rtl last baseline = 0,7
flex margins rt row nowrap rtl last baseline = 15,15,9
flex hh rt row wrap-reverse ltr baseline = 0,0
flex h rl rt row wrap-reverse ltr baseline = 22,0
flex h lr rt row wrap-reverse ltr baseline = 0,166
flex rl rl rt row wrap-reverse ltr baseline = 7,0
flex rl lr rt row wrap-reverse ltr baseline = 0,166
flex sl sl rt row wrap-reverse ltr baseline = 176,166
flex rt rl rt row wrap-reverse ltr baseline = 12,0
flex h empty rt row wrap-reverse ltr baseline = 0,0
flex rl empty rt row wrap-reverse ltr baseline = 0,15
flex margins rt row wrap-reverse ltr baseline = 23,23,9
flex hh rt row wrap-reverse ltr last baseline = 184,184
flex h rl rt row wrap-reverse ltr last baseline = 174,166
flex h lr rt row wrap-reverse ltr last baseline = 184,0
flex rl rl rt row wrap-reverse ltr last baseline = 167,166
flex rl lr rt row wrap-reverse ltr last baseline = 178,0
flex sl sl rt row wrap-reverse ltr last baseline = 12,0
flex rt rl rt row wrap-reverse ltr last baseline = 170,166
flex h empty rt row wrap-reverse ltr last baseline = 164,164
flex rl empty rt row wrap-reverse ltr last baseline = 157,164
flex margins rt row wrap-reverse ltr last baseline = 178,178,172
flex hh rt row wrap-reverse rtl baseline = 0,0
flex h rl rt row wrap-reverse rtl baseline = 22,0
flex h lr rt row wrap-reverse rtl baseline = 0,166
flex rl rl rt row wrap-reverse rtl baseline = 7,0
flex rl lr rt row wrap-reverse rtl baseline = 0,166
flex sl sl rt row wrap-reverse rtl baseline = 176,166
flex rt rl rt row wrap-reverse rtl baseline = 12,0
flex h empty rt row wrap-reverse rtl baseline = 0,0
flex rl empty rt row wrap-reverse rtl baseline = 0,15
flex margins rt row wrap-reverse rtl baseline = 23,23,9
flex hh rt row wrap-reverse rtl last baseline = 184,184
flex h rl rt row wrap-reverse rtl last baseline = 174,166
flex h lr rt row wrap-reverse rtl last baseline = 184,0
flex rl rl rt row wrap-reverse rtl last baseline = 167,166
flex rl lr rt row wrap-reverse rtl last baseline = 178,0
flex sl sl rt row wrap-reverse rtl last baseline = 12,0
flex rt rl rt row wrap-reverse rtl last baseline = 170,166
flex h empty rt row wrap-reverse rtl last baseline = 164,164
flex rl empty rt row wrap-reverse rtl last baseline = 157,164
flex margins rt row wrap-reverse rtl last baseline = 178,178,172
flex hh rt column nowrap ltr baseline = 10,0
flex h rl rt column nowrap ltr baseline = 3,0
flex h lr rt column nowrap ltr baseline = 3,0
flex rl rl rt column nowrap ltr baseline = 0,0
flex rl lr rt column nowrap ltr baseline = 0,0
flex sl sl rt column nowrap ltr baseline = 0,0
flex sr sr rt column nowrap ltr baseline = 0,0
flex rt rl rt column nowrap ltr baseline = 0,0
flex h empty rt column nowrap ltr baseline = 17,0
flex rl empty rt column nowrap ltr baseline = 14,0
flex margins rt column nowrap ltr baseline = 12,2,9
flex hh rt column nowrap ltr last baseline = 180,168
flex h rl rt column nowrap ltr last baseline = 180,183
flex h lr rt column nowrap ltr last baseline = 180,183
flex rl rl rt column nowrap ltr last baseline = 186,186
flex rl lr rt column nowrap ltr last baseline = 186,186
flex sl sl rt column nowrap ltr last baseline = 186,186
flex sr sr rt column nowrap ltr last baseline = 186,186
flex rt rl rt column nowrap ltr last baseline = 186,186
flex h empty rt column nowrap ltr last baseline = 180,169
flex rl empty rt column nowrap ltr last baseline = 186,172
flex margins rt column nowrap ltr last baseline = 173,161,176
flex hh rt column wrap-reverse ltr baseline = 178,168
flex h rl rt column wrap-reverse ltr baseline = 180,177
flex h lr rt column wrap-reverse ltr baseline = 180,177
flex rl rl rt column wrap-reverse ltr baseline = 186,186
flex rl lr rt column wrap-reverse ltr baseline = 186,186
flex sl sl rt column wrap-reverse ltr baseline = 186,186
flex sr sr rt column wrap-reverse ltr baseline = 186,186
flex rt rl rt column wrap-reverse ltr baseline = 186,186
flex h empty rt column wrap-reverse ltr baseline = 180,163
flex rl empty rt column wrap-reverse ltr baseline = 186,172
flex margins rt column wrap-reverse ltr baseline = 173,163,170
flex hh rt column wrap-reverse ltr last baseline = 12,0
flex h rl rt column wrap-reverse ltr last baseline = 0,3
flex h lr rt column wrap-reverse ltr last baseline = 0,3
flex rl rl rt column wrap-reverse ltr last baseline = 0,0
flex rl lr rt column wrap-reverse ltr last baseline = 0,0
flex sl sl rt column wrap-reverse ltr last baseline = 0,0
flex sr sr rt column wrap-reverse ltr last baseline = 0,0
flex rt rl rt column wrap-reverse ltr last baseline = 0,0
flex h empty rt column wrap-reverse ltr last baseline = 11,0
flex rl empty rt column wrap-reverse ltr last baseline = 14,0
flex margins rt column wrap-reverse ltr last baseline = 14,2,17
size row baseline = 32x64 0,20 16,0
size row reverse baseline = 32x64 0,20 16,0
size row wrap baseline = 36x128 0,20 16,0 0,84 16,64
size column baseline = 34x28 12,0 0,14
size column rl baseline = 34x34 0,0 0,20
size column rl baseline rtl = 34x28 7,0 0,14
size vertical row baseline = 34x28 12,0 0,14
size vertical column baseline = 32x44 0,20 16,0
size row last baseline = 32x44 0,0 16,6
size row reverse last baseline = 32x44 0,0 16,6
size row wrap last baseline = 36x88 0,0 16,6 0,44 16,50
size column last baseline = 34x28 0,0 0,14
size column rl last baseline = 34x34 18,0 0,20
size column rl last baseline rtl = 34x28 1,0 0,14
size vertical row last baseline = 34x28 0,0 0,14
size vertical column last baseline = 32x44 0,0 16,6
size auto margin = 48x100 0,80 16,0 32,8
size stretch = 32x44 0,0 16,0
WANT

timeout 120 "$browser" --run --settle-ms=1500 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -E '^(flex|size) .* = [-0-9]' "$work/out" > "$work/actual"
if diff "$work/expected" "$work/actual" > "$work/diff"; then
	echo "browser-flex-baseline-modes-host-test: PASS"
	exit 0
fi
cat "$work/diff"
echo "browser-flex-baseline-modes-host-test: FAIL"
exit 1
