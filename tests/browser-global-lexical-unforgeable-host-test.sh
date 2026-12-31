#!/bin/sh
# Checks that a script's let or const of a name whose property of the window cannot
# be redefined is a SyntaxError, and that other names of the window can be declared.
# Last line: browser-global-lexical-unforgeable-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-global-lexical-unforgeable-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-global-lexical-unforgeable}
name=browser-global-lexical-unforgeable-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<script>var ran = [], taken = 1;</script>
<script>const top = 1; ran.push("top");</script>
<script>let document = 1; ran.push("document");</script>
<script>let window = 1; ran.push("window");</script>
<script>let location = 1; ran.push("location");</script>
<script>let undefined = 1; ran.push("undefined");</script>
<script>let taken = 1; ran.push("taken");</script>
<script>let name = 1, status = 2; const parent = 3; ran.push("others" + name + status + parent);</script>
<script>{ let top = 1; ran.push("block" + top); }</script>
<script>
if (ran.join() !== "others123,block1" || top !== window)
  console.log("WRONG " + ran);
console.log("DONE");
</script>
HTML

# The page says what is not as wanted.
timeout 60 "$browser" --run --settle-ms=500 "file://$work/page.html" > "$work/log" 2>&1
grep "WRONG" "$work/log"
if grep -q "DONE" "$work/log" && ! grep -q "WRONG" "$work/log"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
