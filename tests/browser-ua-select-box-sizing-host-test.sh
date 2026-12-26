#!/bin/sh
# Checks UA default box-sizing: border-box for HTML select elements
# per HTML Standard Rendering section.
# Verifies size, multiple, percentage width, min-width, content-box override (control),
# and post-render dynamic box-sizing change.
# Last line: browser-ua-select-box-sizing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ua-select-box-sizing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-ua-select-box-sizing}
name=browser-ua-select-box-sizing-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;width:800px}</style><body>
<select id=a style="width:120px;padding:5px"><option>x</select>
<select id=b size=3 style="width:120px;height:60px"><option>x</select>
<select id=c multiple style="width:50%"><option>x</select>
<select id=d style="min-width:150px;padding:4px"><option>x</select>
<select id=ctrl style="box-sizing:content-box;width:120px;padding:5px"><option>x</select>
<script>
onload = function () {
	['a', 'b', 'c', 'd', 'ctrl'].forEach(function (id) {
		var el = document.getElementById(id);
		var cs = getComputedStyle(el);
		console.log('CHK', id, cs.boxSizing, cs.width, el.offsetWidth);
	});
};
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;width:800px}</style><body>
<select id=s style="width:120px;padding:5px"><option>x</select>
<script>
setTimeout(function () {
	var s = document.getElementById('s');
	var before = getComputedStyle(s).boxSizing + ':' + s.offsetWidth;
	s.style.boxSizing = 'content-box';
	var after = getComputedStyle(s).boxSizing + ':' + s.offsetWidth;
	console.log('DYN', before, after);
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
want = [
	'CHK a border-box 120px 120',
	'CHK b border-box 120px 120',
	'CHK c border-box 400px 400',
	'CHK d border-box 150px 150',
	'CHK ctrl content-box 120px 132',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN border-box:120 content-box:132']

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
