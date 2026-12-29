#!/bin/sh
# Checks the width of a column flex item with an aspect-ratio and a definite height: a stretched item is as wide as the
# container within its limits; one that is not stretched, or has an auto margin across, is as wide as its ratio gives.
# Last line: browser-flex-column-ratio-stretch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-column-ratio-stretch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-flex-column-ratio-stretch-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-flex-column-ratio.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>column ratio</title>
<style>
body{margin:0;width:800px;font:16px/20px monospace}
section{display:flex;flex-direction:column}
i{display:block;height:30px;aspect-ratio:3}
</style>
<section><i id="stretch"></i></section>
<section><i id="text">text</i></section>
<section><i id="auto-ratio" style="aspect-ratio:auto 3"></i></section>
<section><i id="margin" style="margin:0 10px"></i></section>
<section><i id="most" style="max-width:200px"></i></section>
<section><i id="frame" style="padding:5px;border:2px solid"></i></section>
<section><i id="height-limit" style="height:auto;max-height:30px"></i></section>
<section style="align-items:center"><i id="self" style="align-self:stretch"></i></section>
<section style="display:inline-flex"><i id="inline"></i><b style="width:250px"></b></section>
<section style="align-items:flex-start"><i id="start"></i></section>
<section style="align-items:center"><i id="center"></i></section>
<section><i id="auto-margin" style="margin-left:auto"></i></section>
<section><i id="own" style="width:100px"></i></section>
<section style="float:left"><i id="float"></i></section>
<script>
window.onload = () => {
	for (const item of document.querySelectorAll('i')) {
		const area = item.getBoundingClientRect();
		console.log('FC ' + item.id + ' ' + area.x + ' ' + area.width + ' ' + area.height);
	}
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=700 "$work/page.html" > "$work/out" 2>&1
grep -o 'FC .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FC stretch 0 800 30
FC text 0 800 30
FC auto-ratio 0 800 30
FC margin 10 780 30
FC most 0 200 30
FC frame 0 800 44
FC height-limit 0 800 30
FC self 0 800 30
FC inline 0 250 30
FC start 0 90 30
FC center 355 90 30
FC auto-margin 710 90 30
FC own 0 100 30
FC float 0 90 30
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
