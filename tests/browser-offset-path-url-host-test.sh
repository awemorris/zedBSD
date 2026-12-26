#!/bin/sh
# Verifies unresolved same-document offset-path: url(#id) fallback to
# path("m 0 0") positioning and fixed containing-block behavior, references
# to shapes (which are not followed yet: the box is not moved), empty and
# external url() handling, ::before boxes, dynamic target add/remove,
# <base href>, and shadow tree scoping.
# Last line: browser-offset-path-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offset-path-url-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-offset-path-url-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-offset-path-url.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
.k{position:absolute;left:30px;top:20px;width:20px;height:10px}
#root{position:relative;width:200px;height:100px;left:0;top:0}
</style>
<svg id=svg width=0 height=0 style="position:absolute"><path id=p d="M 0 0 L 0 80"/><circle id=c cx=20 cy=20 r=10 /><g id=g></g><path id=nod /></svg>
<div id=d></div>
<div id=root></div>
<div id=host style="position:relative;width:200px;height:100px"></div>
<svg width=0 height=0 style="position:absolute"><path id="図形" d="M 0 0 L 0 80"/><path id="a b" d="M 0 0 L 0 80"/><path id=long d="M 0 0 L 0 80"/></svg>
<div id=host2 style="position:relative;width:200px;height:100px"></div>
<style>
.pb{height:0;position:relative}
.pb::before{content:"";position:absolute;left:30px;top:20px;width:20px;height:10px}
#pb1::before{offset-path:url(#p)}
#pb2::before{offset-path:url(#nothing)}
</style>
<div style="position:relative;height:30px"><div id=pb1 class=pb></div></div>
<div style="position:relative;height:30px;margin-top:20px"><div id=pb2 class=pb></div></div>
<script>
function L(k,v){console.log('CASE '+k+' = '+v)}
function R(x){return Math.round(x*10)/10}
function boxOf(e,ref){var r=e.getBoundingClientRect(),q=ref.getBoundingClientRect();return [r.x-q.x,r.y-q.y,r.width,r.height].map(R).join(' ')}
onload=function(){
  ['url(#nothing)','url(#d)','url(#g)','url(#nod)','url("")','url(other.svg#x)'].forEach(function(u){
    [['',''],['','offset-distance:50%;offset-rotate:90deg'],['','offset-anchor:0px 0px']].forEach(function(x){
      var e=document.createElement('div');e.className='k';e.style.cssText='offset-path:'+u+';'+x[1];
      var f=document.createElement('div');f.style.cssText='position:fixed;left:0;top:0;width:5px;height:5px';e.append(f);
      root.append(e);
      var r=e.getBoundingClientRect(),fr=f.getBoundingClientRect();
      L(u+' '+x[1],boxOf(e,root)+' # fixed '+R(fr.x-r.x)+' '+R(fr.y-r.y));
      e.remove();
    });
  });

  // References to shapes, and references that cannot be judged: not moved.
  var LONG='x'.repeat(140);document.getElementById('long').id=LONG;
  ['url(#c)','url("#%70")','url("#図形")','url("#a b")','url("#a%20b")','url(#'+LONG+')','url(#'+LONG+'y)'].forEach(function(u){
    var e=document.createElement('div');e.className='k';e.style.offsetPath=u;
    root.append(e);
    L(u.length>40?'long'+(u.length-40):u,boxOf(e,root));
    e.remove();
  });

  // ::before boxes take the reference in their element's tree.
  [pb1,pb2].forEach(function(e){
    e.scrollIntoView();
    var r=e.getBoundingClientRect();
    var at=function(x,y){return document.elementFromPoint(r.x+x,r.y+y)===e?1:0};
    L(e.id+'_before',at(45,28)+' '+at(22,17));
  });

  // The target added and then removed by a script.
  var dyn=document.createElement('div');dyn.className='k';dyn.style.cssText='offset-path:url(#dyn)';
  root.append(dyn);
  var beforeAdd=boxOf(dyn,root);
  var np=document.createElementNS('http://www.w3.org/2000/svg','path');
  np.setAttribute('id','dyn');np.setAttribute('d','M 0 0 L 80 0');
  svg.append(np);
  dyn.style.width='21px';dyn.offsetWidth;dyn.style.width='20px';
  var afterAdd=boxOf(dyn,root);
  np.remove();
  dyn.style.width='21px';dyn.offsetWidth;dyn.style.width='20px';
  var afterRem=boxOf(dyn,root);
  L('dynamic_add_remove',beforeAdd+' -> '+afterAdd+' -> '+afterRem);
  dyn.remove();

  // Shadow tree element with url(#nothing)
  var sr=host.attachShadow({mode:'open'});
  sr.innerHTML='<style>.s{position:absolute;left:30px;top:20px;width:20px;height:10px;offset-path:url(#nothing)}</style><div class=s></div>';
  L('shadow_unresolved',boxOf(sr.querySelector('.s'),host));

  // A reference is looked up in the tree of its element alone.
  var sr2=host2.attachShadow({mode:'open'});
  sr2.innerHTML='<style>.s{position:absolute;left:30px;top:20px;width:20px;height:10px}</style><svg width=0 height=0 style="position:absolute"><g><path id=inner d="M 0 0 L 0 80"/></g></svg><div class=s id=own style="offset-path:url(#inner)"></div><div class=s id=light style="offset-path:url(#p)"></div>';
  L('shadow_own',boxOf(sr2.getElementById('own'),host2));
  L('shadow_light',boxOf(sr2.getElementById('light'),host2));
  var out=document.createElement('div');out.className='k';out.style.offsetPath='url(#inner)';
  root.append(out);
  L('light_to_shadow',boxOf(out,root));
  out.remove();
};
</script>
HTML

cat <<'HTML' > "$work/later.html"
<!DOCTYPE html><meta charset=utf-8><style>.s{width:20px;height:10px}</style>
<div id=sec><p>a</p><div id=wrap><div id=e class=s style="offset-path:url(#late)"></div></div></div>
<div id=sec2><div><div id=f class=s style="position:relative;offset-path:url(#early)"></div></div></div>
<svg width=10 height=10 id=sv><path id=early d="M 0 0 L 9 9"/></svg>
<script>
function B(x){var r=x.getBoundingClientRect(),q=x.parentNode.getBoundingClientRect();return Math.round(r.x-q.x)+' '+Math.round(r.y-q.y)}
function L(k){console.log('CASE '+k+' = '+B(e)+' / '+B(f))}
onload=function(){
  L('later_start');
  setTimeout(function(){
    var p=document.createElementNS('http://www.w3.org/2000/svg','path');p.id='late';p.setAttribute('d','M0 0L50 50');sv.append(p);
    setTimeout(function(){
      L('later_added');
      early.remove();
      setTimeout(function(){
        L('later_removed');
        sv.lastElementChild.id='early';
        setTimeout(function(){L('later_renamed')},30);
      },30);
    },30);
  },30);
};
</script>
HTML

cat <<'HTML' > "$work/base.html"
<!DOCTYPE html><meta charset=utf-8><base href="http://example.com/sub/">
<style>.k{position:absolute;left:30px;top:20px;width:20px;height:10px}#root{position:relative;width:200px;height:100px}</style>
<div id=root><div id=t class=k style="offset-path:url(#nothing)"></div></div>
<script>
onload=function(){
  var r=t.getBoundingClientRect(),q=root.getBoundingClientRect();
  console.log('CASE base_href = '+Math.round((r.x-q.x)*10)/10+' '+Math.round((r.y-q.y)*10)/10);
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE url(#nothing)  = 20 15 20 10 # fixed 0 0
CASE url(#nothing) offset-distance:50%;offset-rotate:90deg = 25 10 10 20 # fixed 5 0
CASE url(#nothing) offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url(#d)  = 20 15 20 10 # fixed 0 0
CASE url(#d) offset-distance:50%;offset-rotate:90deg = 25 10 10 20 # fixed 5 0
CASE url(#d) offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url(#g)  = 20 15 20 10 # fixed 0 0
CASE url(#g) offset-distance:50%;offset-rotate:90deg = 25 10 10 20 # fixed 5 0
CASE url(#g) offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url(#nod)  = 30 20 20 10 # fixed 0 0
CASE url(#nod) offset-distance:50%;offset-rotate:90deg = 30 20 20 10 # fixed 0 0
CASE url(#nod) offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url("")  = 30 20 20 10 # fixed 0 0
CASE url("") offset-distance:50%;offset-rotate:90deg = 30 20 20 10 # fixed 0 0
CASE url("") offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url(other.svg#x)  = 30 20 20 10 # fixed 0 0
CASE url(other.svg#x) offset-distance:50%;offset-rotate:90deg = 30 20 20 10 # fixed 0 0
CASE url(other.svg#x) offset-anchor:0px 0px = 30 20 20 10 # fixed 0 0
CASE url(#c) = 30 20 20 10
CASE url("#%70") = 30 20 20 10
CASE url("#図形") = 30 20 20 10
CASE url("#a b") = 30 20 20 10
CASE url("#a%20b") = 30 20 20 10
CASE long106 = 30 20 20 10
CASE long107 = 20 15 20 10
CASE pb1_before = 1 0
CASE pb2_before = 0 1
CASE dynamic_add_remove = 20 15 20 10 -> 30 20 20 10 -> 20 15 20 10
CASE shadow_unresolved = 20 15 20 10
CASE shadow_own = 30 20 20 10
CASE shadow_light = 20 15 20 10
CASE light_to_shadow = 20 15 20 10
CASE later_start = -10 -5 / 0 0
CASE later_added = 0 0 / 0 0
CASE later_removed = 0 0 / -10 -5
CASE later_renamed = -10 -5 / 0 0
CASE base_href = 20 15
EXP

for mode in "" "--threads"; do
	label=${mode:-single}
	{
		timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1
		timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/later.html" 2>&1
		timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/base.html" 2>&1
	} | sed -n 's/.*\(CASE .*\)/\1/p' > "$work/got-$label.txt"
	if ! diff -u "$work/expected.txt" "$work/got-$label.txt"; then
		echo "FAIL: mode=$label"
		failures=$((failures + 1))
	fi
done

if [ "$failures" -eq 0 ]; then
	echo "browser-offset-path-url-host-test: PASS"
	exit 0
fi
echo "browser-offset-path-url-host-test: FAIL"
exit 1
