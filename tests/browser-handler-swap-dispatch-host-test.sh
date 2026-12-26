#!/bin/sh
# Checks that replacing an event handler (el.onclick or setAttribute) during
# dispatch invokes the replacement function, while setting it to null skips it,
# setting null then re-adding skips it for the current dispatch, and adding a
# new handler during dispatch does not invoke it (HTML Standard section 8.1.7.1.1).
# Last line: browser-handler-swap-dispatch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-handler-swap-dispatch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-handler-swap-dispatch}
name=browser-handler-swap-dispatch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><body><script>
const C = (...a) => console.log('CHK', ...a);
const H = h => { const d = document.createElement('div'); d.innerHTML = h; document.body.append(d); return d; };
const l = [];

// 1. Replace onclick with a different function during dispatch -> calls new function
const e = H('<i>').firstChild;
e.addEventListener('click', () => { l.push('a'); e.onclick = () => l.push('n'); });
e.onclick = () => l.push('o');
e.click();
C('swap', l.join());
l.length = 0;

// 2. Set onclick to null during dispatch -> does not call old handler
const f = H('<i>').firstChild;
f.addEventListener('click', () => { f.onclick = null; });
f.onclick = () => l.push('o');
f.click();
C('null', l.join());
l.length = 0;

// 3. Set onclick to null then re-add during dispatch -> does not call in same dispatch
const g = H('<i>').firstChild;
g.addEventListener('click', () => { g.onclick = null; g.onclick = () => l.push('again'); });
g.onclick = () => l.push('o');
g.click();
C('readd', l.join());
l.length = 0;

// 4. Replace onclick content attribute in capture phase -> calls updated attribute
const h = H('<i onclick="this.l=\'attr\'">').firstChild;
h.addEventListener('click', () => {}, true);
h.addEventListener('click', () => h.setAttribute('onclick', 'this.l="attr2"'), { capture: true });
h.click();
C('attr', h.l);

// 5. Replace onclick content attribute in same phase before handler runs -> calls updated attribute
const m = H('<i>').firstChild;
m.addEventListener('click', () => m.setAttribute('onclick', 'this.l="same"'));
m.setAttribute('onclick', 'this.l="old"');
m.click();
C('attr-same', m.l);

// 6. Add onclick where none existed during dispatch -> does not call in same dispatch
const k = H('<i>').firstChild;
k.addEventListener('click', () => { l.push('L'); k.onclick = () => l.push('new'); });
k.click();
C('late', l.join());
</script>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" <<'PY'
import sys

got = []
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		i = line.find('CHK ')
		if i >= 0:
			got.append(line[i:].strip())

want = [
	'CHK swap a,n',
	'CHK null',
	'CHK readd',
	'CHK attr attr2',
	'CHK attr-same same',
	'CHK late L',
]
if got == want:
	sys.exit(0)
for a, b in zip(got, want):
	if a != b:
		print('MISMATCH got:', repr(a), '| want:', repr(b))
if len(got) != len(want):
	print('COUNT got:', len(got), 'want:', len(want))
sys.exit(1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
