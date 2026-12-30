#!/bin/sh
# # Checks where a box placed by an anchor stands as transforms change, when it
# # comes after frames that moved a box of the page without it, and after it goes.
# Last line: browser-anchor-moving-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-anchor-moving-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-anchor-moving-transform.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-anchor-moving-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
#at{position:absolute;left:50px;top:50px;width:40px;height:20px;anchor-name:--at;transform:translateX(0)}
#by{position:absolute;position-anchor:--at;left:anchor(right);top:anchor(bottom);width:10px;height:10px;transform:translateX(0)}
</style><div id="at"></div><script>
const check = (name, got, want) => console.log((got === want ? 'PASS ' : 'FAIL ') + name + (got === want ? '' : ': ' + got + ' not ' + want));
const frame = () => new Promise(go => requestAnimationFrame(() => setTimeout(go, 0)));
const place = e => { const r = e.getBoundingClientRect(); return r.left + ' ' + r.top; };
onload = async () => {
	// Frames that move a box of a tree without an anchored one.
	for (let x = 1; x <= 5; x++) { at.style.transform = 'translateX(' + x + 'px)'; await frame(); }
	check('the box moved', place(at), '55 50');
	const by = document.createElement('div');
	by.id = 'by';
	document.body.append(by);
	await frame();
	const moved = async (x) => {
		at.style.transform = 'translateX(' + x + 'px)';
		by.style.transform = 'translateX(' + x + 'px)';
		await frame();
		const now = place(by);
		document.body.style.display = 'none';
		await frame();
		document.body.style.display = '';
		await frame();
		check('the anchored box is where a new layout puts it, ' + x, now, place(by));
	};
	for (const x of [20, 30, 500]) await moved(x);
	by.remove();
	await frame();
	for (let x = 1; x <= 5; x++) { at.style.transform = 'translateX(' + x + 'px)'; await frame(); }
	check('the box moves again', place(at), '55 50');
	console.log('done');
};
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600  --threads --settle-ms=4000 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
