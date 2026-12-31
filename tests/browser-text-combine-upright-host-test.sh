#!/bin/sh
# Checks text-combine-upright: all in a vertical line: the characters stand side by side in the room of one character,
# at most a tenth over the font size wide (narrowed beyond that), measured and drawn alike; none, sideways modes and
# the CSSOM stay as they are.
# Last line: browser-text-combine-upright-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-combine-upright-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-text-combine-upright-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-text-combine-upright.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>combine</title>
<style>
body{margin:0;font:20px/40px sans-serif}
div{writing-mode:vertical-rl;height:400px}
b{text-combine-upright:all;font-weight:normal}
</style>
<div id="one">年<b>1</b>月</div>
<div id="two">年<b>12</b>月</div>
<div id="three">年<b>365</b>月</div>
<div id="spaces">年<b> 12 </b>月</div>
<div id="nested">年<b>1<i>2</i>3</b>月</div>
<div id="spaced">年<b style="letter-spacing:5px">12</b>月</div>
<div id="upright" style="text-orientation:upright">年<b>12</b>月</div>
<div id="sideways" style="writing-mode:sideways-rl">年<b>12</b>月</div>
<p id="outer" style="text-combine-upright:all"><span id="inner">x</span></p>
<script>
const along = (box, index) => {
	const range = document.createRange();
	range.selectNodeContents(box.childNodes[index]);
	return range.getBoundingClientRect();
};
for (const id of ["one", "two", "three", "spaces", "nested", "spaced", "upright"]) {
	const div = document.getElementById(id), b = div.querySelector("b").getBoundingClientRect();
	const next = along(div, 2).top - along(div, 0).top;
	console.log("TC " + id + " " + Math.round(b.height) + " " + Math.round(next));
}
const sideways = document.getElementById("sideways").querySelector("b").getBoundingClientRect();
console.log("TC sideways-rl " + (Math.round(sideways.height) !== 20));
const range = document.createRange();
range.selectNodeContents(document.getElementById("three").querySelector("b").firstChild);
const wide = range.getBoundingClientRect();
console.log("TC 365-wide " + (wide.width > 0 && wide.width <= 22.01) + " " + Math.round(wide.height));
const e = document.createElement("div");
document.body.appendChild(e);
for (const value of ["none", "all", "ALL", "digits", "digits 2"]) {
	e.style.textCombineUpright = "";
	e.style.textCombineUpright = value;
	console.log("TC set " + value + " [" + e.style.textCombineUpright + "] " + getComputedStyle(e).textCombineUpright);
}
console.log("TC initial " + getComputedStyle(document.body).textCombineUpright);
console.log("TC inherited " + getComputedStyle(document.getElementById("inner")).textCombineUpright);
console.log("TC supports " + CSS.supports("text-combine-upright", "all") + " " + CSS.supports("text-combine-upright", "digits"));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'TC .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
TC one 20 40
TC two 20 40
TC three 20 40
TC spaces 20 40
TC nested 60 80
TC spaced 20 40
TC upright 20 40
TC sideways-rl true
TC 365-wide true 20
TC set none [none] none
TC set all [all] all
TC set ALL [all] all
TC set digits [] none
TC set digits 2 [] none
TC initial none
TC inherited all
TC supports true false
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# The drawn text: the two digits stand side by side as two bars within 110px across the middle of the 120px line and
# within one em along it; five digits are narrowed to the same room.
for digits in 11 11111; do
	cat > "$work/$digits.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}
div{writing-mode:vertical-rl;font:100px/120px sans-serif;color:#000;width:120px;height:300px}
b{text-combine-upright:all;font-weight:normal}</style>
<div><b>$digits</b></div>
PAGE
	timeout 60 "$browser" --render --output="$work/$digits.ppm" --width=200 --height=300 "$work/$digits.html" \
	    > "$work/render-$digits" 2>&1 || { cat "$work/render-$digits"; failed=1; }
done
/usr/bin/python3 -I - "$work/11.ppm" "$work/11111.ppm" <<'PY' || failed=1
import sys
def ink(path):
    data = open(path, "rb").read()
    fields = []
    at = 0
    while len(fields) < 4:
        while data[at] in b" \t\r\n":
            at += 1
        start = at
        while data[at] not in b" \t\r\n":
            at += 1
        fields.append(data[start:at])
    at += 1
    width = int(fields[1])
    height = int(fields[2])
    return width, height, [[data[at + (y * width + x) * 3] < 128 for x in range(width)] for y in range(height)]
def runs(flags):
    found = []
    for index, flag in enumerate(flags):
        if flag and (not found or found[-1][1] != index):
            found.append([index, index + 1])
        elif flag:
            found[-1][1] = index + 1
    return found
failed = 0
for path, name in ((sys.argv[1], "11"), (sys.argv[2], "11111")):
    width, height, dark = ink(path)
    rows = runs([any(row) for row in dark])
    columns = runs([any(dark[y][x] for y in range(height)) for x in range(width)])
    if not rows or not columns:
        print("%s: no ink" % name)
        failed = 1
        continue
    left, right = columns[0][0], columns[-1][1]
    top, bottom = rows[0][0], rows[-1][1]
    good = right - left <= 110 and bottom <= 100 and abs((left + right) / 2 - 60) <= 8
    if name == "11":
        good = good and len(columns) == 2
    else:
        good = good and right - left > 80
    print("%s ink across %d..%d along %d..%d columns=%d %s" % (name, left, right, top, bottom, len(columns), "ok" if good else "FAIL"))
    if not good:
        failed = 1
sys.exit(failed)
PY

if [ $failed -eq 0 ]; then
	echo "browser-text-combine-upright-host-test: PASS"
	exit 0
fi
echo "browser-text-combine-upright-host-test: FAIL"
exit 1
