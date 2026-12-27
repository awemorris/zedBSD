#!/bin/sh
# Verifies that <style> elements fire load events when their textContent is
# replaced, as well as when inserted and immediately removed without a layout
# flush (and when re-inserted).
# Last line: browser-style-text-and-detach-load-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-style-text-and-detach-load-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-style-text-and-detach-load-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-style-text-load.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><head>
<style id="st">body { color: black; }</style>
</head><body>
<script>
var nText = 0;
st.addEventListener('load', function() { nText++; });
st.textContent = 'body { color: red; }';
st.textContent = 'body { color: blue; }';

var nOnce = 0;
var s1 = document.createElement('style');
s1.textContent = '.a { color: green; }';
s1.addEventListener('load', function() { nOnce++; s1.remove(); });
document.head.appendChild(s1);
s1.remove();

var nTwice = 0;
var s2 = document.createElement('style');
s2.textContent = '.b { color: purple; }';
s2.addEventListener('load', function() { nTwice++; });
document.head.appendChild(s2);
s2.remove();
document.head.appendChild(s2);

setTimeout(function() {
  var ok = (nText === 4 && nOnce === 1 && nTwice === 2);
  console.log((ok ? 'PASS' : 'FAIL') + ' text=' + nText + ' once=' + nOnce + ' twice=' + nTwice);
}, 200);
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
