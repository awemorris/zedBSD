#!/bin/sh
# Checks that stroke-miterlimit accepts non-negative numbers (>= 0) and that
# SVG style parsing rejects invalid numeric values (leading commas, trailing
# commas, trailing garbage) both on initial render and after dynamic mutation.
# Last line: browser-svg-style-number-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-style-number-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-style-number}
name=browser-svg-style-number-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# 1. Computed style for stroke-miterlimit (>= 0 accepted, invalid rejected).
cat > "$work/miter.html" <<'HTML'
<!DOCTYPE html><body><svg width=100 height=100><path id=p d="M0 0h10"/></svg><script>
const out = [];
for (const v of [',3', '3abc', '.5', ' .5 ', '50%', '-1', '0', '1e0', '3 4', '3,', '+.5', '', '5px']) {
  p.setAttribute('stroke-miterlimit', v);
  out.push(v + '=' + getComputedStyle(p).getPropertyValue('stroke-miterlimit'));
  p.removeAttribute('stroke-miterlimit');
}
console.log('CHK', out.join('|'));
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 "$work/miter.html" > "$work/miter.out" 2>&1 || {
	echo "FAIL miter (run)"
	failed=1
}
got=$(grep '^CHK ' "$work/miter.out" | head -n 1)
want='CHK ,3=4|3abc=4|.5=0.5| .5 =0.5|50%=4|-1=4|0=0|1e0=1|3 4=4|3,=4|+.5=0.5|=4|5px=4'
if [ "$got" = "$want" ]; then
	echo "PASS miter"
else
	echo "FAIL miter"
	echo "  want: $want"
	echo "  got:  $got"
	failed=1
fi

# 2. Standalone SVG --render check rejecting invalid numeric presentation attributes.
cat > "$work/invalid.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="120" height="80">
  <rect x="0" y="0" width="120" height="80" fill="white"/>
  <line x1="10" y1="10" x2="110" y2="10" stroke="red" stroke-width=",20"/>
  <rect x="10" y="25" width="100" height="15" fill="blue" fill-opacity=",0"/>
  <line x1="10" y1="55" x2="110" y2="55" stroke="green" stroke-width="6" stroke-dasharray="10,"/>
  <line x1="10" y1="68" x2="110" y2="68" stroke="green" stroke-width="6" stroke-dasharray="10 10"/>
</svg>
SVG
cat > "$work/render.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;background:#fff"><img src="invalid.svg" width="120" height="80"></body>
HTML
timeout 60 "$browser" --render --output="$work/render.ppm" --width=120 --height=80 --settle-ms=400 "$work/render.html" > "$work/render.out" 2>&1 || {
	echo "FAIL render (render)"
	failed=1
}
/usr/bin/python3 - "$work/render.ppm" <<'PY' || failed=1
import sys
with open(sys.argv[1], 'rb') as f:
	f.readline()
	w, h = map(int, f.readline().split())
	f.readline()
	d = f.read()
red = sum(1 for y in range(0, 22) for x in range(w) if d[(y * w + x) * 3] > 200 and d[(y * w + x) * 3 + 1] < 240)
blue = sum(1 for y in range(25, 40) for x in range(w) if d[(y * w + x) * 3 + 2] > 180 and d[(y * w + x) * 3] < 80)
solid = sum(1 for x in range(10, 110) if d[(55 * w + x) * 3 + 1] > 80 and d[(55 * w + x) * 3] < 80)
dashed = sum(1 for x in range(10, 110) if d[(68 * w + x) * 3 + 1] > 80 and d[(68 * w + x) * 3] < 80)
ok = (50 <= red <= 300) and blue == 1500 and solid == 100 and (45 <= dashed <= 55)
print(('PASS ' if ok else 'FAIL ') + f'render: red={red} blue={blue} solid={solid} dashed={dashed}')
sys.exit(0 if ok else 1)
PY

# 3. Post-render single dynamic change: invalid stroke-width reverts to 1px.
cat > "$work/dyn_sw.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;background:#fff"><svg width="120" height="40"><line id=l x1="10" y1="20" x2="110" y2="20" stroke="red" stroke-width="10"/></svg><script>
requestAnimationFrame(() => setTimeout(() => { l.setAttribute('stroke-width', '20abc'); }, 50));
</script></body>
HTML
timeout 60 "$browser" --render --output="$work/dyn_sw.ppm" --width=120 --height=40 --settle-ms=400 "$work/dyn_sw.html" > "$work/dyn_sw.out" 2>&1 || {
	echo "FAIL dyn_sw (render)"
	failed=1
}
/usr/bin/python3 - "$work/dyn_sw.ppm" <<'PY' || failed=1
import sys
with open(sys.argv[1], 'rb') as f:
	f.readline()
	w, h = map(int, f.readline().split())
	f.readline()
	d = f.read()
red = sum(1 for y in range(h) for x in range(w) if d[(y * w + x) * 3] > 200 and d[(y * w + x) * 3 + 1] < 240)
ok = 50 <= red <= 300
print(('PASS ' if ok else 'FAIL ') + f'dyn_sw: red={red}')
sys.exit(0 if ok else 1)
PY

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
