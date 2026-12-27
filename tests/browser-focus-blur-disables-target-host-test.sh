#!/bin/sh
# Verifies that when a blur or focusout listener disables or removes the target
# element (or removes its containing iframe), focus does not move to that
# target (HTML Standard section 6.6.3 focus update steps).
# Last line: browser-focus-blur-disables-target-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-focus-blur-disables-target-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-focus-blur-disables-target-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-focus-blur-disables-target.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<input id="a" type="text"><input id="b" type="text">
<input id="c" type="text"><input id="d" type="text">
<input id="e" type="text"><iframe id="f" srcdoc="<input id='fi'>"></iframe>
<script>
var ok = true;
// 1. blur disables target
a.focus();
var foRel1 = 'unset';
a.addEventListener('blur', function () { b.disabled = true; });
a.addEventListener('focusout', function (ev) { foRel1 = ev.relatedTarget ? ev.relatedTarget.id : 'null'; });
b.focus();
var id1 = document.activeElement ? document.activeElement.id : 'null';
if (id1 !== '' || foRel1 !== 'null') ok = false;

// 2. focusout disables target
c.focus();
c.addEventListener('focusout', function () { d.disabled = true; });
d.focus();
var id2 = document.activeElement ? document.activeElement.id : 'null';
if (id2 !== '') ok = false;

// 3. blur removes target's iframe
setTimeout(function () {
	var fi = f.contentDocument.getElementById('fi');
	e.focus();
	e.addEventListener('blur', function () { f.remove(); });
	fi.focus();
	var id3 = document.activeElement ? document.activeElement.id : 'null';
	if (id3 !== '') ok = false;
	console.log((ok ? 'PASS' : 'FAIL') + ' id1=' + id1 + ' fo1=' + foRel1 + ' id2=' + id2 + ' id3=' + id3);
}, 50);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
