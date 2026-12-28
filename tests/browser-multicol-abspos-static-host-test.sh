#!/bin/sh
# Checks where an absolutely positioned box without insets stands in a
# container with columns: in the column of what comes before it (or of what
# follows, at the start of a block and after a box across all the columns),
# beside blocks and in lines, in both directions.
# Last line: browser-multicol-abspos-static-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-multicol-abspos-static-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-multicol-abspos-static-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-multicol-abspos-static-host-test.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>multicol-abspos</title>
<style>
*{font:10px/20px monospace}
.m{columns:2;column-gap:0;width:200px;margin-bottom:30px}
.m b{display:block;height:20px}
.m i{position:absolute;width:10px;height:20px}
.m h6{column-span:all;margin:0}
.m p{margin:0}
.m u{display:block;height:70px}
</style>
<div class="m"><b></b><b></b><i></i><b></b><b></b></div>
<div class="m"><b></b><b></b><b></b><i></i><b></b></div>
<div class="m"><b></b><b></b><b></b><b></b><i></i></div>
<div class="m"><div><b></b><b></b><b></b><i></i><b></b></div></div>
<div class="m"><b></b><b></b><b></b><div style="margin-left:7px"><i></i><b></b></div></div>
<div class="m"><b></b><b></b><h6>s</h6><b></b><b></b><b></b><i></i><b></b></div>
<div class="m"><b></b><b></b><i></i><h6>s</h6><i></i><b></b><b></b></div>
<div class="m"><u></u><i></i><b></b></div>
<div class="m"><b></b><b></b><b></b><i style="margin:3px 0 0 4px"></i><b></b></div>
<div class="m"><b></b><b></b><b></b><i style="left:4px"></i><b></b></div>
<div class="m"><p>a<br>b<br>c<i></i><br>d</p></div>
<div class="m"><p><i></i>a<br>b<br>c<br>d<i></i></p></div>
<div class="m"><p>a<br>b<br>c<i style="display:block"></i><br>d</p></div>
<div class="m">a<br>b<br>c<i></i><br>d</div>
<div class="m" style="direction:rtl"><b></b><b></b><b></b><i></i><b></b></div>
<div class="m" style="direction:rtl"><p>a<br>b<br>c<i></i><br>d</p></div>
<div class="m" style="direction:rtl"><p>a<br>b<br>c<i style="display:block"></i><br>d</p></div>
<div class="m" style="position:relative;columns:3;width:300px;column-fill:auto;height:40px"><b></b><b></b><b></b><b></b><b></b><i></i></div>
<script>
document.querySelectorAll('.m').forEach((m, n) => {
	const o = m.getBoundingClientRect();
	const r = [...m.querySelectorAll('i')].map(e => {
		const q = e.getBoundingClientRect();
		return (q.left - o.left).toFixed(0) + ',' + (q.top - o.top).toFixed(0);
	});
	console.log('COL ' + n + ' ' + o.height.toFixed(0) + ' ' + r.join(' '));
});
</script>
PAGE

BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --width=1000 --height=800 "$work/page.html" > "$work/out" 2>&1
rc=$?
grep -o 'COL .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
COL 0 40 0,40
COL 1 40 100,20
COL 2 40 100,40
COL 3 40 100,20
COL 4 40 107,20
COL 5 80 100,60
COL 6 60 100,20 0,40
COL 7 45 100,25
COL 8 40 104,23
COL 9 40 -4,20
COL 10 40 106,0
COL 11 40 0,0 106,20
COL 12 40 100,20
COL 13 40 106,0
COL 14 40 90,20
COL 15 40 84,0
COL 16 40 90,20
COL 17 40 200,20
EXPECTED
if [ $rc -eq 0 ] && cmp -s "$work/expected" "$work/actual"; then
	echo "browser-multicol-abspos-static-host-test: PASS"
	exit 0
fi
diff "$work/expected" "$work/actual"
echo "browser-multicol-abspos-static-host-test: FAIL (exit $rc)"
exit 1
