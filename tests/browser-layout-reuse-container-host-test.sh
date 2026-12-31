#!/bin/sh
# Checks that the layout takes boxes from the previous tree on a page whose
# ::before and ::after have rules in @container: a change of one item of a list
# takes the others, and pages of random containers and pseudo-elements, changed
# at random by their script and laid out after each change, come out as laid
# out whole.  The browser compares every layout that took boxes with one made
# whole (BROWSER_LAYOUT_CACHE=verify).
# Last line: browser-layout-reuse-container-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-container-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-layout-reuse-container-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# A list of a hundred items, each with a ::before that asks for a container there is not, of which ten change one after another.
cat > "$work/list.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>@container (min-width:9999px){li::before{content:"a"}}</style><ul></ul><script>
const list = document.querySelector('ul');
list.innerHTML = '<li><b>an item</b> of words</li>'.repeat(100);
document.body.offsetHeight;
for (let i = 0; i < 10; i++) { list.children[9 * i].firstChild.firstChild.data = 'item ' + i; document.body.offsetHeight; }
console.log('FZ done');
</script>
HTML

# The random page, with SEED for the number its script draws its boxes and changes from.
cat > "$work/page.in" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body{margin:4px;width:700px;font:14px/1.4 sans-serif}.x{color:red}.w{width:60%}.v{width:40%}.h{display:none}.f{display:flex}.i{display:inline-block}.c{container-type:inline-size}.n{container-type:inline-size;container-name:n}.z{container-type:size;height:90px}.g{font-size:20px}
.b::before{content:"before "}.a::after{content:"after"}.q::before{content:"q";width:20cqw;display:inline-block}
@container (min-width:300px){.b::before{content:"wide ";padding:3px}.a::after{display:block;margin:4px}.d{padding:5px}}
@container n (max-width:20em){.a::after{content:"narrow n"}.b::before{color:blue}.e{color:green}}
@container (min-height:80px){.b::after{content:"tall"}}
</style><body><script>
var S=SEED;function R(n){S=(S*1103515245+12345)&0x7fffffff;return (S>>8)%n}
var C="x w v h f i c n z g b a q d e b a b a c n".split(" ");
function mk(d){var e=document.createElement(["div","p","ul","li","span","section","div"][R(7)]);
 for(var j=0;j<3;j++)if(R(3)>0)e.classList.add(C[R(C.length)]);
 e.appendChild(document.createTextNode("text "+R(100)+" of words "));var n=d>4?0:R(5);for(var i=0;i<n;i++)e.appendChild(mk(d+1));return e}
for(var i=0;i<10;i++)document.body.appendChild(mk(0));
onload=function(){document.body.offsetHeight;for(var i=0;i<60;i++){var a=document.body.querySelectorAll("body *:not(script)");if(a.length<20){document.body.appendChild(mk(0));continue}
 var e=a[R(a.length)];switch(R(8)){case 0:case 1:case 7:e.classList.toggle(C[R(C.length)]);break;case 2:e.remove();break;case 3:e.firstChild?e.firstChild.nodeValue="u"+R(1000):0;break;case 4:document.body.style.width=(400+R(400))+"px";break;case 5:e.classList.toggle("w");break;case 6:e.after(mk(3));break}
 document.body.offsetHeight}console.log("FZ done "+document.body.offsetHeight+" "+[...document.querySelectorAll("body *")].reduce((h,e)=>(h*31+Math.round(e.getBoundingClientRect().top*8)+Math.round(e.getBoundingClientRect().width*8))|0,7))};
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
