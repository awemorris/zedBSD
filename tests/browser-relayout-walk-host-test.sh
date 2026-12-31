#!/bin/sh
# Checks that the walks over the boxes after a layout pass by the parts of the page that have nothing for them, and that
# what they do for the rest is as before.  On a page of 600 rows a script changes one letter and lays the page out, then
# asks for a box; the walks and the index of the boxes look at 2000 boxes at most for one change.  A second page gives,
# after several layouts, parts that were passed by an animation, a transition (on a box and on an element of display:
# contents), a query container and a frame, and hides an element a transition watches: each shows as it must.
# Last line: browser-relayout-walk-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-relayout-walk-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-relayout-walk.XXXXXX")}
name=browser-relayout-walk-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# The page of rows, with COUNT for the number of changes its script makes.
cat > "$work/count.in" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:14px sans-serif}
.row{display:flex;gap:8px;padding:6px 10px}.row .t{flex:1;min-width:0}.row .b{width:24px;height:24px;background:#abc}</style>
<ul id=list></ul><script>
var h='';for(var i=0;i<600;i++)h+='<li class=row><span class=b></span><span class=t>Item number '+i+' <a href=#>link</a> some words</span><button>x</button></li>';
list.innerHTML=h;document.body.offsetHeight;
setTimeout(function(){var s=list.children[300];for(var i=0;i<COUNT;i++){s.children[1].firstChild.data='Item '+i+' ';document.body.offsetHeight;s.getBoundingClientRect()}console.log('COUNT done')},100);
</script>
HTML

# The page whose parts change after they were passed by.
cat > "$work/parts.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:14px sans-serif}
.row{display:flex}.t{display:inline-block}.tr{transition:opacity .05s}@keyframes k{from{opacity:.5}to{opacity:1}}.an{animation:k .05s}
.cq{container-type:inline-size;width:100px}@container (min-width:50px){.cq b{color:rgb(1,2,3)}}</style>
<div id=list></div><p id=p>0</p><script>
var h='';for(var i=0;i<100;i++)h+='<div class=row id=r'+i+'><span class=t id=s'+i+'><b id=b'+i+'>x</b>'+(i==60?'<em id=c60 style=display:contents>y</em>':'')+'</span></div>';
list.innerHTML=h;document.body.offsetHeight;
var log=[];
function e(i){return document.getElementById(i)}
function lay(){p.firstChild.data+='.';document.body.offsetHeight}
function on(k){document.addEventListener(k,function(v){log.push(k+' '+v.target.id)})}
on('transitionrun');on('animationstart');
var steps=[
function(){e('s10').className='t tr';lay()},
function(){e('s10').className='t';lay()},
function(){e('b10').firstChild.data='z';lay();lay();lay()},
function(){e('s10').style.transition='opacity .05s';e('s10').style.opacity='0.5';lay()},
function(){e('s20').className='t an';lay()},
function(){e('s30').style.transition='opacity .05s';lay()},
function(){lay();e('r30').style.display='none';lay();e('s30').style.opacity='0.2';getComputedStyle(e('s30')).opacity;e('r30').style.display='';lay()},
function(){e('s40').className='t cq';lay()},
function(){var f=document.createElement('iframe');f.style.width='123px';f.style.height='40px';f.style.border='0';f.id='f';e('s50').appendChild(f);lay()},
function(){e('c60').style.transition='color .05s';lay()},
function(){e('c60').style.color='rgb(200,0,0)';lay()}];
var n=0;function step(){if(n<steps.length){steps[n++]();setTimeout(step,100);return}
setTimeout(function(){log.sort();console.log('EVENTS '+log.join(','));console.log('COLOR '+getComputedStyle(e('b40')).color);console.log('FRAME '+e('f').contentWindow.innerWidth)},300)}
setTimeout(step,100);
</script>
HTML

# Boxes the walks and the index looked at, for the page with COUNT changes.
looked() {
	sed "s/COUNT;/$1;/" "$work/count.in" > "$work/count$1.html"
	(cd "$work" && timeout 200 "$browser" --run --stats --settle-ms=2000 "count$1.html" >"count$1.log" 2>&1)
	grep -q 'COUNT done' "$work/count$1.log" || return 1
	sed -n 's/.* layout\.walk\.boxes\.count=\([0-9]*\).*/\1/p' "$work/count$1.log" | tail -1
}
base=$(looked 0)
made=$(looked 20)
if [ -n "$base" ] && [ -n "$made" ]; then
	each=$(((made - base) / 20))
	if [ "$each" -le 2000 ]; then
		echo "ok: boxes looked at for one change $each"
	else
		echo "FAIL: boxes looked at for one change $each (limit 2000)"
		failures=$((failures + 1))
	fi
else
	echo "FAIL: the page of rows did not run"
	failures=$((failures + 1))
fi

# A line of the second page's output.
expect() {
	found=$(sed -n "s/.*$1 /$1 /p" "$work/parts.log" | tail -1)
	if [ "$found" = "$2" ]; then
		echo "ok: $2"
	else
		echo "FAIL: expected $2, got ${found:-nothing}"
		failures=$((failures + 1))
	fi
}
(cd "$work" && timeout 100 "$browser" --run --settle-ms=5000 parts.html >parts.log 2>&1)
expect EVENTS 'EVENTS animationstart s20,transitionrun c60,transitionrun s10'
expect COLOR 'COLOR rgb(1, 2, 3)'
expect FRAME 'FRAME 123'

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
