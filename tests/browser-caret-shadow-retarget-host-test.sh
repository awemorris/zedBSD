#!/bin/sh
# Checks that document.caretRangeFromPoint and document.caretPositionFromPoint
# do not expose nodes inside open or closed shadow roots (returning the host's
# parent and child index instead), while caretPositionFromPoint with
# {shadowRoots:[root]} does expose nodes inside that root (CSSOM View section 7).
# Last line: browser-caret-shadow-retarget-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-caret-shadow-retarget-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-caret-shadow-retarget}
name=browser-caret-shadow-retarget-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><body><script>
const C = (...a) => console.log('CHK', ...a);
const h = document.createElement('div');
h.style.cssText = 'position:absolute;left:0;top:0;width:200px;height:20px;background:#fff';
document.body.append(h);

const n = o => o ? (o.nodeName + (o.data ? ':' + o.data : '')) : 'null';

// Test open and closed shadow roots at index 0, and also at index 1 (after a sibling)
for (const mode of ['open', 'closed']) {
	const s = document.createElement('span');
	h.append(s);
	s.attachShadow({ mode }).innerHTML = '<b>shadowtext</b>';
	const r = s.getBoundingClientRect(), x = r.left + 10, y = r.top + 8;
	const a = document.caretRangeFromPoint(x, y);
	C(mode, 'range', a ? n(a.startContainer) + a.startOffset : a);
	const c = document.caretPositionFromPoint(x, y);
	C(mode, 'pos', c ? n(c.offsetNode) + c.offset : c);
	C(mode, 'el', n(document.elementFromPoint(x, y)));
	if (mode === 'open') {
		const c2 = document.caretPositionFromPoint(x, y, { shadowRoots: [s.shadowRoot] });
		C('roots', c2 ? n(c2.offsetNode) : c2);
	}
	s.remove();
}

// Host as second child (index 1)
const pre = document.createElement('i');
pre.textContent = 'p';
const s2 = document.createElement('span');
h.append(pre, s2);
s2.attachShadow({ mode: 'closed' }).innerHTML = '<b>second</b>';
const r2 = s2.getBoundingClientRect();
const c3 = document.caretPositionFromPoint(r2.left + 10, r2.top + 8);
C('idx1', c3 ? n(c3.offsetNode) + c3.offset : c3);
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
	'CHK open range DIV0',
	'CHK open pos DIV0',
	'CHK open el SPAN',
	'CHK roots #text:shadowtext',
	'CHK closed range DIV0',
	'CHK closed pos DIV0',
	'CHK closed el SPAN',
	'CHK idx1 DIV1',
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
