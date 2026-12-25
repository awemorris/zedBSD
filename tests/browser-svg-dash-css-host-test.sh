#!/bin/sh
# Checks stroke-dashoffset and stroke-dasharray as CSS properties: computed
# style serialization, invalid value rejection, inline CSS style rendering,
# and post-render dynamic class toggle on/off via --render.
# Last line: browser-svg-dash-css-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-dash-css-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-dash-css}
name=browser-svg-dash-css-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# 1. Computed style for stroke-dashoffset and stroke-dasharray.
cat > "$work/computed.html" <<'HTML'
<!DOCTYPE html><body><svg width=100 height=100><path id=p d="M0 0h10"/></svg><script>
const vals = [',3', '3abc', '.5', ' .5 ', '50%', '-1', '1e0', '3 4', '3,', '+.5', '', '5px'];
for (const prop of ['stroke-dashoffset', 'stroke-dasharray']) {
  const row = [];
  for (const v of vals) {
    p.setAttribute(prop, v);
    row.push(getComputedStyle(p).getPropertyValue(prop));
    p.removeAttribute(prop);
  }
  console.log('CHK', prop, row.join('|'));
}
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 "$work/computed.html" > "$work/computed.out" 2>&1 || {
	echo "FAIL computed (run)"
	failed=1
}
got=$(grep '^CHK ' "$work/computed.out" | tr '\n' ';' | sed 's/;$//')
want='CHK stroke-dashoffset 0px|0px|0.5px|0.5px|50%|-1px|1px|0px|0px|0.5px|0px|5px;CHK stroke-dasharray none|none|0.5px|0.5px|50%|none|1px|3px, 4px|none|0.5px|none|5px'
if [ "$got" = "$want" ]; then
	echo "PASS computed"
else
	echo "FAIL computed"
	echo "  want: $want"
	echo "  got:  $got"
	failed=1
fi

# 2. Inline CSS style rendering for stroke-dasharray and stroke-dashoffset.
cat > "$work/style.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;background:#fff"><svg width="120" height="40">
  <line x1="10" y1="10" x2="110" y2="10" stroke="green" stroke-width="6" style="stroke-dasharray: 10 10"/>
  <line x1="10" y1="30" x2="110" y2="30" stroke="green" stroke-width="6" style="stroke-dasharray: 10 10; stroke-dashoffset: 10"/>
</svg></body>
HTML
timeout 60 "$browser" --render --output="$work/style.ppm" --width=120 --height=40 --settle-ms=400 "$work/style.html" > "$work/style.out" 2>&1 || {
	echo "FAIL style (render)"
	failed=1
}

# 3. Post-render dynamic class toggle ON (solid -> dashed).
cat > "$work/class_on.html" <<'HTML'
<!DOCTYPE html><style>.dashed{stroke-dasharray:10 10}</style><body style="margin:0;background:#fff"><svg width="120" height="40">
  <line id=l x1="10" y1="20" x2="110" y2="20" stroke="green" stroke-width="6"/>
</svg><script>
requestAnimationFrame(() => setTimeout(() => { l.setAttribute('class', 'dashed'); }, 50));
</script></body>
HTML
timeout 60 "$browser" --render --output="$work/class_on.ppm" --width=120 --height=40 --settle-ms=400 "$work/class_on.html" > "$work/class_on.out" 2>&1 || {
	echo "FAIL class_on (render)"
	failed=1
}

# 4. Post-render dynamic class toggle OFF (dashed -> solid).
cat > "$work/class_off.html" <<'HTML'
<!DOCTYPE html><style>.dashed{stroke-dasharray:10 10}</style><body style="margin:0;background:#fff"><svg width="120" height="40">
  <line id=l class="dashed" x1="10" y1="20" x2="110" y2="20" stroke="green" stroke-width="6"/>
</svg><script>
requestAnimationFrame(() => setTimeout(() => { l.removeAttribute('class'); }, 50));
</script></body>
HTML
timeout 60 "$browser" --render --output="$work/class_off.ppm" --width=120 --height=40 --settle-ms=400 "$work/class_off.html" > "$work/class_off.out" 2>&1 || {
	echo "FAIL class_off (render)"
	failed=1
}

/usr/bin/python3 - "$work/style.ppm" "$work/class_on.ppm" "$work/class_off.ppm" <<'PY' || failed=1
import sys
def row_green(path, y):
	with open(path, 'rb') as f:
		f.readline()
		w, h = map(int, f.readline().split())
		f.readline()
		d = f.read()
	return [1 if (d[(y * w + x) * 3 + 1] > 80 and d[(y * w + x) * 3] < 80) else 0 for x in range(10, 110)]
r1 = row_green(sys.argv[1], 10)
r2 = row_green(sys.argv[1], 30)
ron = row_green(sys.argv[2], 20)
roff = row_green(sys.argv[3], 20)
ok = (45 <= sum(r1) <= 55 and sum(r1[:10]) >= 8 and sum(r2[:10]) <= 2 and sum(r2[10:20]) >= 8
      and 45 <= sum(ron) <= 55 and sum(roff) == 100)
print(('PASS ' if ok else 'FAIL ') + f'render: style={sum(r1)} r1_0={sum(r1[:10])} r2_0={sum(r2[:10])} r2_1={sum(r2[10:20])} on={sum(ron)} off={sum(roff)}')
sys.exit(0 if ok else 1)
PY

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
