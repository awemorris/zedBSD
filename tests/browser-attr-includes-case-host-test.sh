#!/bin/sh
# Checks case-insensitive whitespace-separated attribute selector matching ([attr~=val i])
# per Selectors Level 4 section 6.4.
# Also verifies case-sensitive .class matching (control) and post-render dynamic attribute mutation.
# Last line: browser-attr-includes-case-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-attr-includes-case-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-attr-includes-case}
name=browser-attr-includes-case-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
.target { color: rgb(0, 0, 0); }
[data-k~="B" i] { color: rgb(0, 128, 0); }
.x { background-color: rgb(1, 2, 3); }
.Y { border-top-color: rgb(4, 5, 6); }
.y { border-top-color: rgb(7, 8, 9); }
</style><body>
<p id=p class="x Y target" data-k="a b C">hi</p>
<script>
var e = document.getElementById('p');
var sels = [
	'[data-k~=B i]',
	'[data-k~="c" i]',
	'[data-k~=B]',
	'[class~=y i]',
	'[data-k~="" i]',
	'[data-k~="a b" i]',
	'.x',
	'.Y',
	'.y'
];
console.log('CHK match', sels.map(function (s) { return e.matches(s); }).join(','));
var cs = getComputedStyle(e);
console.log('CHK style', cs.color, cs.backgroundColor, cs.borderTopColor);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
div { color: rgb(0, 0, 0); }
[data-k~="B" i] { color: rgb(0, 128, 0); }
</style><body>
<div id=d data-k="a c">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.setAttribute('data-k', 'a b c');
	console.log('DYN', d.matches('[data-k~=B i]'), getComputedStyle(d).color);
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
	'CHK match true,true,false,true,false,false,true,true,false',
	'CHK style rgb(0, 128, 0) rgb(1, 2, 3) rgb(4, 5, 6)',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN true rgb(0, 128, 0)']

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
