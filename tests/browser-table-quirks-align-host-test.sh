#!/bin/sh
# Checks quirks-mode table property resets, non-inheritance of -webkit-center
# and align hints into tables, block centering under -webkit-center, per-document
# quirks mode across iframes, and post-render single dynamic changes (align,
# class, and color-only repaint).
# Last line: browser-table-quirks-align-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-quirks-align-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-quirks-align}
name=browser-table-quirks-align-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

# 1. Quirks-mode table reset and author override.
cat > "$work/quirks.html" <<'HTML'
<html><style>.o{text-align:center}</style><body><script>
const C=(...a)=>console.log('CHK',...a);
const H=h=>{const d=document.createElement('div');d.innerHTML=h;document.body.append(d);return d};
C(document.compatMode);
for(const h of [
  '<center><table><tr><td>a</table></center>',
  '<div align=center><table><tr><td>a</table></div>',
  '<div class=o><table><tr><td>a</table></div>',
  '<center><p>a</center>',
  '<div style="font:italic bold 30px/2 serif;color:red;white-space:nowrap;text-indent:9px"><table><tr><td>a</table></div>',
  '<table align=center><tr><td align=right>a<table><tr><td>b</table></table>',
  '<table style="text-align:right"><tr><td>a</table>'
]){
  const e=H(h);
  const s=getComputedStyle([...e.querySelectorAll('td,p')].pop());
  C(s.textAlign,s.fontSize,s.fontStyle,s.fontWeight,s.color,s.whiteSpace,s.lineHeight,s.textIndent);
}
</script>
HTML
run_js_check quirks \
	"CHK BackCompat|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK -webkit-center 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK right 16px normal 400 rgb(0, 0, 0) normal normal 0px"

# 2. Standards-mode table inheritance and non-inheritance of -webkit-* alignments.
cat > "$work/standards.html" <<'HTML'
<!DOCTYPE html><html><style>.o{text-align:center}</style><body><script>
const C=(...a)=>console.log('CHK',...a);
const H=h=>{const d=document.createElement('div');d.innerHTML=h;document.body.append(d);return d};
C(document.compatMode);
for(const h of [
  '<center><table><tr><td>a</table></center>',
  '<div align=center><table><tr><td>a</table></div>',
  '<div class=o><table><tr><td>a</table></div>',
  '<center><p>a</center>',
  '<div style="font:italic bold 30px/2 serif;color:red;white-space:nowrap;text-indent:9px"><table><tr><td>a</table></div>',
  '<table align=center><tr><td align=right>a<table><tr><td>b</table></table>',
  '<table style="text-align:right"><tr><td>a</table>'
]){
  const e=H(h);
  const s=getComputedStyle([...e.querySelectorAll('td,p')].pop());
  C(s.textAlign,s.fontSize,s.fontStyle,s.fontWeight,s.color,s.whiteSpace,s.lineHeight,s.textIndent);
}
</script>
HTML
run_js_check standards \
	"CHK CSS1Compat|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK center 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK -webkit-center 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK start 30px italic 700 rgb(255, 0, 0) nowrap 60px 0px|CHK start 16px normal 400 rgb(0, 0, 0) normal normal 0px|CHK right 16px normal 400 rgb(0, 0, 0) normal normal 0px"

# 3. Box centering under <center> / align=center and explicit auto-margin precedence.
cat > "$work/layout.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;width:400px">
<center><table id=t style="width:100px"><tr><td id=td>a</table></center>
<div align=center><div id=b style="width:100px">x</div></div>
<center><div id=m style="width:100px;margin-left:0;margin-right:auto">y</div></center>
<script>
console.log('CHK', Math.round(t.getBoundingClientRect().left), getComputedStyle(td).textAlign, Math.round(b.getBoundingClientRect().left), Math.round(m.getBoundingClientRect().left));
</script>
HTML
run_js_check layout "CHK 150 start 150 0"

# 4. Standards-mode iframe inside quirks-mode parent.
cat > "$work/iframe.html" <<'HTML'
<html><body><div style="color:red;font-size:30px;text-align:center"><table><tr><td id=ptd>a</table></div>
<iframe id=f srcdoc="<!DOCTYPE html><div style='color:red;font-size:30px;text-align:center'><table><tr><td id=itd>a</table></div>"></iframe>
<script>
window.addEventListener('load', () => {
  var ps = getComputedStyle(ptd);
  var fd = f.contentDocument;
  var is = fd.defaultView.getComputedStyle(fd.getElementById('itd'));
  console.log('CHK', document.compatMode, ps.color, ps.fontSize, ps.textAlign, fd.compatMode, is.color, is.fontSize, is.textAlign);
});
</script>
HTML
run_js_check iframe "CHK BackCompat rgb(0, 0, 0) 16px start CSS1Compat rgb(255, 0, 0) 30px center"

# 5. Post-render single dynamic change: parent align attribute.
cat > "$work/dyn_align.html" <<'HTML'
<html><body style="margin:0;width:400px"><div id=d><table id=t style="width:100px"><tr><td id=td>a</table><p id=p>b</p></div><script>
requestAnimationFrame(() => setTimeout(() => {
  var before = [getComputedStyle(td).textAlign, getComputedStyle(p).textAlign, Math.round(t.getBoundingClientRect().left)];
  d.setAttribute('align', 'center');
  var after = [getComputedStyle(td).textAlign, getComputedStyle(p).textAlign, Math.round(t.getBoundingClientRect().left)];
  console.log('CHK', JSON.stringify(before), JSON.stringify(after));
}, 50));
</script>
HTML
run_js_check dyn_align 'CHK ["start","start",0] ["start","-webkit-center",150]'

# 6. Post-render single dynamic change: parent class.
cat > "$work/dyn_class.html" <<'HTML'
<html><style>.c{text-align:center;font-size:30px}</style><body><div id=d><table><tr><td id=td>a</table><p id=p>b</p></div><script>
requestAnimationFrame(() => setTimeout(() => {
  var before = [getComputedStyle(td).textAlign, getComputedStyle(td).fontSize, getComputedStyle(p).textAlign, getComputedStyle(p).fontSize];
  d.className = 'c';
  var after = [getComputedStyle(td).textAlign, getComputedStyle(td).fontSize, getComputedStyle(p).textAlign, getComputedStyle(p).fontSize];
  console.log('CHK', JSON.stringify(before), JSON.stringify(after));
}, 50));
</script>
HTML
run_js_check dyn_class 'CHK ["start","16px","start","16px"] ["start","16px","center","30px"]'

# 7. Post-render single dynamic change: parent color-only repaint (verified via --render).
cat > "$work/dyn_color.html" <<'HTML'
<html><body style="margin:0;background:#fff"><div id=d><p id=p style="margin:0;font:bold 40px/1 sans-serif">XXXX</p><table style="border-collapse:collapse"><tr><td id=td style="padding:0;font:bold 40px/1 sans-serif">XXXX</td></tr></table></div><script>
requestAnimationFrame(() => setTimeout(() => {
  d.style.color = 'rgb(255, 0, 0)';
}, 50));
</script>
HTML
timeout 60 "$browser" --render --output="$work/dyn_color.ppm" --width=200 --height=120 --settle-ms=400 "$work/dyn_color.html" > "$work/dyn_color.out" 2>&1 || {
	echo "FAIL dyn_color (render)"
	failed=1
}
/usr/bin/python3 - "$work/dyn_color.ppm" <<'PY' || failed=1
import sys
with open(sys.argv[1], 'rb') as f:
	f.readline()
	w, h = map(int, f.readline().split())
	f.readline()
	d = f.read()
def count(y0, y1):
	red = blk = 0
	for y in range(y0, y1):
		for x in range(w):
			i = (y * w + x) * 3
			r, g, b = d[i], d[i + 1], d[i + 2]
			if r > 180 and g < 80 and b < 80:
				red += 1
			elif r < 80 and g < 80 and b < 80:
				blk += 1
	return red, blk
p_c = count(0, 42)
td_c = count(42, 100)
ok = p_c[0] > 100 and p_c[1] == 0 and td_c[0] == 0 and td_c[1] > 100
print(('PASS ' if ok else 'FAIL ') + f'dyn_color: p={p_c} td={td_c}')
sys.exit(0 if ok else 1)
PY

# 8. A quirks-mode table takes the body's color, not its parent's, and an author's color wins.
cat > "$work/body_color.html" <<'HTML'
<html><style>body{color:rgb(1,2,3)}</style><body><div style="color:lime"><table><tr><td id=a>a</table><table style="color:blue"><tr><td id=b>a</table></div>
<script>console.log('CHK', getComputedStyle(a).color, getComputedStyle(b).color);</script>
HTML
run_js_check body_color "CHK rgb(1, 2, 3) rgb(0, 0, 255)"

# 9. The room the alignment leaves is no part of a width that shrinks to the content, nor of the computed margin.
cat > "$work/shrink.html" <<'HTML'
<!DOCTYPE html><style>td{padding:0}table{border-spacing:0}</style><body style="margin:0;width:400px">
<table width=400><tr><td id=c><center><div id=i style="width:10px;height:10px"></div></center><td id=l>some long title</table>
<div id=f style="float:left"><center><div style="width:30px;margin:0 5px">a</div></center></div>
<div style="display:flex"><div id=x align=right><div style="width:20px">a</div></div></div>
<center><div id=m style="width:100px">a</div></center>
<script>
const W = (e) => Math.round(e.getBoundingClientRect().width);
console.log('CHK', W(c) < W(l), W(f), W(x), getComputedStyle(m).marginLeft, Math.round(m.getBoundingClientRect().left));
</script>
HTML
run_js_check shrink "CHK true 40 20 0px 150"

# 10. The align of an element that is neither a div nor a part of a table aligns only its text.
cat > "$work/plain.html" <<'HTML'
<!DOCTYPE html><body><p id=p align=center>a</p><h1 id=h align=middle>a</h1><section id=s align=right>a</section><table><caption id=c align=right>a</caption></table>
<script>console.log('CHK', ...[p, h, s, c].map((e) => getComputedStyle(e).textAlign));</script>
HTML
run_js_check plain "CHK center center right -webkit-center"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
