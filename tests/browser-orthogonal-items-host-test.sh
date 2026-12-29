#!/bin/sh
# Checks the places of the items of vertical flex and grid containers that
# hold horizontal (orthogonal) items: rows, columns, tracks, alignment,
# auto and percentage margins, pictures, boxes out of the flow and nested
# containers, in every writing mode.
# Last line: browser-orthogonal-items-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-orthogonal-items-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-orthogonal-items}
name=browser-orthogonal-items-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:16px/20px sans-serif}.c{position:relative;width:300px;height:200px;border:0 solid}.i{writing-mode:horizontal-tb;background:#ccc}b{display:inline-block;width:20px;height:10px;vertical-align:top}</style><div id=r></div>
<script>
var M=['horizontal-tb','vertical-lr','vertical-rl','sideways-rl','sideways-lr'];
var r=document.getElementById('r');
function I(s,h){return '<div class=i style="'+(s||'')+'">'+(h||'')+'</div>'}
var K='<b></b><b></b><b></b>';
var X=[
['flex row','display:flex',I('width:50px;height:30px')+I('width:20px;height:40px')],
['flex row rtl','display:flex;direction:rtl',I('width:50px;height:30px')+I('width:20px;height:40px')],
['flex row grow','display:flex',I('width:50px;flex:1')+I('width:20px;flex:2')],
['flex row stretch','display:flex',I('',K)+I('height:40px',K)],
['flex row end','display:flex;align-items:flex-end;justify-content:center',I('width:50px;height:30px;margin:1px 2px 3px 4px')+I('width:20px;height:40px;padding:1px 2px 3px 4px')],
['flex row self','display:flex',I('width:50px;height:30px;align-self:self-start')+I('width:20px;height:40px;align-self:self-end')+I('width:20px;height:40px;align-self:self-start;direction:rtl')],
['flex row auto','display:flex',I('width:50px;height:30px;margin-left:auto')+I('width:20px;height:40px;margin:auto')],
['flex row wrap','display:flex;flex-wrap:wrap;align-content:flex-start',I('width:50px;height:120px')+I('width:20px;height:90px')+I('width:30px;height:100px')],
['flex col','display:flex;flex-direction:column',I('width:50px;height:30px')+I('width:20px;height:40px')],
['flex col grow','display:flex;flex-direction:column',I('flex:1')+I('flex:2;height:40px')],
['flex col content','display:flex;flex-direction:column',I('',K)+I('height:40px',K)],
['flex col self','display:flex;flex-direction:column',I('width:50px;height:30px;align-self:self-start')+I('width:20px;height:40px;align-self:self-end')+I('width:20px;height:40px;align-self:center')],
['flex col percent','display:flex;flex-direction:column',I('width:25%;height:50%;padding:10%')+I('width:20px;margin:5%')],
['flex mixed','display:flex','<div style="width:50px;height:30px"></div>'+I('width:20px;height:40px')],
['flex auto size','display:inline-flex;width:auto;height:auto',I('',K)+I('width:20px;height:40px')],
['flex abs','display:flex;align-items:center;justify-content:end',I('width:50px;height:30px')+'<div class=i style="position:absolute;width:20px;height:40px"></div>'],
['flex abs self','display:flex','<div class=i style="position:absolute;width:20px;height:40px;align-self:self-start"></div>'+'<div class=i style="position:absolute;width:20px;height:40px;align-self:self-end;direction:rtl"></div>'],
['flex canvas','display:flex;align-items:flex-start','<canvas class=i width=60 height=20></canvas><canvas class=i width=60 height=20 style="height:40px"></canvas>'],
['flex nested','display:flex',I('display:flex','<div style="width:30px;height:10px"></div><div style="width:10px;height:20px"></div>')+I('width:40px','<div style="writing-mode:vertical-rl;height:30px"><b></b></div>')],
['grid fixed','display:grid;grid-template:50px 80px/40px 60px',I()+I('width:20px;height:10px')+I('justify-self:end;width:20px;height:10px')+I('align-self:end;width:20px;height:10px')],
['grid rtl','display:grid;direction:rtl;grid-template:50px 80px/40px 60px',I()+I('width:20px;height:10px')],
['grid auto','display:grid;grid-template-columns:auto auto;justify-content:start;align-content:start',I('',K)+I('width:20px;height:40px')+I('width:70px;height:15px')],
['grid fr','display:grid;grid-template:1fr 2fr/1fr 3fr',I()+I()+I()+I()],
['grid self','display:grid;grid-template:80px 80px/90px 90px',I('width:20px;height:10px;align-self:self-start;justify-self:self-start')+I('width:20px;height:10px;align-self:self-end;justify-self:self-end')+I('width:20px;height:10px;align-self:self-start;justify-self:self-end;direction:rtl')],
['grid margin','display:grid;grid-template:80px/90px',I('width:20px;height:10px;margin:1px 2px 3px 4px')+I('width:20px;height:10px;margin:auto')],
['grid span','display:grid;grid-template:50px 80px/40px 60px;gap:5px 7px',I('grid-column:span 2;width:20px')+I('grid-row:span 2')],
['grid canvas','display:grid;grid-template:auto/auto auto;justify-content:start;align-content:start','<canvas class=i width=60 height=20></canvas><canvas class=i width=60 height=20 style="height:40px"></canvas>'],
['grid mixed','display:grid;grid-template:50px 80px/40px 60px','<div></div>'+I()+'<div style="width:10px;height:15px"></div>'],
['flex abs col self','display:flex;flex-direction:column','<div class=i style="position:absolute;width:20px;height:40px;align-self:self-start"></div><div class=i style="position:absolute;width:20px;height:40px;align-self:self-end;direction:rtl"></div>'],
['grid auto margins','display:grid;grid-template:80px 60px/90px 70px',I('width:20px;height:10px;margin:auto')+I('width:20px;height:10px;margin-left:auto')+I('width:20px;height:10px;margin-top:auto')+I('width:20px;height:10px;margin-bottom:auto;margin-right:auto;justify-self:end')],
['grid percent','display:grid;grid-template:80px 60px/90px 70px',I('width:20px;height:10px;padding:10%')+I('margin:10%')],
['grid in grid','display:grid;grid-template:100px/100px',I('display:grid;grid-template:30px/40px 50px','<div></div><div></div>')]
];
function run(out){for(var x of X)for(var m of M){
r.innerHTML='<style>.i{writing-mode:'+(m[0]=='h'?'vertical-rl':'horizontal-tb')+'}</style><div class=c style="writing-mode:'+m+';'+x[1]+'">'+x[2]+'</div>';var c=r.lastChild,o=c.getBoundingClientRect(),s=[o.width+'x'+o.height];
for(var e of c.querySelectorAll('div,canvas')){var q=e.getBoundingClientRect();s.push([q.left-o.left,q.top-o.top,q.width,q.height].map(function(v){return Math.round(v*10)/10}).join(','))}
out.push(x[0]+' '+m+' = '+s.join(' '))}
}
var S='data:image/svg+xml,'+encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="60" height="20"><rect width="60" height="20" fill="red"/></svg>');
var Y=[['row','display:flex;align-items:flex-start',['','height:40px','width:30px']],['row stretch','display:flex',['','height:40px','width:30px']],['row grow','display:flex;align-items:flex-start',['flex:1']],['col','display:flex;flex-direction:column;align-items:flex-start',['','height:40px','width:30px']],['col stretch','display:flex;flex-direction:column',['','height:40px','width:30px']]];
function images(out){for(var it of ['horizontal-tb','vertical-rl'])for(var x of Y)for(var m of ['horizontal-tb','vertical-lr','vertical-rl','sideways-lr']){
r.innerHTML='<div class=c style="writing-mode:'+m+';'+x[1]+'">'+x[2].map(function(s){return '<img src=\''+S+'\' style="writing-mode:'+it+';'+s+'">'}).join('')+'</div>';var c=r.firstChild,b=c.getBoundingClientRect();
out.push('img '+it+' '+x[0]+' '+m+' = '+[].map.call(c.children,function(e){var q=e.getBoundingClientRect();return [q.left-b.left,q.top-b.top,q.width,q.height].map(function(v){return Math.round(v*10)/10}).join(',')}).join(' '))}
}
function nested(out){var h='<p style="margin:0;width:20px;height:10px"></p>';for(var i=0;i<12;i++)h='<div style="display:'+(i%4<2?'flex':'grid')+';writing-mode:'+(i%2?'horizontal-tb':'vertical-rl')+'">'+h+'</div>';
r.innerHTML=h;var t=performance.now();var q=r.firstChild.getBoundingClientRect();out.push('nested height = '+q.height);out.push('nested quick = '+(performance.now()-t<1500))}
function all(){var out=[];run(out);images(out);nested(out);r.innerHTML='';for(var l of out)console.log(l);var p=document.createElement('pre');p.id='o';p.textContent=out.join('\n');document.body.append(p)}
var i=new Image;i.onload=function(){setTimeout(all,100)};i.src=S;
</script>
HTML

cat > "$work/want" <<'WANT'
flex row horizontal-tb = 300x200 0,0,50,30 50,0,20,40
flex row vertical-lr = 300x200 0,0,50,30 0,30,20,40
flex row vertical-rl = 300x200 250,0,50,30 280,30,20,40
flex row sideways-rl = 300x200 250,0,50,30 280,30,20,40
flex row sideways-lr = 300x200 0,170,50,30 0,130,20,40
flex row rtl horizontal-tb = 300x200 250,0,50,30 230,0,20,40
flex row rtl vertical-lr = 300x200 0,170,50,30 0,130,20,40
flex row rtl vertical-rl = 300x200 250,170,50,30 280,130,20,40
flex row rtl sideways-rl = 300x200 250,170,50,30 280,130,20,40
flex row rtl sideways-lr = 300x200 0,0,50,30 0,30,20,40
flex row grow horizontal-tb = 300x200 0,0,100,200 100,0,200,200
flex row grow vertical-lr = 300x200 0,0,50,66.7 0,66.7,20,133.3
flex row grow vertical-rl = 300x200 250,0,50,66.7 280,66.7,20,133.3
flex row grow sideways-rl = 300x200 250,0,50,66.7 280,66.7,20,133.3
flex row grow sideways-lr = 300x200 0,133.3,50,66.7 0,0,20,133.3
flex row stretch horizontal-tb = 300x200 0,0,20,200 20,0,20,40
flex row stretch vertical-lr = 300x200 0,0,300,20 0,20,300,40
flex row stretch vertical-rl = 300x200 0,0,300,20 0,20,300,40
flex row stretch sideways-rl = 300x200 0,0,300,20 0,20,300,40
flex row stretch sideways-lr = 300x200 0,180,300,20 0,140,300,40
flex row end horizontal-tb = 300x200 113,167,50,30 165,156,26,44
flex row end vertical-lr = 300x200 248,62,50,30 274,95,26,44
flex row end vertical-rl = 300x200 4,62,50,30 0,95,26,44
flex row end sideways-rl = 300x200 4,62,50,30 0,95,26,44
flex row end sideways-lr = 300x200 248,106,50,30 274,61,26,44
flex row self horizontal-tb = 300x200 0,0,50,30 50,160,20,40 70,160,20,40
flex row self vertical-lr = 300x200 0,0,50,30 280,30,20,40 280,70,20,40
flex row self vertical-rl = 300x200 0,0,50,30 280,30,20,40 280,70,20,40
flex row self sideways-rl = 300x200 0,0,50,30 280,30,20,40 280,70,20,40
flex row self sideways-lr = 300x200 0,170,50,30 280,130,20,40 280,90,20,40
flex row auto horizontal-tb = 300x200 76.7,0,50,30 203.3,80,20,40
flex row auto vertical-lr = 300x200 250,0,50,30 140,95,20,40
flex row auto vertical-rl = 300x200 250,0,50,30 140,95,20,40
flex row auto sideways-rl = 300x200 250,0,50,30 140,95,20,40
flex row auto sideways-lr = 300x200 250,170,50,30 140,65,20,40
flex row wrap horizontal-tb = 300x200 0,0,50,120 50,0,20,90 70,0,30,100
flex row wrap vertical-lr = 300x200 0,0,50,120 50,0,20,90 50,90,30,100
flex row wrap vertical-rl = 300x200 250,0,50,120 230,0,20,90 220,90,30,100
flex row wrap sideways-rl = 300x200 250,0,50,120 230,0,20,90 220,90,30,100
flex row wrap sideways-lr = 300x200 0,80,50,120 50,110,20,90 50,10,30,100
flex col horizontal-tb = 300x200 0,0,50,30 0,30,20,40
flex col vertical-lr = 300x200 0,0,50,30 50,0,20,40
flex col vertical-rl = 300x200 250,0,50,30 230,0,20,40
flex col sideways-rl = 300x200 250,0,50,30 230,0,20,40
flex col sideways-lr = 300x200 0,170,50,30 50,160,20,40
flex col grow horizontal-tb = 300x200 0,0,300,66.7 0,66.7,300,133.3
flex col grow vertical-lr = 300x200 0,0,100,200 100,0,200,40
flex col grow vertical-rl = 300x200 200,0,100,200 0,0,200,40
flex col grow sideways-rl = 300x200 200,0,100,200 0,0,200,40
flex col grow sideways-lr = 300x200 0,0,100,200 100,160,200,40
flex col content horizontal-tb = 300x200 0,0,300,30 0,30,300,40
flex col content vertical-lr = 300x200 0,0,60,200 60,0,60,40
flex col content vertical-rl = 300x200 240,0,60,200 180,0,60,40
flex col content sideways-rl = 300x200 240,0,60,200 180,0,60,40
flex col content sideways-lr = 300x200 0,0,60,200 60,160,60,40
flex col self horizontal-tb = 300x200 250,0,50,30 0,30,20,40 140,70,20,40
flex col self vertical-lr = 300x200 0,0,50,30 50,160,20,40 70,80,20,40
flex col self vertical-rl = 300x200 250,0,50,30 230,160,20,40 210,80,20,40
flex col self sideways-rl = 300x200 250,0,50,30 230,160,20,40 210,80,20,40
flex col self sideways-lr = 300x200 0,0,50,30 50,160,20,40 70,80,20,40
flex col percent horizontal-tb = 300x200 0,0,135,160 15,175,20,0
flex col percent vertical-lr = 300x200 0,0,115,140 125,10,20,180
flex col percent vertical-rl = 300x200 185,0,115,140 155,10,20,180
flex col percent sideways-rl = 300x200 185,0,115,140 155,10,20,180
flex col percent sideways-lr = 300x200 0,60,115,140 125,10,20,180
flex mixed horizontal-tb = 300x200 0,0,50,30 50,0,20,40
flex mixed vertical-lr = 300x200 0,0,50,30 0,30,20,40
flex mixed vertical-rl = 300x200 250,0,50,30 280,30,20,40
flex mixed sideways-rl = 300x200 250,0,50,30 280,30,20,40
flex mixed sideways-lr = 300x200 0,170,50,30 0,130,20,40
flex auto size horizontal-tb = 40x40 0,0,20,40 20,0,20,40
flex auto size vertical-lr = 60x60 0,0,60,20 0,20,20,40
flex auto size vertical-rl = 60x60 0,0,60,20 40,20,20,40
flex auto size sideways-rl = 60x60 0,0,60,20 40,20,20,40
flex auto size sideways-lr = 60x60 0,40,60,20 0,0,20,40
flex abs horizontal-tb = 300x200 250,85,50,30 280,80,20,40
flex abs vertical-lr = 300x200 125,170,50,30 140,160,20,40
flex abs vertical-rl = 300x200 125,170,50,30 140,160,20,40
flex abs sideways-rl = 300x200 125,170,50,30 140,160,20,40
flex abs sideways-lr = 300x200 125,0,50,30 140,0,20,40
flex abs self horizontal-tb = 300x200 0,0,20,40 0,0,20,40
flex abs self vertical-lr = 300x200 0,0,20,40 0,0,20,40
flex abs self vertical-rl = 300x200 0,0,20,40 0,0,20,40
flex abs self sideways-rl = 300x200 0,0,20,40 0,0,20,40
flex abs self sideways-lr = 300x200 0,160,20,40 0,160,20,40
flex canvas horizontal-tb = 300x200 0,0,60,20 60,0,120,40
flex canvas vertical-lr = 300x200 0,0,60,20 0,20,120,40
flex canvas vertical-rl = 300x200 240,0,60,20 180,20,120,40
flex canvas sideways-rl = 300x200 240,0,60,20 180,20,120,40
flex canvas sideways-lr = 300x200 0,180,60,20 0,140,120,40
flex nested horizontal-tb = 300x200 0,0,30,200 0,0,30,10 20,10,10,20 30,0,40,200 50,0,20,30
flex nested vertical-lr = 300x200 0,0,300,20 0,0,30,10 30,0,10,20 0,20,40,30 0,20,20,30
flex nested vertical-rl = 300x200 0,0,300,20 0,0,30,10 30,0,10,20 260,20,40,30 260,20,20,30
flex nested sideways-rl = 300x200 0,0,300,20 0,0,30,10 30,0,10,20 260,20,40,30 260,20,20,30
flex nested sideways-lr = 300x200 0,180,300,20 0,180,30,10 30,180,10,20 0,150,40,30 0,150,20,30
grid fixed horizontal-tb = 300x200 0,0,40,50 40,0,20,10 20,50,20,10 40,120,20,10
grid fixed vertical-lr = 300x200 0,0,50,40 0,40,20,10 50,30,20,10 110,40,20,10
grid fixed vertical-rl = 300x200 250,0,50,40 280,40,20,10 230,30,20,10 170,40,20,10
grid fixed sideways-rl = 300x200 250,0,50,40 280,40,20,10 230,30,20,10 170,40,20,10
grid fixed sideways-lr = 300x200 0,160,50,40 0,150,20,10 50,160,20,10 110,150,20,10
grid rtl horizontal-tb = 300x200 260,0,40,50 240,0,20,10
grid rtl vertical-lr = 300x200 0,160,50,40 0,150,20,10
grid rtl vertical-rl = 300x200 250,160,50,40 280,150,20,10
grid rtl sideways-rl = 300x200 250,160,50,40 280,150,20,10
grid rtl sideways-lr = 300x200 0,0,50,40 0,40,20,10
grid auto horizontal-tb = 300x200 0,0,70,40 70,0,20,40 0,40,70,15
grid auto vertical-lr = 300x200 0,0,60,20 0,20,20,40 60,0,70,15
grid auto vertical-rl = 300x200 240,0,60,20 280,20,20,40 170,0,70,15
grid auto sideways-rl = 300x200 240,0,60,20 280,20,20,40 170,0,70,15
grid auto sideways-lr = 300x200 0,180,60,20 0,140,20,40 60,185,70,15
grid fr horizontal-tb = 300x200 0,0,75,66.7 75,0,225,66.7 0,66.7,75,133.3 75,66.7,225,133.3
grid fr vertical-lr = 300x200 0,0,100,50 0,50,100,150 100,0,200,50 100,50,200,150
grid fr vertical-rl = 300x200 200,0,100,50 200,50,100,150 0,0,200,50 0,50,200,150
grid fr sideways-rl = 300x200 200,0,100,50 200,50,100,150 0,0,200,50 0,50,200,150
grid fr sideways-lr = 300x200 0,150,100,50 0,0,100,150 100,150,200,50 100,0,200,150
grid self horizontal-tb = 300x200 70,0,20,10 90,70,20,10 0,150,20,10
grid self vertical-lr = 300x200 0,0,20,10 60,170,20,10 140,80,20,10
grid self vertical-rl = 300x200 220,0,20,10 280,170,20,10 200,80,20,10
grid self sideways-rl = 300x200 220,0,20,10 280,170,20,10 200,80,20,10
grid self sideways-lr = 300x200 0,110,20,10 60,100,20,10 140,190,20,10
grid margin horizontal-tb = 300x200 4,1,20,10 35,135,20,10
grid margin vertical-lr = 300x200 4,1,20,10 180,40,20,10
grid margin vertical-rl = 300x200 278,1,20,10 100,40,20,10
grid margin sideways-rl = 300x200 278,1,20,10 100,40,20,10
grid margin sideways-lr = 300x200 4,187,20,10 180,150,20,10
grid span horizontal-tb = 300x200 0,0,20,50 0,55,40,145
grid span vertical-lr = 300x200 0,0,20,107 55,0,245,40
grid span vertical-rl = 300x200 280,0,20,107 0,0,245,40
grid span sideways-rl = 300x200 280,0,20,107 0,0,245,40
grid span sideways-lr = 300x200 0,93,20,107 55,160,245,40
grid canvas horizontal-tb = 300x200 0,0,60,20 60,0,120,40
grid canvas vertical-lr = 300x200 0,0,60,20 0,20,120,40
grid canvas vertical-rl = 300x200 240,0,60,20 180,20,120,40
grid canvas sideways-rl = 300x200 240,0,60,20 180,20,120,40
grid canvas sideways-lr = 300x200 0,180,60,20 0,140,120,40
grid mixed horizontal-tb = 300x200 0,0,40,50 40,0,60,50 0,50,10,15
grid mixed vertical-lr = 300x200 0,0,50,40 0,40,50,60 50,0,10,15
grid mixed vertical-rl = 300x200 250,0,50,40 250,40,50,60 240,0,10,15
grid mixed sideways-rl = 300x200 250,0,50,40 250,40,50,60 240,0,10,15
grid mixed sideways-lr = 300x200 0,160,50,40 0,100,50,60 50,185,10,15
flex abs col self horizontal-tb = 300x200 280,0,20,40 0,0,20,40
flex abs col self vertical-lr = 300x200 0,0,20,40 0,160,20,40
flex abs col self vertical-rl = 300x200 280,0,20,40 280,160,20,40
flex abs col self sideways-rl = 300x200 280,0,20,40 280,160,20,40
flex abs col self sideways-lr = 300x200 0,0,20,40 0,160,20,40
grid auto margins horizontal-tb = 300x200 35,35,20,10 140,0,20,10 0,130,20,10 90,80,20,10
grid auto margins vertical-lr = 300x200 30,40,20,10 60,90,20,10 80,80,20,10 80,90,20,10
grid auto margins vertical-rl = 300x200 250,40,20,10 280,90,20,10 200,80,20,10 160,90,20,10
grid auto margins sideways-rl = 300x200 250,40,20,10 280,90,20,10 200,80,20,10 160,90,20,10
grid auto margins sideways-lr = 300x200 30,150,20,10 60,100,20,10 80,190,20,10 80,40,20,10
grid percent horizontal-tb = 300x200 0,0,38,28 97,7,56,66
grid percent vertical-lr = 300x200 0,0,38,28 7,97,66,56
grid percent vertical-rl = 300x200 262,0,38,28 227,97,66,56
grid percent sideways-rl = 300x200 262,0,38,28 227,97,66,56
grid percent sideways-lr = 300x200 0,172,38,28 7,47,66,56
grid in grid horizontal-tb = 300x200 0,0,100,100 70,0,30,40 70,40,30,50
grid in grid vertical-lr = 300x200 0,0,100,100 0,0,40,30 40,0,50,30
grid in grid vertical-rl = 300x200 200,0,100,100 200,0,40,30 240,0,50,30
grid in grid sideways-rl = 300x200 200,0,100,100 200,0,40,30 240,0,50,30
grid in grid sideways-lr = 300x200 0,100,100,100 0,100,40,30 40,100,50,30
img horizontal-tb row horizontal-tb = 0,0,60,20 60,0,120,40 180,0,30,10
img horizontal-tb row vertical-lr = 0,0,60,20 0,20,120,40 0,60,30,10
img horizontal-tb row vertical-rl = 240,0,60,20 180,20,120,40 270,60,30,10
img horizontal-tb row sideways-lr = 0,180,60,20 0,140,120,40 0,130,30,10
img horizontal-tb row stretch horizontal-tb = 0,0,600,200 600,0,120,40 720,0,30,200
img horizontal-tb row stretch vertical-lr = 0,0,300,100 0,100,300,40 0,140,30,10
img horizontal-tb row stretch vertical-rl = 0,0,300,100 0,100,300,40 270,140,30,10
img horizontal-tb row stretch sideways-lr = 0,100,300,100 0,60,300,40 0,50,30,10
img horizontal-tb row grow horizontal-tb = 0,0,300,100
img horizontal-tb row grow vertical-lr = 0,0,600,200
img horizontal-tb row grow vertical-rl = -300,0,600,200
img horizontal-tb row grow sideways-lr = 0,0,600,200
img horizontal-tb col horizontal-tb = 0,0,60,20 0,20,120,40 0,60,30,10
img horizontal-tb col vertical-lr = 0,0,60,20 60,0,120,40 180,0,30,10
img horizontal-tb col vertical-rl = 240,0,60,20 120,0,120,40 90,0,30,10
img horizontal-tb col sideways-lr = 0,180,60,20 60,160,120,40 180,190,30,10
img horizontal-tb col stretch horizontal-tb = 0,0,300,100 0,100,300,40 0,140,30,10
img horizontal-tb col stretch vertical-lr = 0,0,600,200 600,0,120,40 720,0,30,200
img horizontal-tb col stretch vertical-rl = -300,0,600,200 -420,0,120,40 -450,0,30,200
img horizontal-tb col stretch sideways-lr = 0,0,600,200 600,160,120,40 720,0,30,200
img vertical-rl row horizontal-tb = 0,0,60,20 60,0,120,40 180,0,30,10
img vertical-rl row vertical-lr = 0,0,60,20 0,20,120,40 0,60,30,10
img vertical-rl row vertical-rl = 240,0,60,20 180,20,120,40 270,60,30,10
img vertical-rl row sideways-lr = 0,180,60,20 0,140,120,40 0,130,30,10
img vertical-rl row stretch horizontal-tb = 0,0,600,200 600,0,120,40 720,0,30,200
img vertical-rl row stretch vertical-lr = 0,0,300,100 0,100,300,40 0,140,30,10
img vertical-rl row stretch vertical-rl = 0,0,300,100 0,100,300,40 270,140,30,10
img vertical-rl row stretch sideways-lr = 0,100,300,100 0,60,300,40 0,50,30,10
img vertical-rl row grow horizontal-tb = 0,0,300,100
img vertical-rl row grow vertical-lr = 0,0,600,200
img vertical-rl row grow vertical-rl = -300,0,600,200
img vertical-rl row grow sideways-lr = 0,0,600,200
img vertical-rl col horizontal-tb = 0,0,60,20 0,20,120,40 0,60,30,10
img vertical-rl col vertical-lr = 0,0,60,20 60,0,120,40 180,0,30,10
img vertical-rl col vertical-rl = 240,0,60,20 120,0,120,40 90,0,30,10
img vertical-rl col sideways-lr = 0,180,60,20 60,160,120,40 180,190,30,10
img vertical-rl col stretch horizontal-tb = 0,0,300,100 0,100,300,40 0,140,30,10
img vertical-rl col stretch vertical-lr = 0,0,600,200 600,0,120,40 720,0,30,200
img vertical-rl col stretch vertical-rl = -300,0,600,200 -420,0,120,40 -450,0,30,200
img vertical-rl col stretch sideways-lr = 0,0,600,200 600,160,120,40 720,0,30,200
nested height = 10
nested quick = true
WANT

# The checking run lays everything out again where a kept layout would answer, so the nest of 12 levels would take
# too long: it reads a copy with 4 levels, whose sizes are the same.
sed 's/i<12/i<4/' "$work/test.html" > "$work/test-verify.html"

flags="--run --settle-ms=1500 --width=800 --height=600"
failed=0
for mode in single threads verify; do
	if [ "$mode" = "threads" ]; then
		BROWSER_LAYOUT_PARALLEL=on BROWSER_LAYOUT_THREADS=4 BROWSER_LAYOUT_GRAIN=0 timeout 120 "$browser" $flags --threads "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	elif [ "$mode" = "verify" ]; then
		BROWSER_LAYOUT_MEMO_VERIFY=1 BROWSER_LAYOUT_PARALLEL=0 timeout 120 "$browser" $flags "$work/test-verify.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	else
		BROWSER_LAYOUT_PARALLEL=0 timeout 120 "$browser" $flags "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	fi
	grep -E '^[a-z -]+ = [-0-9t]' "$work/out-$mode" > "$work/got-$mode"
	if ! diff -u "$work/want" "$work/got-$mode"; then
		echo "mismatch in mode=$mode"
		failed=1
	fi
done

if [ "$failed" -eq 0 ] && cmp -s "$work/got-single" "$work/got-threads" && cmp -s "$work/got-single" "$work/got-verify"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
