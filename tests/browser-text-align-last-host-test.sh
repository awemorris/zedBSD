#!/bin/sh
# Checks text-align-last: the last line of a block and each line before a forced
# break, the lines a control shows, and the property itself.
# Last line: browser-text-align-last-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-align-last-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-align-last}
name=browser-text-align-last-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; font: 16px/20px sans-serif; }
#place > div { width: 200px; }
i { display: inline-block; width: 60px; height: 10px; }
</style>
<body><div id="place"></div>
<script>
const say = (what, got, want) => { if (got !== want) console.log("WRONG", what, "got", got, "want", want); };

// The left of each 60 pixel piece in a block 200 pixels wide.
const three = "<i></i> <i></i> <i></i> <i></i>";
const lefts = (style, inside) => {
  place.innerHTML = `<div style="${style}">${inside}</div>`;
  return [...place.querySelectorAll("i")].map((one) => Math.round(one.getBoundingClientRect().x)).join();
};
const check = (style, inside, want) => say(style + " " + inside, lefts(style, inside), want);

// One line, which is the last.
const one = "<i></i>";
check("", one, "0");
check("text-align-last:left", one, "0");
check("text-align-last:start", one, "0");
check("text-align-last:center", one, "70");
check("text-align-last:right", one, "140");
check("text-align-last:end", one, "140");
check("text-align-last:justify", one, "0");
check("text-align:right;text-align-last:auto", one, "140");
check("text-align:right;text-align-last:left", one, "0");
check("text-align:justify", one, "0");
check("direction:rtl;text-align-last:start", one, "140");
check("direction:rtl;text-align-last:end", one, "0");
check("direction:rtl;text-align:left;text-align-last:auto", one, "0");
check("direction:rtl;text-align:justify", one, "140");
check("text-align-last:justify", "<i></i> <i></i>", "0,140");

// Only the last of several, and each before a forced break.
const at = (style, inside) => lefts(style + ";word-spacing:0;font-size:0", inside);
say("last of two", at("text-align-last:center", "<i></i><i></i><i></i><i></i>"), "0,60,120,70");
say("last right", at("text-align:center;text-align-last:right", "<i></i><i></i><i></i><i></i>"), "10,70,130,140");
say("before a break", at("text-align-last:right", "<i></i><br><i></i><i></i><i></i><i></i>"), "140,0,60,120,140");
say("pre-line", at("white-space:pre-line;text-align-last:center", "<i></i>\n<i></i>"), "70,70");
say("a block inside", at("text-align-last:right", "<i></i><div>x</div><i></i>"), "140,140");

// text-align: justify with a justified last line: all lines reach both sides.
const words = lefts("text-align:justify;text-align-last:justify", "<i></i> <i></i> <i></i> <i></i> <i></i>");
say("all justified", words, "0,70,140,0,140");

// Inherited, and in an inline block of its own.
check("text-align-last:right", `<div>${one}</div>`, "140");
check("text-align-last:right", `<div style="text-align-last:auto">${one}</div>`, "0");
check("text-align-last:right;text-indent:20px", one, "140");
check("text-align-last:center;text-indent:20px", one, "80");
place.innerHTML = `<div style="writing-mode:vertical-rl;height:100px;text-align-last:center">${one}</div>`;
say("vertical", place.querySelector("i").getBoundingClientRect().y, 45);

// Text measured by a range.
place.innerHTML = "<div style='text-align-last:right'>last</div>";
const range = document.createRange();
range.selectNodeContents(place.firstChild);
say("a range", Math.round(range.getBoundingClientRect().right), 200);

// The property.
say("supports", ["auto", "start", "end", "left", "right", "center", "justify", "match-parent", "-webkit-center", "none"].map((one) => +CSS.supports("text-align-last", one)).join(""), "1111111000");
place.innerHTML = "<div style='text-align-last:center'><b>x</b></div><p>x</p>";
say("computed", [getComputedStyle(place.querySelector("b")).textAlignLast, getComputedStyle(place.lastChild).textAlignLast].join(), "center,auto");
console.log("DONE");
</script>
HTML

# What the controls show, looked at in the picture: the top of each, and the middle its text comes to.
cat > "$work/controls.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; }
input, textarea, select { appearance: none; font: 20px/20px sans-serif; box-sizing: border-box; position: absolute; left: 0; width: 200px; height: 40px; margin: 0; padding: 0; border: 0; color: #000; background: #fff; resize: none; overflow: hidden; }
</style>
<input value="HH" style="text-align-last:center">
<input value="HH" style="top:50px;text-align-last:right">
<input value="HH" style="top:100px;text-align:center;text-align-last:right">
<select style="top:150px;text-align-last:center"><option>HH</select>
<select style="top:200px;text-align-last:right"><option>HH</select>
<textarea style="top:250px;text-align-last:center">HH</textarea>
<input type="button" value="HH" style="top:300px;text-align-last:right">
<input placeholder="HH" style="top:350px;text-align-last:center">
HTML

failed=0
for mode in "" "--threads"; do
	timeout 60 "$browser" --run $mode --width=800 --height=600 --settle-ms=300 "$work/page.html" > "$work/out.txt" 2>&1
	grep -q "DONE" "$work/out.txt" || { echo "no answer $mode"; failed=1; }
	grep "WRONG" "$work/out.txt" && failed=1
done
timeout 60 "$browser" --run --width=300 --height=400 --settle-ms=300 --output="$work/controls.ppm" "$work/controls.html" > /dev/null 2>&1
/usr/bin/python3 -I - "$work/controls.ppm" <<'PY' || failed=1
import sys

with open(sys.argv[1], 'rb') as file:
    data = file.read().split(b'\n', 3)
width = int(data[1].split()[0])
wrong = 0
for index, side in enumerate(('center', 'right', 'right', 'center', 'right', 'center', 'right', 'center')):
    xs = [x for y in range(index * 50, index * 50 + 40) for x in range(210) if data[3][3 * (y * width + x)] < 200]
    ends = (min(xs), max(xs)) if xs else (0, 0)
    good = abs(ends[0] + ends[1] + 1 - 200) < 4 if side == 'center' else 194 < ends[1] < 201
    if not good:
        print('WRONG control', index, side, ends)
        wrong = 1
sys.exit(wrong)
PY
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
