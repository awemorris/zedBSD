#!/bin/sh
# Verifies that <link rel="preload" as="style"> does not fire its load event
# before parser-blocking inline scripts attach a listener, in both synchronous
# --run and --run --async modes.
# Last line: browser-preload-load-after-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-preload-load-after-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-preload-load-after-script-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-preload-load-after-script.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><head>
<link id="l" rel="preload" as="style" href="data:text/css,body{color:red}">
</head><body>
<script>
var fired = 0;
var link = document.getElementById('l');
link.addEventListener('load', function() {
  fired++;
  link.remove();
});
setTimeout(function() {
  console.log((fired === 1 ? 'PASS' : 'FAIL') + ' fired=' + fired);
}, 200);
</script></body>
HTML

for mode in sync async; do
	out="$work/$mode.out"
	if [ "$mode" = async ]; then
		timeout 60 "$browser" --run --async --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	else
		timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	fi
	line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
	echo "$mode: $line"
	case "$line" in
		PASS\ *) ;;
		*) echo "$name: FAIL ($mode)"; exit 1 ;;
	esac
done
echo "$name: PASS"
exit 0
