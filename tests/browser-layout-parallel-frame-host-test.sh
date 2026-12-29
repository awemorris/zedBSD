#!/bin/sh
# Checks a page with an iframe, laid out again and again by a script that asks
# for sizes, under every way the layout may use threads
# (BROWSER_LAYOUT_PARALLEL=off, on, verify, shuffle and serial-copy):
#   1. The browser ends well.
#   2. The deep layout dump is the one of off.
#   3. The sizes the script reads are the ones of off.
#   4. The ways that compare (verify, shuffle, serial-copy) compared at least
#      one layout, and found no difference.
# Last line: browser-layout-parallel-frame-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-parallel-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}

fail() {
	echo "browser-layout-parallel-frame-host-test: FAIL ($1)"
	exit 1
}

[ -x "$browser" ] || fail "build"
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-layout-parallel-frame.XXXXXX") || exit 1
fi

# The page: an iframe among text (its box is found through the lines), and a
# query container (whose size makes the first layout run again).  The script
# asks for the iframe's box after each change, all in one turn.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>layout-parallel-frame</title>
<style>
body { margin: 0; font: 16px/20px sans-serif; }
.size { container-type: inline-size; width: 50%; }
.kept { width: 40px; height: 10px; }
@container (min-width: 150px) { .kept { width: 80px; } }
</style>
<p id="line">alpha beta <iframe id="frame" srcdoc="<p>inside the frame" style="width: 100px; height: 60px"></iframe> gamma delta epsilon</p>
<div class="size" id="size"><div class="kept" id="kept"></div></div>
<script>
onload = function () {
	const line = document.getElementById('line');
	const frame = document.getElementById('frame');
	for (let turn = 1; turn <= 6; turn++) {
		line.appendChild(document.createTextNode(' more words ' + turn));
		line.style.width = (200 + turn * 10) + 'px';
		frame.style.width = (100 + turn) + 'px';
		const width = frame.getBoundingClientRect().width;
		console.log('TURN ' + turn + ' ' + width + ' ' + frame.contentWindow.innerWidth);
	}
};
</script>
PAGE

# Each way, compared with off (the first).
for mode in off on verify shuffle serial-copy; do
	BROWSER_LAYOUT_DEEP=1 BROWSER_LAYOUT_CACHE_STATS=1 BROWSER_LAYOUT_GRAIN=0 BROWSER_LAYOUT_PARALLEL=$mode \
	    timeout 60 "$browser" --settle-ms=350 --width=420 --height=600 --dump=layout --threads "$work/page.html" \
	    > "$work/dump.$mode" 2> "$work/err.$mode"
	rc=$?
	[ "$rc" -eq 0 ] || fail "$mode: exit $rc"

	# The boxes, and what the script read.
	cmp -s "$work/dump.off" "$work/dump.$mode" || fail "$mode: dump differs"
	grep -o 'TURN .*' "$work/err.$mode" > "$work/said.$mode"
	[ "$(grep -c '^TURN ' "$work/said.$mode")" -eq 6 ] || fail "$mode: script did not run to its end"
	cmp -s "$work/said.off" "$work/said.$mode" || fail "$mode: script output differs"

	# The ways that compare did so, and agreed.
	case $mode in
	verify|shuffle|serial-copy)
		grep -q 'parallel_verified=[1-9]' "$work/err.$mode" || fail "$mode: not verified"
		grep -q 'parallel_differ=0 ' "$work/err.$mode" || fail "$mode: trees differ"
		;;
	esac
done
echo "browser-layout-parallel-frame-host-test: PASS"
