#!/bin/sh
# Checks that a justified line grows before and after CJK punctuation and symbols as wide, also where no line may break
# between them and the text beside them, and that lines still do not break there.
# Last line: browser-text-justify-marks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-justify-marks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-text-justify-marks.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-text-justify-marks-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>justify-marks</title>
<style>
body{margin:0;font:16px/20px sans-serif}
p{margin:0;width:400px;text-align:justify;text-align-last:justify}
p.n{text-align:left;text-align-last:left}
div{width:1em;text-align:justify}
</style>
<div id="cut">あ。、い</div>
<script>
// How many times a space's growth the text before the last letters moves by: twice for a character lines grow beside.
function start(text, plain) {
	const p = document.createElement("p"), r = document.createRange();
	if (plain)
		p.className = "n";
	p.textContent = text;
	document.body.append(p);
	const at = i => { r.setStart(p.firstChild, i); r.setEnd(p.firstChild, i + 1); return r.getBoundingClientRect().left; };
	return [at(text.length - 5), at(text.length - 2)];
}
let out = "JUST";
for (const c of "、。「」（）・！ー〜々①★※Ⅲ／漢あ…—é가ㇰ") {
	const text = "ab" + c + "cd ef", j = start(text, 0), n = start(text, 1);
	out += " " + c + Math.round((j[0] - n[0]) / ((j[1] - j[0]) - (n[1] - n[0])));
}
console.log(out + " lines " + document.getElementById("cut").offsetHeight / 20);
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'JUST .*' "$work/out" > "$work/actual"
printf 'JUST 、2 。2 「2 」2 （2 ）2 ・2 ！2 ー2 〜2 々2 ①2 ★2 ※2 Ⅲ2 ／2 漢2 あ2 …0 —0 é0 가0 ㇰ0 lines 2\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-text-justify-marks-host-test: PASS"
	exit 0
fi
echo "browser-text-justify-marks-host-test: FAIL"
exit 1
