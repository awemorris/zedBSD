#!/bin/sh
# Checks ArrowUp and ArrowDown on <input type="number">: stepping via the same
# rules as stepUp/stepDown (min, max, step, step="any", empty value), disabled,
# readonly, canceled keydown, and firing input followed by change only when the
# value changes.
# Last line: browser-input-number-arrow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-input-number-arrow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-input-number-arrow}
name=browser-input-number-arrow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

run_case() {
	case_name=$1
	attrs=$2
	key=$3
	cancel=$4
	want_val=$5
	want_ev=$6

	cat > "$work/$case_name.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>$case_name</title>
<input id="n" $attrs>
<script>
var el = document.getElementById('n');
var events = [];
if ($cancel) {
	el.addEventListener('keydown', function (e) { e.preventDefault(); });
}
el.addEventListener('input', function () { events.push('input:' + el.value); });
el.addEventListener('change', function () { events.push('change:' + el.value); });
el.focus();
window.addEventListener('keydown', function () {
	setTimeout(function () {
		console.log('RESULT ' + el.value + '|' + events.join(','));
	}, 0);
});
</script>
HTML

	timeout 60 "$browser" --run --width=400 --height=200 --key="$key" "$work/$case_name.html" > "$work/$case_name.out" 2>&1
	got=$(grep -m1 '^RESULT ' "$work/$case_name.out" | sed 's/^RESULT //')
	want="$want_val|$want_ev"
	if [ "$got" = "$want" ]; then
		echo "PASS $case_name ($got)"
	else
		echo "FAIL $case_name: got '$got', want '$want'"
		failed=1
	fi
}

# 1. Basic up and down.
run_case "basic-up" 'type="number" value="5"' "ArrowUp" 0 "6" "input:6,change:6"
run_case "basic-down" 'type="number" value="5"' "ArrowDown" 0 "4" "input:4,change:4"

# 2. min, max, step, off-step, and at-bound (no events when unchanged).
run_case "step-up" 'type="number" min="0" max="10" step="2" value="8"' "ArrowUp" 0 "10" "input:10,change:10"
run_case "at-max" 'type="number" min="0" max="10" step="2" value="10"' "ArrowUp" 0 "10" ""
run_case "at-min" 'type="number" min="0" max="10" step="2" value="0"' "ArrowDown" 0 "0" ""
run_case "off-step-up" 'type="number" min="1" step="3" value="2"' "ArrowUp" 0 "4" "input:4,change:4"

# 3. step="any" does not step and fires no events.
run_case "step-any" 'type="number" step="any" value="5"' "ArrowUp" 0 "5" ""

# 4. Empty value starts from 0 (or min if higher).
run_case "empty-up" 'type="number"' "ArrowUp" 0 "1" "input:1,change:1"
run_case "empty-down" 'type="number"' "ArrowDown" 0 "-1" "input:-1,change:-1"
run_case "empty-min-up" 'type="number" min="5"' "ArrowUp" 0 "5" "input:5,change:5"

# 5. Disabled and readonly do not change value or fire events.
run_case "disabled-up" 'type="number" disabled value="5"' "ArrowUp" 0 "5" ""
run_case "readonly-up" 'type="number" readonly value="5"' "ArrowUp" 0 "5" ""

# 6. Canceled keydown does not change value or fire events.
run_case "canceled-up" 'type="number" value="5"' "ArrowUp" 1 "5" ""

# 7. Regression: text input is not stepped by ArrowUp.
run_case "text-regression" 'type="text" value="5"' "ArrowUp" 0 "5" ""

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
