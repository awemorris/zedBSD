#!/bin/sh
# Verifies that focusing a <textarea> scrolls its caret line into view unless
# preventScroll is requested.
# Last line: browser-textarea-focus-reveal-caret-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-focus-reveal-caret-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-textarea-focus-reveal-caret-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-textarea-focus-reveal-caret.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<textarea id="t1" rows="2" cols="10">1
2
3
4
5
6
7
8
9
10
11
12
13
14
15
16
17
18
19
20
end</textarea>
<textarea id="t2" rows="2" cols="10">1
2
3
4
5
6
7
8
9
10
11
12
13
14
15
16
17
18
19
20
end</textarea>
<script>
t1.setSelectionRange(t1.value.length, t1.value.length);
t1.focus();
var s1 = Math.round(t1.scrollTop);
t2.setSelectionRange(t2.value.length, t2.value.length);
t2.focus({ preventScroll: true });
var s2 = Math.round(t2.scrollTop);
var ok = (s1 > 0 && s2 === 0);
console.log((ok ? 'PASS' : 'FAIL') + ' revealed=' + s1 + ' prevented=' + s2);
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
