#!/bin/sh
# Verifies that subclassing Image and Option via ES6 class extends sets the
# constructed element's prototype to new.target.prototype (WebIDL section 3.7.2).
# Last line: browser-image-option-subclass-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-option-subclass-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-image-option-subclass-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-image-option-subclass.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<script>
class Y extends Image { kind() { return 'Y'; } }
class Z extends Option { kind() { return 'Z'; } }
var y = new Y(10, 20);
var z = new Z('lbl', 'val', true, true);
var ok = (Object.getPrototypeOf(y) === Y.prototype && y instanceof Y && y instanceof HTMLImageElement && y.kind() === 'Y' &&
          y.getAttribute('width') === '10' && y.getAttribute('height') === '20' &&
          Object.getPrototypeOf(z) === Z.prototype && z instanceof Z && z instanceof HTMLOptionElement && z.kind() === 'Z' &&
          z.value === 'val' && z.selected === true);
console.log((ok ? 'PASS' : 'FAIL') + ' img=' + (Object.getPrototypeOf(y) === Y.prototype) + ' opt=' + (Object.getPrototypeOf(z) === Z.prototype));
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
