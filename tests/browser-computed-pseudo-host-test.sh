#!/bin/sh
# Checks getComputedStyle(el, pseudoElt) parsing and pseudo-element appearance
# (CSSOM section 6.7.1, CSS Selectors 4 section 3.8, CSS Basic UI 4 section 7.1).
# Also verifies post-render dynamic class change with single change per page.
# Last line: browser-computed-pseudo-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-pseudo-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-computed-pseudo}
name=browser-computed-pseudo-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><body><style>
.sl::-webkit-slider-thumb{width:33px}
.bf::before{content:"x"}
.after-dyn::before{content:"y";color:rgb(255, 0, 0)}
</style><script>
const C = (...a) => console.log('CHK', ...a);
const d = document.createElement('div');
d.innerHTML = '<input type=range class=sl><p class=bf>a</p>';
document.body.append(d);
const r = d.firstChild;
const p = r.nextSibling;

for (const q of [
	'::-webkit-slider-thumb', ':-webkit-slider-thumb',
	':before', ':after', ':first-line', ':first-letter',
	':marker', ':selection', 'before', '::nope', '::before '
]) {
	const sr = getComputedStyle(r, q);
	const sp = getComputedStyle(p, q);
	C('pseudo', q, sr.width !== '', sr.length > 0, sp.width !== '');
}

for (const q of ['::before', '::after', '::marker', '::first-line']) {
	C('ap', q, getComputedStyle(p, q).appearance, getComputedStyle(r, q).appearance);
}
C('el', getComputedStyle(p).appearance, getComputedStyle(r).appearance);
</script>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><body><style>
.bf::before { content: "x"; color: rgb(0, 0, 255); }
.bf.alt::before { content: "x"; color: rgb(255, 0, 0); }
</style><input id=r type=range><p id=p class=bf>a</p><script>
setTimeout(function () {
	p.className = 'bf alt';
	console.log('DYN',
		getComputedStyle(p, '::before').color,
		getComputedStyle(r, '::before').appearance,
		getComputedStyle(r, ':-webkit-slider-thumb').length,
		getComputedStyle(p, 'before').length > 0);
}, 300);
</script>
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
	'CHK pseudo ::-webkit-slider-thumb true true true',
	'CHK pseudo :-webkit-slider-thumb false false false',
	'CHK pseudo :before true true true',
	'CHK pseudo :after true true true',
	'CHK pseudo :first-line true true true',
	'CHK pseudo :first-letter true true true',
	'CHK pseudo :marker false false false',
	'CHK pseudo :selection false false false',
	'CHK pseudo before true true true',
	'CHK pseudo ::nope false false false',
	'CHK pseudo ::before  false false false',
	'CHK ap ::before none none',
	'CHK ap ::after none none',
	'CHK ap ::marker none none',
	'CHK ap ::first-line none none',
	'CHK el none auto',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN rgb(255, 0, 0) none 0 true']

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
