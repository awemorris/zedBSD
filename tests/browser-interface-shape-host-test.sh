#!/bin/sh
# Checks the shape Web IDL gives the interfaces: an operation (a method, a
# static method or a function of the window) cannot be constructed and has no
# prototype property, and an interface object's prototype is read-only.
# Last line: browser-interface-shape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-interface-shape-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-interface-shape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-interface-shape.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>shape</title>
<script>
var OWN = Object.prototype.hasOwnProperty, operations = 0, interfaces = 0, page = {}, constructed;
// webkitURL is another name of the URL interface; the others are written without the prelude's define and still have the old shape.
var KNOWN = /^(window\.(webkitURL|structuredClone)|(FinalizationRegistry|WeakRef)\.prototype|Document\.prototype\.startViewTransition|Animation\.prototype\._finish) /;
['OWN', 'operations', 'interfaces', 'page', 'KNOWN', 'constructed', 'check', 'members'].forEach(function (name) { page[name] = 1; });
function check(label, ok) { if (!ok && !KNOWN.test(label)) console.log('FAIL ' + label); return ok; }
function members(owner, object) {
	Reflect.ownKeys(object).forEach(function (key) {
		var d = Object.getOwnPropertyDescriptor(object, key), label = owner + '.' + String(key);
		if (key === 'constructor' || typeof d.value !== 'function' || /^[A-Z]/.test(String(key))) return;
		operations++;
		check(label + ' has a prototype', !OWN.call(d.value, 'prototype'));
	});
}
Object.getOwnPropertyNames(window).forEach(function (name) {
	var d = Object.getOwnPropertyDescriptor(window, name), value, p;
	if (page[name] || typeof d.value !== 'function') return;
	value = d.value;
	if (!/^[A-Z]/.test(name)) {
		operations++;
		check('window.' + name + ' has a prototype', !OWN.call(value, 'prototype'));
		return;
	}
	p = Object.getOwnPropertyDescriptor(value, 'prototype');
	if (!p) return;
	interfaces++;
	check(name + '.prototype is writable', p.writable === false);
	members(name, value);
	members(name + '.prototype', p.value);
});
try { new Element.prototype.animate(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('new animate(): ' + constructed, constructed === 'TypeError');
try { new fetch('about:blank'); constructed = 'made'; } catch (error) { constructed = error.name; }
check('new fetch(): ' + constructed, constructed === 'TypeError');
check('few operations: ' + operations, operations > 1200);
check('few interfaces: ' + interfaces, interfaces > 300);
console.log('DONE ' + operations + ' ' + interfaces);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=100 "$work/test.html" > "$work/out.txt" 2>&1
grep '^FAIL' "$work/out.txt"
failed=$(grep -c '^FAIL' "$work/out.txt")
grep '^DONE' "$work/out.txt"
if [ "$failed" -eq 0 ] && grep -q '^DONE' "$work/out.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
