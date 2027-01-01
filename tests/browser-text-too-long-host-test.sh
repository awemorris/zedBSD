#!/bin/sh
# Checks that a text longer than a string may be, made by a method of the
# page (TextDecoder, btoa, Response.text, Blob.text), is a RangeError the script can
# catch and does not end the page.  Takes about 2 GB of memory and 20 s.
# Last line: browser-text-too-long-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-too-long-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-too-long}
name=browser-text-too-long-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Texts too long</title>
<script>
var bytes = new Uint8Array(536870912);
function check(name, make) {
	var text;
	try {
		text = make();
		console.log(name + ' ' + text.length);
	} catch (error) {
		console.log(name + ' ' + error.name);
	}
}
check('decode', function () { return new TextDecoder().decode(bytes); });
check('legacy', function () { return new TextDecoder('windows-1252').decode(bytes); });
check('btoa', function () { return btoa('x'.repeat(402653167)); });
check('short', function () { return btoa('ab') + atob('YWI=') + new TextDecoder().decode(bytes.subarray(0, 3)); });
new Response(bytes).text().then(function (text) { console.log('text ' + text.length); }, function (error) { console.log('text ' + error.name); });
new Blob([bytes]).text().then(function (text) { console.log('blob ' + text.length); }, function (error) { console.log('blob ' + error.name); });
</script>
<script>console.log('next');</script>
HTML
cat > "$work/expected" <<'TEXT'
decode RangeError
legacy RangeError
btoa RangeError
short 9
blob RangeError
text RangeError
next
TEXT

# The memory is bounded, so that a fault of the program does not take the host's.
( ulimit -v 12000000; timeout 180 "$browser" --run --settle-ms=1000 "$work/test.html" ) > "$work/out" 2> "$work/err"
status=$?
if [ "$status" -eq 0 ] && cmp -s "$work/expected" "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "rc=$status"
diff "$work/expected" "$work/out"
head -n 3 "$work/err"
echo "$name: FAIL"
exit 1
