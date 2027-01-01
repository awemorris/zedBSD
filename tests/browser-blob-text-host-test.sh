#!/bin/sh
# Checks on the Linux host that the text and the bytes of a Blob are those of
# the UTF-8 standard (a byte order mark goes, a broken sequence is as many
# U+FFFD as it has parts, a lone surrogate is one), the same as FileReader,
# Response and TextEncoder give, and that a text of 8 MiB is taken at once.
# Last line: browser-blob-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blob-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-blob-text}
name=browser-blob-text-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>The text of a Blob</title>
<script>
function hex(list) { return Array.from(list).map(function (x) { return x.toString(16); }).join(' '); }
function units(text) { return hex(Array.from({ length: text.length }, function (x, i) { return text.charCodeAt(i); })); }
function read(blob) {
	return new Promise(function (resolve) {
		var reader = new FileReader();
		reader.onload = function () { resolve(reader.result); };
		reader.readAsText(blob);
	});
}
var sequences = {
	mark: [0xef, 0xbb, 0xbf, 0x41], marks: [0xef, 0xbb, 0xbf, 0xef, 0xbb, 0xbf, 0x41], three: [0xe2, 0x82, 0x41], end: [0x41, 0xe2, 0x82],
	four: [0xf0, 0x9f, 0x98, 0x42], long: [0xc0, 0xaf], early: [0xe0, 0x80, 0x80], surrogate: [0xed, 0xa0, 0x80],
	good: [0xf0, 0x9f, 0x98, 0x80, 0xe3, 0x81, 0x82], past: [0xf4, 0x90, 0x80, 0x80], empty: []
};
var texts = { lone: 'a\ud800b', low: '\udc00', pair: '\ud83d\ude00', zero: 'a\0b' };
(async function () {
	var name, blob, text, same, bytes;
	for (name in sequences) {
		blob = new Blob([new Uint8Array(sequences[name])]);
		text = await blob.text();
		same = text === await read(blob) && text === await new Response(blob).text();
		console.log(name + ' [' + units(text) + '] ' + same);
	}
	for (name in texts) {
		bytes = hex(new Uint8Array(await new Blob([texts[name]]).arrayBuffer()));
		same = bytes === hex(new TextEncoder().encode(texts[name]));
		console.log(name + ' [' + bytes + '] ' + same);
	}
	console.log('parts ' + await new Blob([5, null, { toString: function () { return 'o'; } }, undefined]).text());
	try { new Blob([Symbol('x')]); console.log('symbol taken'); } catch (error) { console.log('symbol ' + error.name); }
	text = 'The quick brown fox jumps over the lazy dog.\n\u3042'.repeat(174763);
	blob = new Blob([text]);
	same = await blob.text() === text;
	console.log('large ' + blob.size + ' ' + same);
})();
</script>
HTML
cat > "$work/expected" <<'TEXT'
mark [41] true
marks [feff 41] true
three [fffd 41] true
end [41 fffd] true
four [fffd 42] true
long [fffd fffd] true
early [fffd fffd fffd] true
surrogate [fffd fffd fffd] true
good [d83d de00 3042] true
past [fffd fffd fffd fffd] true
empty [] true
lone [61 ef bf bd 62] true
low [ef bf bd] true
pair [f0 9f 98 80] true
zero [61 0 62] true
parts 5nulloundefined
symbol TypeError
large 8388624 true
TEXT

# The large text takes well under a second; made a character at a time in script it takes more than ten.
timeout 5 "$browser" --run "$work/test.html" > "$work/out" 2> "$work/err"
status=$?
if [ "$status" -eq 0 ] && cmp -s "$work/expected" "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "status $status"
diff "$work/expected" "$work/out"
echo "$name: FAIL"
exit 1
