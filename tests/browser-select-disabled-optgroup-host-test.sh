#!/bin/sh
# Verifies that an HTML <option> child of a disabled <optgroup> is effectively
# disabled per HTML Standard section 4.10.10: it matches :disabled, cannot be
# chosen by clicking in a list box, and is skipped by keyboard navigation
# (ArrowDown, ArrowUp, Home, End, type-ahead, and Shift range selection).
# Last line: browser-select-disabled-optgroup-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-select-disabled-optgroup-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-select-disabled-optgroup-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-select-disabled-optgroup.XXXXXX") || exit 1
fi

cat > "$work/click.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s" size="4">
  <optgroup id="g" label="G" disabled>
    <option id="o0">Alpha</option>
    <option id="o1">Bravo</option>
  </optgroup>
  <option id="o2">Charlie</option>
</select>
<script>
var s = document.getElementById('s');
var changes = 0;
s.addEventListener('change', function () { changes++; });
s.addEventListener('focus', function () {
	setTimeout(function () {
		var ok = o0.matches(':disabled') && o1.matches(':disabled') && !o2.matches(':disabled') &&
			g.matches(':disabled') && s.selectedIndex === -1 && changes === 0;
		console.log((ok ? 'PASS' : 'FAIL') + ' click-disabled idx=' + s.selectedIndex + ' changes=' + changes);
	}, 0);
});
</script>
HTML

cat > "$work/click_enabled.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s" size="4">
  <optgroup id="g" label="G" disabled>
    <option id="o0">Alpha</option>
    <option id="o1">Bravo</option>
  </optgroup>
  <option id="o2">Charlie</option>
</select>
<script>
var s = document.getElementById('s');
var changes = 0;
s.addEventListener('change', function () { changes++; });
document.addEventListener('click', function () {
	var ok = s.selectedIndex === 2 && changes === 1;
	console.log((ok ? 'PASS' : 'FAIL') + ' click-enabled idx=' + s.selectedIndex + ' changes=' + changes);
});
</script>
HTML

cat > "$work/keys_listbox.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s" size="5">
  <option id="o0">Alpha</option>
  <optgroup label="G" disabled>
    <option id="o1">Bravo</option>
    <option id="o2">Charlie</option>
  </optgroup>
  <option id="o3">Delta</option>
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
		var ok = trace.join(',') === '3,0,3,0';
		console.log((ok ? 'PASS' : 'FAIL') + ' keys-listbox trace=' + trace.join(','));
	}
});
</script>
HTML

cat > "$work/keys_shift.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s" multiple size="5">
  <option id="o0" selected>Alpha</option>
  <optgroup label="G" disabled>
    <option id="o1">Bravo</option>
    <option id="o2">Charlie</option>
  </optgroup>
  <option id="o3">Delta</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
document.addEventListener('keyup', function () {
	var sel = [];
	for (var i = 0; i < s.options.length; i++) {
		if (s.options[i].selected) sel.push(i);
	}
	var ok = sel.join(',') === '0,3';
	console.log((ok ? 'PASS' : 'FAIL') + ' keys-shift sel=' + sel.join(','));
});
</script>
HTML

cat > "$work/keys_closed.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<select id="s">
  <option id="o0">Alpha</option>
  <optgroup label="G" disabled>
    <option id="o1">Bravo</option>
  </optgroup>
  <option id="o2">Charlie</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
var trace = [];
var ups = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	ups++;
	if (ups === 3) {
		var ok = trace.join(',') === '2,0' && s.selectedIndex === 0;
		console.log((ok ? 'PASS' : 'FAIL') + ' keys-closed trace=' + trace.join(',') + ' idx=' + s.selectedIndex);
	}
});
</script>
HTML

failed=0
run_case() {
	label=$1
	shift
	out="$work/$label.out"
	timeout 60 "$browser" --run --width=400 --height=300 --settle-ms=300 "$@" > "$out" 2>&1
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

run_case click --click=10,42 "$work/click.html"
run_case click_enabled --click=10,58 "$work/click_enabled.html"
run_case keys_listbox --key=ArrowDown,ArrowUp,End,Home "$work/keys_listbox.html"
run_case keys_shift --key=shift+ArrowDown "$work/keys_shift.html"
run_case keys_closed --key=b,ArrowDown,Home "$work/keys_closed.html"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
