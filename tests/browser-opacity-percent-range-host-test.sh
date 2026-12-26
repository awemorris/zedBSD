#!/bin/sh
# Checks specified and computed serialization of opacity, fill-opacity, stroke-opacity,
# stop-opacity, and flood-opacity including percentage-to-number conversion,
# computed-time [0, 1] clamping, and unclamped keyframe interpolation
# per CSS Color Module Level 4 section 12.1.
# Also verifies normal in-range values (control) and post-render dynamic mutation.
# Last line: browser-opacity-percent-range-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-opacity-percent-range-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-opacity-percent-range}
name=browser-opacity-percent-range-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
@keyframes a5 { from { opacity: 0.2; } to { opacity: 2; } }
#kf { animation: a5 4s linear -1s paused; }
</style><body>
<div id=box></div>
<div id=kf>k</div>
<script>
var d = document.getElementById('box');
var props = ['opacity', 'fill-opacity', 'stroke-opacity', 'stop-opacity', 'flood-opacity'];
var vals = ['2', '-1', '150%', '50%', 'calc(2)'];
for (var i = 0; i < props.length; i++) {
	for (var j = 0; j < vals.length; j++) {
		d.style.cssText = '';
		d.style.setProperty(props[i], vals[j]);
		console.log('CHK', props[i], vals[j], '[' + d.style.getPropertyValue(props[i]) + ']', '[' + getComputedStyle(d).getPropertyValue(props[i]) + ']');
	}
}
console.log('CHK kf', getComputedStyle(document.getElementById('kf')).opacity);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="opacity: 0.5">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.opacity = '150%';
	console.log('DYN', '[' + d.style.opacity + ']', getComputedStyle(d).opacity);
}, 300);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run test)"
	exit 1
}
timeout 30 "$browser" --run --settle-ms=800 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "$name: FAIL (run dyn)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" "$work/dyn.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'CHK ')
want = []
for p in ['opacity', 'fill-opacity', 'stroke-opacity', 'stop-opacity', 'flood-opacity']:
	want.append(f'CHK {p} 2 [2] [1]')
	want.append(f'CHK {p} -1 [-1] [0]')
	want.append(f'CHK {p} 150% [1.5] [1]')
	want.append(f'CHK {p} 50% [0.5] [0.5]')
	want.append(f'CHK {p} calc(2) [calc(2)] [1]')
want.append('CHK kf 0.65')

dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [1.5] 1']

ok = True
if got != want:
	ok = False
	for a, b in zip(got, want):
		if a != b:
			print('MISMATCH got:', a, '| want:', b)
	if len(got) != len(want):
		print('COUNT got:', len(got), 'want:', len(want))
if dyn != want_dyn:
	ok = False
	print('DYN got:', dyn, '| want:', want_dyn)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
