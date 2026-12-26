#!/bin/sh
# Verifies that Shift+Arrow/Home/End/PageUp/PageDown on a focused closed
# <select> do not scroll the page and do not move the selection, while keydown
# handlers, preventDefault, unshifted keys, multiple/size>=2 list boxes, and
# Shift+keys outside <select> keep their existing behavior.
# Last line: browser-select-shift-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-select-shift-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-select-shift-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-select-shift-keys.XXXXXX") || exit 1
fi

cat > "$work/closed_shift.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { height: 3000px; margin: 0; }</style>
<body>
<select id="s">
  <option>zero</option>
  <option>one</option>
  <option>two</option>
  <option>three</option>
  <option>four</option>
</select>
<script>
var s = document.getElementById('s');
s.selectedIndex = 2;
s.focus();
var keys = [];
var maxScroll = 0;
var idxChanged = false;
s.addEventListener('keydown', function (e) {
	keys.push((e.shiftKey ? 'S+' : '') + e.key);
});
document.addEventListener('keyup', function () {
	if (window.scrollY > maxScroll) maxScroll = window.scrollY;
	if (s.selectedIndex !== 2) idxChanged = true;
	if (keys.length === 8) {
		var ok = (maxScroll === 0 && !idxChanged && keys.length === 8);
		console.log((ok ? 'PASS' : 'FAIL') + ' closed-shift scrollY=' + maxScroll + ' idx=' + s.selectedIndex + ' kd=' + keys.join(','));
	}
});
</script>
</body>
HTML

cat > "$work/closed_noshift.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { height: 3000px; margin: 0; }</style>
<body>
<select id="s">
  <option>zero</option>
  <option>one</option>
  <option>two</option>
  <option>three</option>
  <option>four</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
var trace = [];
var up = 0;
s.addEventListener('change', function () { trace.push(s.selectedIndex); });
document.addEventListener('keyup', function () {
	up++;
	if (up === 3) {
		var ok = (window.scrollY === 0 && s.selectedIndex === 0 && trace.join(',') === '1,4,0');
		console.log((ok ? 'PASS' : 'FAIL') + ' closed-noshift scrollY=' + window.scrollY + ' idx=' + s.selectedIndex + ' trace=' + trace.join(','));
	}
});
</script>
</body>
HTML

cat > "$work/prevent_default.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { height: 3000px; margin: 0; }</style>
<body>
<select id="s">
  <option>zero</option>
  <option>one</option>
  <option>two</option>
</select>
<script>
var s = document.getElementById('s');
s.focus();
var count = 0;
s.addEventListener('keydown', function (e) {
	count++;
	e.preventDefault();
});
document.addEventListener('keyup', function () {
	if (count === 2) {
		var ok = (window.scrollY === 0 && s.selectedIndex === 0 && count === 2);
		console.log((ok ? 'PASS' : 'FAIL') + ' prevent-default scrollY=' + window.scrollY + ' idx=' + s.selectedIndex + ' count=' + count);
	}
});
</script>
</body>
HTML

cat > "$work/listbox.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { height: 3000px; margin: 0; }</style>
<body>
<select id="m" multiple size="4">
  <option selected>a</option>
  <option>b</option>
  <option>c</option>
  <option>d</option>
</select>
<script>
var m = document.getElementById('m');
m.focus();
document.addEventListener('keyup', function () {
	var sel = [];
	for (var i = 0; i < m.options.length; i++) {
		if (m.options[i].selected) sel.push(i);
	}
	var ok = (window.scrollY === 0 && sel.join(',') === '0,1');
	console.log((ok ? 'PASS' : 'FAIL') + ' multiple-listbox scrollY=' + window.scrollY + ' sel=' + sel.join(','));
});
</script>
</body>
HTML

cat > "$work/outside.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { height: 3000px; margin: 0; }</style>
<body>
<div id="d" tabindex="0">outside</div>
<script>
document.getElementById('d').focus();
document.addEventListener('keyup', function () {
	var ok = (window.scrollY > 0);
	console.log((ok ? 'PASS' : 'FAIL') + ' outside-shift-scroll scrollY=' + window.scrollY);
});
</script>
</body>
HTML

failed=0
run_case() {
	mode=$1
	tflag=$2
	file=$3
	keys=$4
	out="$work/${mode}_${file%.html}.out"
	if [ -n "$tflag" ]; then
		timeout 60 "$browser" "$tflag" --run --width=800 --height=600 --settle-ms=500 --key="$keys" "$work/$file" > "$out" 2>&1
	else
		timeout 60 "$browser" --run --width=800 --height=600 --settle-ms=500 --key="$keys" "$work/$file" > "$out" 2>&1
	fi
	line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
	if [ -z "$line" ]; then
		echo "[$mode] FAIL $file: no output"
		failed=1
		return
	fi
	echo "[$mode] $line"
	case "$line" in
		PASS\ *) ;;
		*) failed=1 ;;
	esac
}

for mode in single threads; do
	tflag=""
	[ "$mode" = "threads" ] && tflag="--threads"
	run_case "$mode" "$tflag" closed_shift.html "shift+ArrowDown,shift+ArrowRight,shift+PageDown,shift+End,shift+Home,shift+ArrowUp,shift+ArrowLeft,shift+PageUp"
	run_case "$mode" "$tflag" closed_noshift.html "ArrowDown,End,Home"
	run_case "$mode" "$tflag" prevent_default.html "ArrowDown,shift+PageDown"
	run_case "$mode" "$tflag" listbox.html "shift+ArrowDown"
	run_case "$mode" "$tflag" outside.html "shift+PageDown"
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
