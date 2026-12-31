#!/bin/sh
# Checks that the layout takes the items of a grid from the previous tree: a
# change of one item of a list laid out as a grid takes the others, and pages
# of random grids and flex containers, changed at random by their script and
# laid out after each change, come out as laid out whole.  The browser compares
# every layout that took boxes with one made whole (BROWSER_LAYOUT_CACHE=verify).
# Last line: browser-layout-reuse-grid-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-grid-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-layout-reuse-grid-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# A list of a hundred items in two columns, of which ten change one after another.
cat > "$work/list.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>ul{display:grid;grid-template-columns:1fr 1fr}</style><ul></ul><script>
const list = document.querySelector('ul');
list.innerHTML = '<li><b>an item</b> of words</li>'.repeat(100);
document.body.offsetHeight;
for (let i = 0; i < 10; i++) { list.children[9 * i].firstChild.firstChild.data = 'item ' + i; document.body.offsetHeight; }
console.log('FZ done');
</script>
HTML

# The items, each a flex container, are not laid out again as one changes: they are laid out a few times each, not ten times more.
sed 's/<style>/<style>li{display:flex}/' "$work/list.html" > "$work/rows.html"
laid=$(BROWSER_LAYOUT_MEMO_VERIFY=0 BROWSER_LAYOUT_PAR_PROFILE=1 timeout 60 "$browser" --run --settle-ms=50 "$work/rows.html" 2>&1 | grep -c '^layout-profile: flex')
if [ "$laid" -ge 100 ] && [ "$laid" -le 1000 ]; then
	echo "ok: rows (laid out $laid times)"
else
	echo "FAIL: rows (laid out $laid times)"
	failures=$((failures + 1))
fi

# The random page, with SEED for the number its script draws its boxes and changes from.
cat > "$work/page.in" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body{margin:4px;width:700px;font:14px/1.4 sans-serif}
.g{display:grid}.g2{display:grid;grid-template-columns:1fr 1fr}.g3{display:grid;grid-template-columns:auto auto auto;gap:3px}.g4{display:grid;grid-template-columns:repeat(3,minmax(0,1fr))}.g5{display:inline-grid;grid-auto-flow:column}.g6{display:grid;grid-template-columns:min-content 1fr;align-items:center;justify-items:end}.g7{display:grid;grid-template-columns:repeat(auto-fill,minmax(90px,1fr));align-items:baseline}.g8{display:grid;grid-template-rows:40px 1fr;height:120px}.g9{display:grid;grid-template-columns:subgrid}
.f{display:flex}.fc{display:flex;flex-direction:column}.fw{display:flex;flex-wrap:wrap}.fr{display:flow-root}.ib{display:inline-block}.fl{float:left}.c{display:contents}.h{display:none}
.s2{grid-column:span 2}.r2{grid-row:span 2}.as{align-self:end}.ma{margin:auto}.ph{height:50%}.pw{width:60%}.mh{max-height:30px;overflow:hidden}.mw{min-width:120px}.ab{position:absolute}.re{position:relative;left:3px}.ar{aspect-ratio:2}.ct{contain:content}.ci{container-type:inline-size}.x{color:red}.w{padding-left:7px}.p{padding:5%}.o{order:-1}.v{writing-mode:vertical-rl}.nw{white-space:nowrap}.cl{columns:2}.bf::before{content:"b "}.im{width:20px;height:10px;display:block;background:#ccc}.tb{display:table}.st{position:sticky;top:0}.hh{height:44px}.bx{border:1px solid;box-sizing:border-box}
</style><body><script>
var S=SEED;function R(n){S=(S*1103515245+12345)&0x7fffffff;return (S>>8)%n}
var T=["div","div","div","p","ul","li","span","section","b","button","img","input"],G=["g","g2","g3","g4","g5","g6","g7","g8","g9","f","fc","fw","g","g2","g3"],C="s2 r2 as ma ph pw mh mw ab re ar ct ci x w p o v nw cl bf im tb st hh bx fr ib fl c h".split(" ");
function mk(d){var t=T[R(T.length)];if(d<2&&t!="div")t="div";var e=document.createElement(t);if(t=="img"){e.src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='30' height='20'/>";return e}if(t=="input")return e;
 if(R(3)>0)e.classList.add(G[R(G.length)]);if(R(2)==0)e.classList.add(C[R(C.length)]);if(R(5)==0)e.classList.add(C[R(C.length)]);
 e.appendChild(document.createTextNode("text "+R(100)+" of words "));var n=d>4?0:R(5);for(var i=0;i<n;i++)e.appendChild(mk(d+1));return e}
for(var i=0;i<10;i++)document.body.appendChild(mk(0));
onload=function(){document.body.offsetHeight;for(var i=0;i<60;i++){var a=document.body.querySelectorAll("body *:not(script)");if(a.length<20){document.body.appendChild(mk(0));continue}
 var e=a[R(a.length)];switch(R(8)){case 0:e.classList.toggle(C[R(C.length)]);break;case 7:e.classList.toggle(G[R(G.length)]);break;case 1:e.parentNode.insertBefore(mk(3),e);break;case 2:e.remove();break;case 3:e.firstChild?e.firstChild.nodeValue="u"+R(1000):0;break;
 case 4:e.style.color=R(2)?"red":"";break;case 5:e.classList.toggle("w");break;case 6:e.after(mk(3));break}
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
