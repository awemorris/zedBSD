#!/bin/sh
# Checks which characters of a text a ::first-letter takes: the punctuation of
# any script before the letter, the one after it that is no dash or opening
# bracket, and nothing from a text of punctuation alone.
# Last line: browser-first-letter-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-first-letter-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-first-letter-units}
name=browser-first-letter-units-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>div{width:max-content}.l::first-letter{letter-spacing:100px}</style>
<div id="plain"></div><div id="place" class="l"></div>
<script>
// Each unit of the first letter is 100 pixels wider.
const cases = {
  "あいう": 1, "「あいう": 2, "あ、いう": 2, "、。あいう": 3, "・あいう": 2, "『「あいう": 3, "あ」、いう": 3, "(1) abc": 3,
  "$100": 1, "+abc": 1, "-abc": 2, "*abc": 2, "<abc": 1, "a-bc": 1, "a.bc": 2, "a...bc": 4, "a(bc": 1, "「 あい": 3,
  "あ「いう": 1, "あ〜い": 1, "〜あい": 2, "…あい": 2, "！あい": 2, "（あ）い": 3, "【あ】い": 3, "(": 0, "「": 0, "、": 0,
  "=abc": 1, "a/bc": 2, "“abc": 2, "a—bc": 1, "＃あい": 2, "＋あい": 1, "■あい": 1, "※あい": 2, "1.あ": 2, "①あ": 1,
  "「\u3000あ": 0
};
for (const text in cases) {
  plain.textContent = place.textContent = text;
  const got = Math.round((place.getBoundingClientRect().width - plain.getBoundingClientRect().width) / 100);
  if (got !== cases[text])
    console.log("WRONG", text, got);
}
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
