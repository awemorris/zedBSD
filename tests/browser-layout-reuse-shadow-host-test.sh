#!/bin/sh
# Checks that the layout takes the boxes of a shadow tree from the previous tree:
# a change of one item of a list in a shadow tree takes the others, and pages
# of random shadow trees, slots and nodes given to them, changed at random by
# their script and laid out after each change, come out as laid out whole.  The
# browser compares every layout that took boxes with one made whole
# (BROWSER_LAYOUT_CACHE=verify).
# Last line: browser-layout-reuse-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-layout-reuse-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# A list of a hundred items in a shadow tree, of which ten change one after another.
cat > "$work/list.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><div></div><script>
const root = document.querySelector('div').attachShadow({ mode: 'open' });
root.innerHTML = '<ul></ul>';
const list = root.firstChild;
list.innerHTML = '<li><b>an item</b> of words</li>'.repeat(100);
document.body.offsetHeight;
for (let i = 0; i < 10; i++) { list.children[9 * i].firstChild.firstChild.data = 'item ' + i; document.body.offsetHeight; }
console.log('FZ done');
</script>
HTML

# The random page, with SEED for the number its script draws its boxes and changes from.
cat > "$work/page.in" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body{margin:4px;width:700px;font:14px/1.4 sans-serif}.x{color:red}.w{padding-left:7px}.b{font-weight:bold}.h{display:none}.f{display:flex}.i{display:inline-block}.k{counter-increment:a}.K::before{content:counter(a)}
</style><body><script>
var S=SEED;function R(n){S=(S*1103515245+12345)&0x7fffffff;return (S>>8)%n}
var C=["x","w","b","h","f","i","s","g","t","k","K"],N=["","","a","b"],roots=[document.body];
var CSS="<style>:host{display:block;border:1px solid}:host(.x) p{margin:9px}:host-context(.w) .t{padding:4px}::slotted(.b){margin:5px}.x{color:blue}.w{width:60%}.h{display:none}.f{display:flex}.g{display:grid;grid-template-columns:1fr 1fr}.s{overflow:auto;height:50px}slot.x{display:block}.K::before{content:counter(a)}</style>";
function mk(d){var k=R(9),e;if(k==0&&d<4){e=document.createElement("div");var r=e.attachShadow({mode:"open"});r.innerHTML=CSS;var m=R(4)+1;for(var i=0;i<m;i++)r.appendChild(mk(d+1));roots.push(r)}
 else if(k==1||k==2){e=document.createElement("slot");e.name=N[R(4)]}else e=document.createElement(["div","p","ul","li","span","section","div"][R(7)]);
 if(R(3)==0)e.className=C[R(C.length)];if(R(4)==0)e.slot=N[R(4)];
 e.appendChild(document.createTextNode("text "+R(100)+" of words "));var n=d>4?0:R(5);for(var i=0;i<n;i++)e.appendChild(mk(d+1));return e}
for(var i=0;i<14;i++)document.body.appendChild(mk(0));
onload=function(){document.body.offsetHeight;for(var i=0;i<80;i++){var r=roots[R(roots.length)],a=[...r.querySelectorAll("*:not(script):not(style)")];if(!r.isConnected||a.length==0){document.body.appendChild(mk(0));document.body.offsetHeight;continue}
 var e=a[R(a.length)];switch(R(10)){case 0:e.classList.toggle(C[R(C.length)]);break;case 7:e.slot=N[R(4)];break;case 8:if(e.localName=="slot")e.name=N[R(4)];else e.append("more ");break;case 9:if(r.host)r.host.classList.toggle(C[R(C.length)]);break;
 case 1:e.parentNode.insertBefore(mk(3),e);break;case 2:e.remove();break;case 3:e.firstChild?e.firstChild.nodeValue="u"+R(1000):0;break;
 case 4:e.style.color=R(2)?"red":"";break;case 5:e.classList.toggle("w");break;case 6:if(r.host)r.host.appendChild(mk(3));else e.after(mk(3));break}
 document.body.offsetHeight}console.log("FZ done "+document.body.offsetHeight)};
</script>
HTML

# Runs one page: the script ends, no layout differs from one made whole, and at least a number of boxes were taken.
check() {
	(cd "$work" && BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 100 "$browser" --run --settle-ms=50 "$work/$1.html" >"$work/$1.log" 2>&1)
	mismatches=$(grep -o ' mismatches=[0-9]*' "$work/$1.log" | tail -1)
	taken=$(grep -o 'graft_boxes=[0-9]*' "$work/$1.log" | tail -1)
	taken=${taken#*=}
	if grep -q 'FZ done' "$work/$1.log" && [ "$mismatches" = ' mismatches=0' ] && [ "${taken:-0}" -ge "$2" ]; then
		echo "ok: $1 (boxes taken $taken)"
	else
		echo "FAIL: $1 (boxes taken ${taken:-0}, $mismatches)"
		failures=$((failures + 1))
	fi
}
check list 900
for seed in 3 11 27 58; do
	sed "s/SEED/$seed/" "$work/page.in" > "$work/page$seed.html"
	check "page$seed" 1
done
if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
