#!/bin/sh
# Checks the box of a ::first-letter: one that floats is beside the text's lines,
# one with a margin and padding takes their room, and its font size is relative
# to that of the inline box its letter is in.
# Last line: browser-first-letter-float-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-first-letter-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-first-letter-float}
name=browser-first-letter-float-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body{margin:0;width:300px;font:16px/20px sans-serif}p{margin:0}
.f::first-letter{float:left;width:auto;font-size:40px;line-height:40px;margin:0 10px 0 0;padding:0 5px}
.r::first-letter{float:right;font-size:40px;line-height:40px}
.m::first-letter{margin:0 30px 0 20px;padding:0 7px}
.e::first-letter{font-size:2em}
</style>
<p id="f" class="f">Hello and a text that is long enough to go on over the three lines or more that this needs to be tested</p>
<p id="r" class="r">Hello and a text that is long enough to go on over the three lines or more that this needs to be tested</p>
<p id="p">Hello</p><p id="m" class="m">Hello</p>
<p id="e" class="e"><b style="font-size:30px">HH</b></p>
<p id="b" class="e" style="display:inline-block">HH</p>
<script>
function check(name, got) {
  if (!got)
    console.log("WRONG", name);
}
// The rectangle of some characters of a paragraph's text.
function part(place, from, to) {
  const range = document.createRange();
  let text = place.firstChild;
  if (text.nodeType !== 3)
    text = text.firstChild;
  range.setStart(text, from);
  range.setEnd(text, to);
  return range.getBoundingClientRect();
}
const near = (a, b) => Math.abs(a - b) < 1.5;
let letter = part(f, 0, 1), rest = part(f, 1, 2), last = part(f, f.textContent.length - 3, f.textContent.length);
check("float-left", near(letter.left, 5));
check("float-size", letter.height > 35);
check("float-rest", near(rest.left, letter.right + 15));
check("float-first-line", rest.top >= f.offsetTop && rest.top < f.offsetTop + 5);
check("float-last-line", last.top > f.offsetTop + 35);
letter = part(r, 0, 1);
check("float-right", near(letter.right, 300));
check("float-right-rest", near(part(r, 1, 2).left, 0));
check("margin", near(part(m, 0, 1).left, 27));
check("margin-after", near(part(m, 1, 2).left, part(p, 1, 2).left + 64));
check("inherits", near(part(e, 0, 1).width, 2 * part(e, 1, 2).width));
check("inline-block", near(part(b, 0, 1).width, 2 * part(b, 1, 2).width));
f.textContent = "Another";
check("changed", near(part(f, 1, 2).left, part(f, 0, 1).right + 15));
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
