#!/bin/sh
# Checks that the layout takes the boxes of the previous tree on a page with counters and quotes, and that what it takes
# numbers as a layout made whole does.  Each page holds nested lists, counters (counter-reset, counter-increment,
# counter-set, list-item, the value, start and reversed attributes), quotes, display: contents, style containment and
# ::marker content, and a script changes it at random and lays it out after each change.  The browser compares every
# layout that took boxes with one made whole (BROWSER_LAYOUT_CACHE=verify): there is no difference, and boxes are taken.
# Last line: browser-layout-reuse-counters-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-counters-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-layout-reuse-counters.XXXXXX")}
name=browser-layout-reuse-counters-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# The page, with SEED for the number its script draws its pages and changes from.
cat > "$work/page.in" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body{margin:4px;width:700px}
.r{counter-reset:a}.r2{counter-reset:a 5 b}.i{counter-increment:a}.i2{counter-increment:b 2}.s{counter-set:a 9}
.li{counter-reset:list-item 3}.lii{counter-increment:list-item 2}
.q::before{content:"[" counter(a) "." counters(b,"-") "]"}.qa::after{content:counter(list-item)}
.o::before{content:open-quote}.o::after{content:close-quote}.n::before{content:no-open-quote}
.m::marker{content:counter(a) "> "}.c{display:contents}.h{display:none}.k{contain:style}.f{display:flow-root}
.L{display:list-item;margin-left:30px}.x{color:red}.w{padding-left:7px}.b{display:inline-block}.D{list-style:decimal}
</style><body><script>
var S=SEED;function R(n){S=(S*1103515245+12345)&0x7fffffff;return (S>>8)%n}
var T=["div","div","p","ol","ul","li","li","span","section","q","ol"],C=["r","r2","i","i2","s","li","lii","q","q","qa","o","n","m","c","h","k","f","L","x","w","b","D","","","","","","","",""];
function mk(d){var e=document.createElement(T[R(T.length)]);if(R(3)==0)e.className=C[R(C.length)];
 if(e.tagName=="LI"&&R(6)==0)e.setAttribute("value",R(20));if(e.tagName=="OL"&&R(5)==0)e.setAttribute(R(2)?"reversed":"start",R(9)+1);
 e.appendChild(document.createTextNode("t"+R(100)+" "));var n=d>4?0:R(5);for(var i=0;i<n;i++)e.appendChild(mk(d+1));return e}
for(var i=0;i<14;i++)document.body.appendChild(mk(0));
onload=function(){document.body.offsetHeight;for(var i=0;i<60;i++){var a=document.body.querySelectorAll("body *:not(script)");if(a.length<20){document.body.appendChild(mk(0));continue}
 var e=a[R(a.length)];switch(R(7)){case 0:e.className=C[R(C.length)];break;case 1:e.parentNode.insertBefore(mk(3),e);break;case 2:e.remove();break;case 3:e.firstChild?e.firstChild.nodeValue="u"+R(1000):0;break;
 case 4:e.style.color=R(2)?"red":"";break;case 5:e.classList.toggle("w");break;case 6:e.after(mk(3));break}
 document.body.offsetHeight}console.log("FZ done "+document.body.offsetHeight)};
</script>
HTML

# Runs one page: the script ends, no layout differs from one made whole, and boxes were taken.
check() {
	sed "s/SEED/$1/" "$work/page.in" > "$work/p$1.html"
	(cd "$work" && BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 100 "$browser" --run --settle-ms=50 "$work/p$1.html" >"$work/p$1.log" 2>&1)
	mismatches=$(grep -o ' mismatches=[0-9]*' "$work/p$1.log" | tail -1)
	taken=$(grep -o 'graft_boxes=[0-9]*' "$work/p$1.log" | tail -1)
	taken=${taken#*=}
	bad=
	grep -q 'FZ done' "$work/p$1.log" || bad="$bad run"
	[ "$mismatches" = ' mismatches=0' ] || bad="$bad mismatch"
	[ "${taken:-0}" -ge 1 ] || bad="$bad taken"
	if [ -z "$bad" ]; then
		echo "ok: seed $1 (boxes taken $taken)"
	else
		echo "FAIL: seed $1 (boxes taken ${taken:-0}:$bad)"
		failures=$((failures + 1))
	fi
}
check 7919
check 15838
check 23757
check 31676
check 39595

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
