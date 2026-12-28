#!/bin/sh
# Checks the edges of a box cut between columns: the last part of a block and
# of a float has their bottom border and padding, and an empty float without a
# height that stands past the end of a column goes to the next one, not cut.
# Last line: browser-multicol-cut-edges-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-multicol-cut-edges-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-multicol-cut-edges-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-multicol-cut-edges-host-test.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><style>*{margin:0}.m{columns:2;column-gap:0;width:200px;height:40px;column-fill:auto;margin-bottom:20px}
.e{height:40px;border:6px solid red;padding:4px;background:lime}b{display:block;height:36px}
.f{float:left;width:30px;background:blue}u{display:block;height:10px}</style>
<div class=m><div class=e></div></div>
<div class=m><div class=e style="float:left;width:50px"></div></div>
<div class=m><b style="margin-bottom:20px"></b><div class=f></div><u></u></div>
<div class=m><b style="margin-bottom:60px"></b><div class=f></div><u></u></div>
PAGE

timeout 60 "$browser" --dump=paint --width=1000 --height=800 "$work/page.html" > "$work/actual" 2> "$work/err"
rc=$?
cat > "$work/expected" <<'EXPECTED'
canvas 1000.00 x 800.00 #ffffffff
rect 0.00 0.00 100.00 40.00 #ff00ff00
rect 0.00 0.00 100.00 6.00 #ffff0000
rect 94.00 6.00 6.00 34.00 #ffff0000
rect 0.00 6.00 6.00 34.00 #ffff0000
rect 100.00 0.00 100.00 20.00 #ff00ff00
rect 194.00 0.00 6.00 14.00 #ffff0000
rect 100.00 14.00 100.00 6.00 #ffff0000
rect 100.00 0.00 6.00 14.00 #ffff0000
rect 0.00 60.00 70.00 40.00 #ff00ff00
rect 0.00 60.00 70.00 6.00 #ffff0000
rect 64.00 66.00 6.00 34.00 #ffff0000
rect 0.00 66.00 6.00 34.00 #ffff0000
rect 100.00 60.00 70.00 20.00 #ff00ff00
rect 164.00 60.00 6.00 14.00 #ffff0000
rect 100.00 74.00 70.00 6.00 #ffff0000
rect 100.00 60.00 6.00 14.00 #ffff0000
EXPECTED
if [ $rc -eq 0 ] && cmp -s "$work/expected" "$work/actual"; then
	echo "browser-multicol-cut-edges-host-test: PASS"
	exit 0
fi
diff "$work/expected" "$work/actual"
echo "browser-multicol-cut-edges-host-test: FAIL (exit $rc)"
exit 1
