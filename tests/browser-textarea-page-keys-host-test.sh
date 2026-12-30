#!/bin/sh
# Checks that Page Up and Down in a textarea move its caret and its text by
# the lines it shows, and in a field scroll the page.
# Last line: browser-textarea-page-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-page-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-textarea-page-keys}
name=browser-textarea-page-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Presses keys in a control of a style, from a line and a column, and compares each key's selection and scroll (a line is five units).
check() {
	cat > "$work/$1.html" <<HTML
<!doctype html><body style="height:3000px;margin:0"><$2 id=t style="position:fixed;left:0;top:0;border:0;padding:0;width:200px;font:16px/20px monospace;$3"></$2>
<script>
var text = '', said = '';
for (var i = 0; i < 60; i++)
	text += 'ab' + (i < 10 ? '0' : '') + i + '\n';
t.value = t.localName == 'input' ? 'abcdef' : text;
t.focus();
t.selectionStart = t.selectionEnd = $4;
t.scrollTop = 0;
addEventListener('keyup', function () {
	said += t.selectionStart + '-' + t.selectionEnd + '@' + t.scrollTop + (scrollY ? 'page' : '') + ' ';
	console.log('AT ' + said);
});
</script>
HTML
	got=$(timeout 60 "$browser" --run --settle-ms=100 --width=480 --height=600 --key="$5" "$work/$1.html" 2>&1 | sed -n 's/.*AT //p' | tail -1)
	if [ "$got" = "$6 " ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: $got, not $6"
		failed=1
	fi
}
check small textarea 'height:80px' 2 PageDown,PageDown,PageUp '17-17@60 32-32@120 17-17@60'
check middle textarea 'height:140px' 2 PageDown,PageDown,PageUp '32-32@120 62-62@240 32-32@120'
check large textarea 'height:360px' 2 PageDown,PageDown,PageUp '77-77@300 152-152@600 77-77@300'
check zoomed textarea 'height:200px;zoom:2' 2 PageDown,PageDown,PageUp '42-42@160 82-82@320 42-42@160'
check selects textarea 'height:80px' 2 shift+PageDown,PageDown '2-17@60 32-32@120'
check field input '' 2 PageDown '2-2@0page'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
