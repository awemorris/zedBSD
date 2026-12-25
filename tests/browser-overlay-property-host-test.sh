#!/bin/sh
# Checks CSS overlay property parsing, serialization, CSS.supports, style presence,
# UA-only computed value, and top-layer modal dialog / popover computed overlay
# per CSS Positioned Layout Module Level 4 section 4.1.
# Also verifies post-render dynamic mutation.
# Last line: browser-overlay-property-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-overlay-property-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-overlay-property}
name=browser-overlay-property-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<dialog id=dlg>d</dialog>
<div id=pop popover>p</div>
<script>
var d = document.getElementById('box');
['auto', 'none', 'xx', 'inherit', 'initial', 'unset'].forEach(function (v) {
	d.style.cssText = '';
	d.style.setProperty('overlay', v);
	console.log('CHK val', v, '[' + d.style.getPropertyValue('overlay') + ']', '[' + getComputedStyle(d).getPropertyValue('overlay') + ']', CSS.supports('overlay', v));
});
console.log('CHK in', 'overlay' in d.style);
var dlg = document.getElementById('dlg');
var pop = document.getElementById('pop');
var d0 = getComputedStyle(dlg).overlay;
dlg.show();
var d1 = getComputedStyle(dlg).overlay;
dlg.close();
dlg.showModal();
var d2 = getComputedStyle(dlg).overlay;
dlg.close();
var p0 = getComputedStyle(pop).overlay;
pop.showPopover();
var p1 = getComputedStyle(pop).overlay;
pop.hidePopover();
console.log('CHK top', d0, d1, d2, p0, p1);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
setTimeout(function () {
	var d = document.getElementById('box');
	d.style.overlay = 'auto';
	console.log('DYN', '[' + d.style.overlay + ']', getComputedStyle(d).overlay);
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
	'CHK val auto [auto] [none] true',
	'CHK val none [none] [none] true',
	'CHK val xx [] [none] false',
	'CHK val inherit [inherit] [none] true',
	'CHK val initial [initial] [none] true',
	'CHK val unset [unset] [none] true',
	'CHK in true',
	'CHK top none none auto none auto',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [auto] none']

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
