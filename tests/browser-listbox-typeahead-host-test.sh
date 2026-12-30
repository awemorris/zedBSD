#!/bin/sh
# Checks that typing at a list box (a select shown as rows) takes its selection
# to the option whose label begins with the text typed, as at a closed select.
# Last line: browser-listbox-typeahead-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-listbox-typeahead-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-listbox-typeahead}
name=browser-listbox-typeahead-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The selection after each key, and a star for each change; Cat cannot be chosen.
for kind in one many; do
	attributes='size=4'
	[ "$kind" = many ] && attributes='size=4 multiple'
	cat > "$work/$kind.html" <<HTML
<!doctype html><body style="height:3000px">
<select id=s $attributes><option>Apple<option>Banana<option>Blue<option disabled>Cat<option>Cherry<option>Date<option>New Jersey<option>New York</select>
<script>
var said = '';
s.focus();
s.addEventListener('change', function () { said += '*'; });
addEventListener('keyup', function (e) {
	said += (e.key == ' ' ? '_' : e.key) + ':' + [...s.selectedOptions].map(function (o) { return o.text; }).join('+') + ' ';
	console.log('AT ' + said + scrollY);
});
</script>
HTML
done
failed=0

# Types keys at a list box, one after another at once, and compares what it said.
check() {
	got=$(timeout 60 "$browser" --run --settle-ms=100 --width=480 --height=360 --key="$3" "$work/$2.html" 2>&1 | sed -n 's/.*AT //p' | tail -1)
	if [ "$got" = "$4" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: $got, not $4"
		failed=1
	fi
}
check first one d '*d:Date 0'
check cycle one b,b,b '*b:Banana *b:Blue *b:Banana 0'
check word one n,e,w,Space,y '*n:New Jersey e:New Jersey w:New Jersey _:New Jersey *y:New York 0'
check disabled one c '*c:Cherry 0'
check none one z 'z: 0'
check space one Space '_: 0'
check shift one shift+B '*B:Banana 0'
check arrow one b,ArrowDown '*b:Banana *ArrowDown:Blue 0'
check many many ArrowDown,shift+ArrowDown,d '*ArrowDown:Apple *ArrowDown:Apple+Banana *d:Date 0'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
