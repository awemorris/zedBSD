#!/bin/sh
# Checks the order the characters of text with bidirectional formatting
# characters are drawn in (UAX #9 rules X1 to X8: LRO, RLO, PDF, LRI, RLI,
# FSI, PDI, nested, unclosed and lone ones), and the direction each paragraph
# of a unicode-bidi: plaintext block takes (rules P2 and P3).  The places are
# read with Range.getClientRects().
# Last line: browser-bidi-controls-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-bidi-controls-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-bidi-controls.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-bidi-controls-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>bidi-controls</title>
<style>
body{margin:0;font:16px/20px monospace}
div,pre{width:400px;margin:0;font:inherit}
.p{unicode-bidi:plaintext;white-space:pre}
</style>
<div id="rlo">abc &#x202E;def&#x202C; ghi</div>
<div id="lro" dir="rtl">&#x202D;&#x5D0;&#x5D1;&#x5D2;&#x202C;</div>
<div id="rli">a &#x2067;b c!&#x2069; d</div>
<div id="fsi">a &#x2068;&#x5D0; &#x5D1;&#x2069; d</div>
<div id="nest">&#x202E;ab&#x202D;cd&#x202C;ef&#x202C;</div>
<div id="open">x&#x202E;yz</div>
<div id="lone">ab&#x202C;&#x2069;cd</div>
<div id="isolated">a &#x2067;b &#x202C;c!&#x2069; d</div>
<pre id="pre" dir="auto">&#x5D0;
abc.
~~!
&#x5D0;</pre>
<div id="rtlblock" dir="rtl" class="p">abc.

&#x5D0;.</div>
<div id="repaint">abc &#x202E;def&#x202C; ghi</div>
<script>
function place(id, ch) {
	var walker = document.createTreeWalker(document.getElementById(id), NodeFilter.SHOW_TEXT);
	var node, at, range, rect;
	while ((node = walker.nextNode())) {
		at = node.data.indexOf(ch);
		if (at < 0)
			continue;
		range = document.createRange();
		range.setStart(node, at);
		range.setEnd(node, at + 1);
		rect = range.getClientRects()[0];
		return rect ? rect.left - document.getElementById(id).getBoundingClientRect().left : NaN;
	}
	return NaN;
}
function order(id, chars) {
	var i;
	for (i = 1; i < chars.length; i++) {
		if (!(place(id, chars[i - 1]) < place(id, chars[i])))
			return "NO " + id + " " + chars[i - 1] + "@" + place(id, chars[i - 1]) + " " + chars[i] + "@" + place(id, chars[i]);
	}
	return "ok " + id;
}
function check(name, held) {
	return (held ? "ok " : "NO ") + name;
}
addEventListener("load", function () {
	var out = [];
	out.push(order("rlo", "abcfedghi"));
	out.push(order("lro", "\u05D0\u05D1\u05D2"));
	out.push(order("rli", "a!bcd"));
	out.push(order("fsi", "a\u05D1\u05D0d"));
	out.push(order("nest", "fecdba"));
	out.push(order("open", "xzy"));
	out.push(order("lone", "abcd"));
	out.push(order("isolated", "a!bcd"));
	out.push(order("pre", "abc."));
	out.push(check("pre-first-right", place("pre", "\u05D0") > 300));
	out.push(check("pre-second-left", place("pre", "a") < 1));
	out.push(check("pre-neutral-ltr", place("pre", "!") > place("pre", "~") && place("pre", "~") < 1));
	out.push(check("block-latin-left", place("rtlblock", "a") < 1));
	out.push(check("block-hebrew-right", place("rtlblock", "\u05D0") > 300 && place("rtlblock", "\u05D0") > 380));
	out.push(check("text", document.getElementById("rlo").textContent === "abc \u202Edef\u202C ghi"));
	var moved = document.getElementById("repaint");
	moved.firstChild.data = "abc def ghi";
	out.push(order("repaint", "abcdefghi"));
	moved.firstChild.data = "abc \u202Edef\u202C ghi";
	out.push(order("repaint", "abcfedghi"));
	console.log("BIDI " + out.join(", "));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=600 "$work/page.html" > "$work/out" 2>&1
line=$(grep -a 'BIDI ' "$work/out" | head -1)
echo "$line"
failed=0
case $line in
*"NO "*) failed=1 ;;
*"ok repaint"*) ;;
*) failed=1 ;;
esac
if [ "$failed" = 0 ]; then
	echo "browser-bidi-controls-host-test: PASS"
else
	echo "browser-bidi-controls-host-test: FAIL"
	exit 1
fi
