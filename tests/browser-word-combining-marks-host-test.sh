#!/bin/sh
# Checks word-deletion (Ctrl+Backspace and Ctrl+Delete) over Combining
# Diacritical Marks for Symbols (U+20D0..U+20FF, UAX #29 Extend), such as
# keycap 1 (31 FE0F 20E3), while keeping arrows (U+2190) and punctuation
# (U+2014) as separate WORD_OTHER runs.
# Last line: browser-word-combining-marks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-word-combining-marks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-word-combining-marks}
name=browser-word-combining-marks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

run_case() {
	case_name=$1
	js_value=$2
	caret=$3
	key=$4
	want_val=$5
	want_pos=$6

	cat > "$work/$case_name.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>$case_name</title>
<input id="t" type="text">
<script>
var el = document.getElementById('t');
el.value = $js_value;
el.focus();
var pos = $caret;
if (pos < 0)
	pos = el.value.length;
el.setSelectionRange(pos, pos);
window.addEventListener('keydown', function () {
	setTimeout(function () {
		var hex = [];
		for (var i = 0; i < el.value.length; i++)
			hex.push(el.value.charCodeAt(i).toString(16));
		console.log('RESULT ' + hex.join(',') + '|' + el.selectionStart);
	}, 0);
});
</script>
HTML

	timeout 60 "$browser" --run --width=400 --height=200 --key="$key" "$work/$case_name.html" > "$work/$case_name.out" 2>&1
	got=$(grep -m1 '^RESULT ' "$work/$case_name.out" | sed 's/^RESULT //')
	want="$want_val|$want_pos"
	if [ "$got" = "$want" ]; then
		echo "PASS $case_name ($got)"
	else
		echo "FAIL $case_name: got '$got', want '$want'"
		failed=1
	fi
}

# "foo " -> 66,6f,6f,20 ; " bar" -> 20,62,61,72 ; "hi " -> 68,69,20 ; "foo" -> 66,6f,6f
# 1. Keycap sequence "1\uFE0F\u20E3" (U+0031 U+FE0F U+20E3): Ctrl+Backspace removes the whole keycap.
run_case "keycap-ctrl-backspace" '"foo 1\uFE0F\u20E3"' -1 "ctrl+Backspace" "66,6f,6f,20" "4"

# 2. Keycap sequence: Ctrl+Delete from index 0 removes the whole keycap, leaving " bar".
run_case "keycap-ctrl-delete" '"1\uFE0F\u20E3 bar"' 0 "ctrl+Delete" "20,62,61,72" "0"

# 3. Other U+20D0..U+20FF combining marks stay attached to their base character.
run_case "combining-circle-ctrl-backspace" '"hi a\u20DD"' -1 "ctrl+Backspace" "68,69,20" "3"
run_case "combining-harpoon-ctrl-delete" '"x\u20D0 bar"' 0 "ctrl+Delete" "20,62,61,72" "0"

# 4. Regression: arrow (U+2190) remains WORD_OTHER (separate word from preceding/following letters).
run_case "arrow-ctrl-backspace" '"foo\u2190"' -1 "ctrl+Backspace" "66,6f,6f" "3"
run_case "arrow-ctrl-delete" '"\u2190foo"' 0 "ctrl+Delete" "66,6f,6f" "0"

# 5. Regression: punctuation (U+2014 em dash) remains WORD_OTHER (separate from letters).
run_case "emdash-ctrl-backspace" '"foo\u2014"' -1 "ctrl+Backspace" "66,6f,6f" "3"
run_case "emdash-ctrl-delete" '"\u2014foo"' 0 "ctrl+Delete" "66,6f,6f" "0"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
