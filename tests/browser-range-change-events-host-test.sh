#!/bin/sh
# Checks range input change event dispatch when an input listener reverts the
# value, resets the form, changes type to text, removes the element,
# disables it, or takes the focus from it (keyboard stepping and pointer release).
# Last line: browser-range-change-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-range-change-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-range-change-events.XXXXXX")}
name=browser-range-change-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/key.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range key change</title>
<body>
<input id="k1" type="range" min="0" max="100" value="50">
<form id="f2"><input id="k2" type="range" min="0" max="100" value="50"></form>
<input id="k3" type="range" min="0" max="100" value="50">
<input id="k5" type="range" min="0" max="100" value="50">
<input id="k6" type="range" min="0" max="100" value="50">
<input id="k7" type="range" min="0" max="100" value="50">
<script>
var log = [];
var which = (location.hash || '#k1').slice(1);
var el = document.getElementById(which);

el.addEventListener('input', function () {
  log.push('input:' + el.value);
  if (which === 'k1') el.value = '50';
  else if (which === 'k2') document.getElementById('f2').reset();
  else if (which === 'k3') el.type = 'text';
  else if (which === 'k5') el.remove();
  else if (which === 'k6') el.disabled = true;
  else if (which === 'k7') el.blur();
});
el.addEventListener('change', function () {
  log.push('change:' + el.value);
});
window.addEventListener('keyup', function () {
  log.push('blur');
  el.blur();
  console.log('LOG=' + log.join(','));
});
el.focus();
</script>
</body>
HTML

cat > "$work/click.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range click type change</title>
<style>body { margin: 0; } #k4 { display: inline-block; width: 120px; height: 30px; margin: 0; }</style>
<body>
<input id="k4" type="range" min="0" max="100" value="50">
<script>
var log = [];
var k4 = document.getElementById('k4');
k4.addEventListener('input', function () {
  log.push('input');
  if (location.hash === '#out') k4.remove();
  else k4.type = 'text';
});
k4.addEventListener('change', function () {
  log.push('change');
});
window.addEventListener('mouseup', function () {
  log.push('blur');
  k4.blur();
  console.log('LOG=' + log.join(','));
});
if (location.hash === '#out') k4.focus();
</script>
</body>
HTML

check_key() {
	id=$1
	want=$2
	out=$(timeout 30 "$browser" --run --settle-ms=200 --key=ArrowRight "file://$work/key.html#$id" 2>&1) || {
		echo "$out"
		echo "$name: FAIL ($id run)"
		exit 1
	}
	got=$(printf '%s\n' "$out" | sed -n 's/^LOG=//p' | tail -n 1)
	if [ "$got" != "$want" ]; then
		echo "FAIL $id: got=$got want=$want"
		echo "$name: FAIL ($id)"
		exit 1
	fi
}

check_key k1 'input:51,change:50,blur'
check_key k2 'input:51,change:50,blur'
check_key k3 'input:51,change:51,blur'
check_key k5 'input:51,change:51,blur'
check_key k6 'input:51,change:51,blur'
check_key k7 'input:51,change:51,blur'

out=$(timeout 30 "$browser" --run --settle-ms=200 --click=95,15 "$work/click.html" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (k4 run)"
	exit 1
}
got=$(printf '%s\n' "$out" | sed -n 's/^LOG=//p' | tail -n 1)
if [ "$got" != 'input,blur' ]; then
	echo "FAIL k4: got=$got want=input,blur"
	echo "$name: FAIL (k4)"
	exit 1
fi

# A pressed slider that has the focus and is taken out by input commits its value once, as it leaves.
out=$(timeout 30 "$browser" --run --settle-ms=200 --click=95,15 "file://$work/click.html#out" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (out run)"
	exit 1
}
got=$(printf '%s\n' "$out" | sed -n 's/^LOG=//p' | tail -n 1)
if [ "$got" != 'input,change,blur' ]; then
	echo "FAIL out: got=$got want=input,change,blur"
	echo "$name: FAIL (out)"
	exit 1
fi

echo "$name: PASS"
