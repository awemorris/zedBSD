#!/bin/sh
# Checks where an absolutely positioned box with auto offsets stands inside an
# inline box with a margin, a border and padding: after those of its start
# side when nothing comes before it in the inline box, on the line that side
# is on; an edge a later line only repeats (box-decoration-break: clone) moves
# nothing.  The expected places are Chromium's.
# Last line: browser-inline-static-position-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-static-position-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-inline-static-position}
name=browser-inline-static-position-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
body { margin: 20px; font: 16px/24px sans-serif; }
.w { position: relative; width: 200px; margin: 0 0 30px 10px; }
.s { padding: 3px 7px 4px 9px; border: solid #888; border-width: 1px 2px 3px 4px; }
em { display: inline; position: absolute; width: 10px; height: 10px; }
i { display: inline-block; width: 60px; height: 10px; }
u { display: inline-block; width: 20px; height: 10px; }
.c { box-decoration-break: clone; -webkit-box-decoration-break: clone; padding: 0 5px; }
</style><body>
<div class=w id=first><span class=s><em></em><i></i></span></div>
<div class=w id=only><i></i><span class=s><em></em></span></div>
<div class=w id=nested><i></i><span class=s><b><em></em></b><i></i></span></div>
<div class=w id=twice><span class=s><span class=s><em></em><i></i></span></span></div>
<div class=w id=margin><span class=s style="margin-left:5px"><em></em><i></i></span></div>
<div class=w id=after><i></i><span class=s><i></i><em></em><i></i></span></div>
<div class=w id=wraps><i></i><i></i><i></i><span class=s><em></em><i></i></span></div>
<div class=w id=break><span class=s><i></i><br><em></em><i></i></span></div>
<div class=w id=moved><span class=s style="position:relative;left:6px;top:2px"><em></em><i></i></span></div>
<div class=w id=centre style="text-align:center"><span class=s><em></em><i></i></span></div>
<div class=w id=right dir=rtl><span class=s><em></em><i></i></span></div>
<div class=w id=block><span class=s><em style="display:block"></em><i></i></span></div>
<div class=w id=pull><a style="padding-left:20px"><em style="margin-left:-20px"></em>link</a></div>
<div class=w id=clone><u></u><span class=c><i></i><i></i><em></em><i></i><i></i></span></div>
<div class=w id=clonebreak><u></u><span class=c><i></i><br><em></em><i></i></span></div>
<div class=w id=clonetwice><u></u><span class=c><i></i><br><span class=c><em></em><i></i></span></span></div>
<div class=w id=clonestart><i></i><i></i><i></i><span class=c><em></em><i></i></span></div>
<div class=w id=cloneinner><u></u><span class=c><i></i><i></i><span class=c><em></em><i></i></span></span></div>
<div class=w id=clonertl dir=rtl><u></u><span class=c><i></i><br><em></em><i></i></span></div>
<script>
document.querySelectorAll('.w').forEach(function (w) {
	var at = w.getBoundingClientRect();
	var box = w.querySelector('em').getBoundingClientRect();
	console.log('AT', w.id, Math.round(box.left - at.left), Math.round(box.top - at.top));
});
</script>
HTML

timeout 60 "$browser" --run "$work/test.html" > "$work/test.out" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }
grep -o 'AT .*' "$work/test.out" > "$work/got"
cat > "$work/want" <<'WANT'
AT first 13 0
AT only 73 0
AT nested 73 0
AT twice 26 0
AT margin 18 0
AT after 133 0
AT wraps 13 24
AT break 0 24
AT moved 19 2
AT centre 72 0
AT right 181 0
AT block 0 0
AT pull 0 0
AT clone 145 0
AT clonebreak 5 24
AT clonetwice 10 24
AT clonestart 5 24
AT cloneinner 10 24
AT clonertl 185 24
WANT
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
