#!/bin/sh
# Verifies that <select> keyboard navigation skips options hidden via
# <optgroup hidden>, <optgroup style="display:none">, <option style="display:none">,
# and <option hidden>, in both closed drop-down selects and list boxes, and
# honors author display overrides on hidden attributes.
# Last line: browser-select-option-visibility-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-select-option-visibility-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-select-option-visibility-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-select-option-visibility.XXXXXX") || exit 1
fi

cat > "$work/closed.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s">
  <option id="o0">Alpha</option>
  <optgroup hidden><option id="o1">Bravo</option></optgroup>
  <optgroup style="display:none"><option id="o2">Charlie</option></optgroup>
  <option id="o3" style="display:none">Delta</option>
  <option id="o4" hidden>Echo</option>
  <option id="o5">Foxtrot</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
var trace = [];
var ups = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	ups++;
	if (ups === 4) {
		var ok = trace.join(',') === '5,0,5,0';
		console.log((ok ? 'PASS' : 'FAIL') + ' closed trace=' + trace.join(','));
	}
});
</script>
HTML

cat > "$work/listbox.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s" size="4">
  <option id="o0">Alpha</option>
  <optgroup hidden><option id="o1">Bravo</option></optgroup>
  <optgroup style="display:none"><option id="o2">Charlie</option></optgroup>
  <option id="o3" style="display:none">Delta</option>
  <option id="o4" hidden>Echo</option>
  <option id="o5">Foxtrot</option>
</select>
<script>
var s = document.getElementById('s');
s.selectedIndex = 0;
s.focus();
var trace = [];
var ups = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	ups++;
	if (ups === 4) {
		var ok = trace.join(',') === '5,0,5,0';
		console.log((ok ? 'PASS' : 'FAIL') + ' listbox trace=' + trace.join(','));
	}
});
</script>
HTML

cat > "$work/override.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s">
  <option id="o0">Alpha</option>
  <option id="o1" hidden style="display:block">Shown</option>
  <option id="o2">Omega</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
var trace = [];
var ups = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	ups++;
	if (ups === 2) {
		var ok = trace.join(',') === '1,2';
		console.log((ok ? 'PASS' : 'FAIL') + ' override trace=' + trace.join(','));
	}
});
</script>
HTML

cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s">
  <option id="o0">Alpha</option>
  <optgroup id="g"><option id="o1">Bravo</option></optgroup>
  <option id="o2">Charlie</option>
</select>
<script>
var s = document.getElementById('s');
g.hidden = true;
s.focus();
var trace = [];
var ups = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	ups++;
	if (ups === 1) {
		var ok = trace.join(',') === '2';
		console.log((ok ? 'PASS' : 'FAIL') + ' dynamic trace=' + trace.join(','));
	}
});
</script>
HTML

failed=0
run_case() {
	label=$1
	file=$2
	keys=$3
	out="$work/$label.out"
	timeout 60 "$browser" --run --width=400 --height=300 --settle-ms=300 --key="$keys" "$work/$file" > "$out" 2>&1
	line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
	if [ -z "$line" ]; then
		echo "FAIL $label: no output"
		failed=1
		return
	fi
	echo "$line"
	case "$line" in
		PASS\ *) ;;
		*) failed=1 ;;
	esac
}

run_case closed closed.html "ArrowDown,ArrowUp,End,Home"
run_case listbox listbox.html "ArrowDown,ArrowUp,End,Home"
run_case override override.html "ArrowDown,ArrowDown"
run_case dynamic dynamic.html "ArrowDown"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
