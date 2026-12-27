#!/bin/sh
# Verifies that --run supports multiple --click options and modifier prefixes
# (ctrl+, shift+, alt+, meta+), exercising multiple-select toggle and range
# selection in a list box.
# Last line: browser-cli-click-modifiers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cli-click-modifiers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cli-click-modifiers-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cli-click-modifiers.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style><body>
<select id="s" multiple size="4">
  <option>Zero</option>
  <option>One</option>
  <option>Two</option>
  <option>Three</option>
</select>
<script>
var trace = [];
s.addEventListener('change', function () {
	var sel = [];
	for (var i = 0; i < s.options.length; i++) {
		if (s.options[i].selected) sel.push(i);
	}
	trace.push(sel.join('+'));
	if (trace.length === 3) {
		var ok = (trace.join(',') === '0,0+2,2+3');
		console.log((ok ? 'PASS' : 'FAIL') + ' trace=' + trace.join(','));
	}
});
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=200 \
	--click=15,10 --click=ctrl+15,44 --click=shift+15,60 \
	"$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
