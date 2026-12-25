#!/bin/sh
# Checks that SVG element event handler content attributes compile with
# parameter name `evt`, while resolving `event` via window.event, keeping the
# attribute's name the element's own and leaving HTML element handlers unchanged
# (HTML Standard section 8.1.7.1.1, SVG 2 section 15.5).
# Last line: browser-svg-handler-evt-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-handler-evt-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-handler-evt}
name=browser-svg-handler-evt-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><body><script>
const C = (...a) => console.log('CHK', ...a);
const H = h => { const d = document.createElement('div'); d.innerHTML = h; document.body.append(d); return d; };

// SVG element handler: evt parameter, window.event accessible
const sv = H('<svg><g onclick="console.log(\'CHK\',\'svg\',typeof evt,typeof event,evt===event)"></g></svg>').querySelector('g');
sv.dispatchEvent(new Event('click'));

// HTML element handler: event parameter unchanged, evt is undefined
const ht = H('<div onclick="console.log(\'CHK\',\'html\',typeof evt,typeof event)"></div>').firstChild;
ht.dispatchEvent(new Event('click'));

// The attribute's name inside the handler is the element's own property, which it may clear.
const sn = H('<svg><g onclick="onclick=null"></g></svg>').querySelector('g');
sn.dispatchEvent(new Event('click'));
C('name', String(sn.onclick));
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
	'CHK svg object object true',
	'CHK html undefined object',
	'CHK name null',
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
