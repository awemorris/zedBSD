#!/bin/sh
# Checks the width of a number field: with both limits, that of a text field as
# long as the longest value and of its spin button; else a text field's.  A text
# field's is whole pixels.
# Last line: browser-number-field-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-number-field-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-number-field-width}
name=browser-number-field-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<div id="place"></div>
<script>
// The attributes, and how many characters the field is wide (0 for a text field's own width).
const cases = {
  "": 0, "min=0": 0, "max=9": 0, "min=0 max=9": 1, "min=1 max=99": 2, "min=0 max=100": 3, "min=-5 max=9": 2, "min=-50 max=9": 3,
  "min=0 max=9 step=0.1": 3, "min=0 max=9 step=0.05": 4, "min=0 max=9 step=any": 0, "min=0.25 max=9": 4, "min=0 max=1000000000": 10,
  "min=0 max=99 size=20": 2, "min=5 max=1": 1, "min=x max=10": 0, "min=0 max=99 step=1000": 4, "min=0 max=99 step=-1": 2,
  "min=0 max=99 value=123456": 2, "min=0 max=10.50": 5, "min=0 max=007": 1, "min=-0.5 max=-0.1": 4, "min=0 max=1e-3": 5
};
const width = (html) => { place.innerHTML = html; return place.firstChild.getBoundingClientRect().width; };
for (const attributes in cases) {
  const count = cases[attributes];
  const want = count === 0 ? width("<input>") : width(`<input size=${count}>`) + 15;
  const got = width(`<input type=number ${attributes}>`);
  if (got !== want)
    console.log("WRONG", attributes, got, want);
  if (want % 1 !== 0)
    console.log("WRONG fraction", want);
}
// A limit given later.
width("<input type=number min=0>");
place.firstChild.max = "99";
if (place.firstChild.getBoundingClientRect().width !== width("<input size=2>") + 15)
  console.log("WRONG later");
console.log("DONE");
</script>
HTML

# The page says whether each place is the wanted one.
timeout 30 "$browser" --run --settle-ms=300 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
failed=0
grep -q "DONE" "$work/log" || failed=1
grep -q "WRONG" "$work/log" && failed=1
grep -E "WRONG" "$work/log"
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
