#!/bin/sh
# Verifies that Reflect.construct(R1.Event, ['click'], nt) where nt is from
# another realm R2 and nt.prototype is not an object falls back to R2's realm
# prototype rather than R1's Event.prototype (ECMA-262 GetPrototypeFromConstructor).
# Last line: browser-event-cross-realm-new-target-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-cross-realm-new-target-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-event-cross-realm-new-target-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-event-cross-realm-new-target.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<iframe id="f1"></iframe><iframe id="f2"></iframe>
<script>
var R1 = f1.contentWindow, R2 = f2.contentWindow;
var nt = R2.Function();
nt.prototype = null;
var ev = Reflect.construct(R1.Event, ['click'], nt);
var p = Object.getPrototypeOf(ev);
var nt2 = R2.Function();
var customProto = {};
nt2.prototype = customProto;
var ev2 = Reflect.construct(R1.Event, ['click'], nt2);
var p2 = Object.getPrototypeOf(ev2);
var ok = (p === R2.Object.prototype && p2 === customProto);
console.log((ok ? 'PASS' : 'FAIL') + ' fallback=' + (p === R2.Object.prototype) + ' custom=' + (p2 === customProto));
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
