#!/bin/sh
# Checks that what a box covers is measured again only for what was laid out
# again: a list of 600 rows that scrolls to its end as rows are appended walks
# into few boxes, and the scroll sizes of boxes whose content changes are those
# of a page laid out afresh.
# The values are those of Chromium.
# Last line: browser-scroll-cover-kept-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-cover-kept-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-scroll-cover-kept-host-test
work=${1:-$root/build/tmp/browser-scroll-cover-kept}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/rows.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>scroll-cover-count</title>
<style>body{margin:0}#list{height:300px;overflow:auto}.row{display:flex;gap:8px}.t{flex:1;min-width:0}.b{width:24px;height:12px}</style>
<div id=list></div>
<script>
let h = '';
for (let i = 0; i < 600; i++)
	h += `<div class=row><span class=b></span><span class=t>Item ${i}</span><button>x</button></div>`;
list.innerHTML = h;
onload = () => setTimeout(() => {
	for (let i = 0; i < 10; i++) {
		list.append(list.firstElementChild.cloneNode(true));
		list.scrollTop = list.scrollHeight;
	}
	console.log('SC rows', list.children.length, list.scrollTop > 0 ? 'scrolled' : 'still');
}, 100);
</script>
PAGE
timeout 120 "$browser" --run --stats --settle-ms=1000 --width=800 --height=600 "$work/rows.html" > "$work/rows.out" 2>&1
count=$(grep -o 'layout\.scroll\.cover\.count=[0-9]*' "$work/rows.out" | tail -n 1 | cut -d= -f2)
grep -q '^SC rows 610 scrolled' "$work/rows.out" || { echo "$name: rows not appended and scrolled"; failed=1; }
if [ -z "$count" ] || [ "$count" -lt 600 ] || [ "$count" -gt 3000 ]; then
	echo "$name: boxes walked into: ${count:-none}, wanted 600 to 3000"
	failed=1
fi

cat > "$work/values.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>scroll-cover</title><style>
html{scrollbar-width:none}body{margin:0;font:14px/20px monospace}
.s{overflow:auto;width:200px;height:100px;scrollbar-width:none;margin-bottom:4px}
.s div{white-space:nowrap}.row{height:20px}.f{display:flex;gap:4px}.f>div{flex:none}
table{table-layout:fixed;width:180px;border-spacing:0}td{padding:0;white-space:nowrap;height:20px}
.st{position:sticky;top:0}
</style>
<div class=s id=nest><div class=row>a</div><div class=s id=inner style="height:50px;width:150px"><div id=deep class=row>deep</div><div class=row>d2</div><div class=row>d3</div><div class=row>d4</div></div><div class=row>b</div><div class=row>c</div><div class=row>d</div></div>
<div class=s id=abs><div class=row>one</div><div class=row id=absrow>x<span style="position:relative">y<b id=out style="position:absolute;left:40px;top:0">o</b></span></div><div class=row>two</div></div>
<div class=s id=neg><div class=row>one</div><div class=row id=negrow style="margin-top:-8px">minus<div id=negin style="margin-left:-20px;width:100px;height:10px"></div></div><div class=row>two</div></div>
<div class=s id=tr><div class=row>one</div><div class=row><div id=tbox style="width:50px;height:10px">t</div></div><div class=row>two</div><div class=row>three</div></div>
<div class=s id=sticky><div class=row>one</div><div style="height:60px"><div class="row st">stick</div></div><div class=row>two</div><div class=row>three</div><div class=row>four</div><div class=row>five</div><div class=row>six</div></div>
<div class=s id=clip><div class=row>one</div><div id=cl style="overflow:clip;width:80px;height:20px"><div id=clin style="width:100px;height:20px">clip</div></div><div class=row>two</div></div>
<div class=s id=margin><div class=row>one</div><div id=cm style="overflow:clip;overflow-clip-margin:30px;width:180px;height:20px"><div id=cmin style="width:190px;height:20px">m</div></div><div class=row>two</div></div>
<div class=s id=contain><div class=row>one</div><div id=co style="contain:layout;height:20px"><div id=coin style="width:100px;height:20px">c</div></div><div class=row>two</div></div>
<div class=s id=img><div class=row>one</div><div id=imgrow><img id=pic style="display:block;width:10px;height:10px"></div><div class=row>two</div></div>
<div class=s id=table><div class=row>one</div><table><tbody><tr><td id=cell>aa</td><td>bb</td></tr><tr><td>cc</td><td id=cell2>dd</td></tr></tbody></table><div class=row>two</div></div>
<div class=s id=stretch><div class=f><div id=tall style="height:20px;width:30px">t</div><div id=side style="width:30px"><div style="height:10px">s</div></div></div><div class=row>two</div><div class=row>three</div></div>
<div class=s id=grid><div style="display:grid;grid-template-columns:30px 30px"><div id=gtall style="height:20px">g</div><div><div style="height:10px">s</div></div></div><div class=row>two</div></div>
<div class=s id=rel><div class=row>one</div><div id=relrow class=row style="position:relative;left:10px"><div id=relin style="width:100px;height:10px"></div></div><div class=row>two</div></div>
<div class=s id=col><div style="columns:2;height:60px;width:180px"><div class=row>c1</div><div class=row id=colrow>c2</div><div class=row>c3</div><div class=row>c4</div></div></div>
<div class=s id=list><div class=row>a</div><div class=row>b</div><div class=row>c</div><div class=row>d</div><div class=row>e</div><div class=row>f</div></div>
<pre id=log style="margin:0"></pre>
<script>
const ids = ['nest', 'inner', 'abs', 'neg', 'tr', 'sticky', 'clip', 'margin', 'contain', 'img', 'table', 'stretch', 'grid', 'rel', 'col', 'list'];
const tell = step => {
	const line = ids.map(id => { const e = document.getElementById(id); return id + ':' + e.scrollWidth + 'x' + e.scrollHeight + '@' + e.scrollTop; }).join(' ');
	console.log('SC ' + step + ' ' + line);
	log.textContent += 'SC ' + step + ' ' + line + '\n';
};
const down = () => { for (const id of ids) document.getElementById(id).scrollTop = 99999; };
const set = (id, css) => { document.getElementById(id).style.cssText += ';' + css; };
const steps = [
	() => {},
	() => { down(); },
	() => { set('deep', 'width:260px'); set('out', 'left:300px'); set('negin', 'width:400px'); },
	() => { set('tbox', 'transform:translate(250px,0)'); set('clin', 'width:300px'); set('cmin', 'width:300px'); set('coin', 'width:300px'); },
	() => { set('tbox', 'transform:none'); set('pic', 'width:240px;height:40px'); cell.innerHTML = '<div style="width:340px;height:10px"></div>'; },
	() => { set('tall', 'height:90px'); set('gtall', 'height:90px'); set('relrow', 'left:150px'); set('relin', 'width:120px'); },
	() => { cell2.innerHTML = '<div style="width:420px;height:10px"></div>'; colrow.innerHTML = '<div style="width:190px;height:10px"></div>'; },
	() => { cell.textContent = 'a'; cell2.textContent = 'd'; colrow.textContent = 'c2'; set('tall', 'height:20px'); set('gtall', 'height:20px'); },
	() => { for (let i = 0; i < 3; i++) document.getElementById('list').append(document.getElementById('list').firstElementChild.cloneNode(true)); down(); },
	() => { inner.scrollTop = 40; set('relrow', 'left:0px'); set('relin', 'width:10px'); set('pic', 'width:10px;height:10px'); },
	() => { set('deep', 'width:20px'); set('out', 'left:40px'); set('negin', 'width:100px'); set('clin', 'width:100px'); set('cmin', 'width:190px'); set('coin', 'width:100px'); },
	() => { down(); },
];
onload = () => setTimeout(() => {
	let i = 0;
	for (const step of steps) { step(); tell(i++); }
}, 100);
</script>
PAGE
cat > "$work/expected" <<'WANT'
SC 0 nest:200x134@0 inner:150x80@0 abs:200x100@0 neg:200x100@0 tr:200x100@0 sticky:200x180@0 clip:200x100@0 margin:200x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:210x100@0 col:200x100@0 list:200x120@0
SC 1 nest:200x134@34 inner:150x80@30 abs:200x100@0 neg:200x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:200x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:210x100@0 col:200x100@0 list:200x120@20
SC 2 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:200x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:210x100@0 col:200x100@0 list:200x120@20
SC 3 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:300x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:210x100@0 col:200x100@0 list:200x120@20
SC 4 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:240x100@0 table:340x100@0 stretch:200x100@0 grid:200x100@0 rel:210x100@0 col:200x100@0 list:200x120@20
SC 5 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:240x100@0 table:340x100@0 stretch:200x130@0 grid:200x110@0 rel:350x100@0 col:200x100@0 list:200x120@20
SC 6 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:240x100@0 table:510x100@0 stretch:200x130@0 grid:200x110@0 rel:350x100@0 col:200x100@0 list:200x120@20
SC 7 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:240x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:350x100@0 col:200x100@0 list:200x120@20
SC 8 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:240x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:350x100@0 col:200x100@0 list:200x180@80
SC 9 nest:200x134@34 inner:260x80@30 abs:317x100@0 neg:380x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:210x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:200x100@0 col:200x100@0 list:200x180@80
SC 10 nest:200x134@34 inner:150x80@30 abs:200x100@0 neg:200x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:200x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:200x100@0 col:200x100@0 list:200x180@80
SC 11 nest:200x134@34 inner:150x80@30 abs:200x100@0 neg:200x100@0 tr:200x100@0 sticky:200x180@80 clip:200x100@0 margin:200x100@0 contain:200x100@0 img:200x100@0 table:200x100@0 stretch:200x100@0 grid:200x100@0 rel:200x100@0 col:200x100@0 list:200x180@80
WANT
timeout 60 "$browser" --run --settle-ms=600 --width=800 --height=600 "$work/values.html" > "$work/values.out" 2>&1
grep -o '^SC .*' "$work/values.out" > "$work/actual"
diff -u "$work/expected" "$work/actual" || failed=1

if [ $failed -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
