#!/bin/sh
# Checks that ideographic spaces at a line's end hang past it, in a paragraph and a text area, that they do not move a
# line aligned to its end or its center, that break-spaces keeps them on a line, and that a text area's lines break as
# word-break asks.
# Last line: browser-ideographic-space-hang-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ideographic-space-hang-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-ideographic-space-hang.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-ideographic-space-hang-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>hang</title>
<style>
body{margin:0;font:16px/20px sans-serif}
p,textarea{margin:0;padding:0;border:0;width:3.5em;font:16px/20px sans-serif}
textarea{height:20px;overflow:hidden;resize:none}
</style>
<body><script>
const S = "\u3000", range = document.createRange();
function add(name, text, css) {
	const e = document.createElement(name);
	e.style.cssText = css;
	e.append(text);
	document.body.append(e);
	return e;
}
// The lines a text takes, and how far the first character is from the left.
function lines(text, css) {
	const e = add("p", text, css);
	range.setStart(e.firstChild, 0);
	range.setEnd(e.firstChild, 1);
	return e.offsetHeight / 20 + "/" + Math.round(range.getBoundingClientRect().left);
}
function rows(text, css) {
	return add("textarea", text, css).scrollHeight / 20;
}
const long = "あいう" + S + S + S + S + "え";
console.log("HANG", lines(long, ""), lines(long, "white-space:pre-wrap"), lines(long, "text-align:right"),
    lines(long, "text-align:center"), lines("あいう" + S, "text-align:right"), lines("あいう" + S, "text-align:right;white-space:pre-wrap"),
    lines(long, "text-align:justify"), lines(long, "white-space:break-spaces"), add("p", "あ" + S, "width:min-content").offsetWidth,
    add("p", "あ い", "width:max-content;text-align-last:justify").offsetWidth < 60);
console.log("ROWS", rows(long, ""), rows("あ いうえ おか", "word-break:keep-all"), rows("ああ 。い", "width:2.5em;word-break:break-all"));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -oE '(HANG|ROWS) .*' "$work/out" > "$work/actual"
printf 'HANG 2/0 2/0 2/8 2/4 1/8 1/0 2/0 3/0 32 true\nROWS 2 3 2\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-ideographic-space-hang-host-test: PASS"
	exit 0
fi
echo "browser-ideographic-space-hang-host-test: FAIL"
exit 1
