#!/bin/sh
# Checks the shape Web IDL gives the interfaces: an operation (a method, a
# static method or a function of the window) cannot be constructed and has no
# prototype property, an interface object's prototype is read-only, an
# interface object inherits from the interface it extends as its prototype does,
# and the members of Location are the location object's own.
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
// webkitURL is another name of the URL interface; the other is a name of the prelude's own, which still has the old shape.
var KNOWN = /^(window\.webkitURL|Animation\.prototype\._finish) /;
['OWN', 'operations', 'interfaces', 'page', 'KNOWN', 'constructed', 'kept', 'weak', 'check', 'members'].forEach(function (name) { page[name] = 1; });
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
check('webkitURL constructs', webkitURL === URL && new webkitURL('https://host.test/').host === 'host.test');
// A function's length is the number of its required arguments.
check('StaticRange.length', StaticRange.length === 1);
check('FontFaceSet load and check length', FontFaceSet.prototype.load.length === 1 && FontFaceSet.prototype.check.length === 1);
check('DataTransferItemList add length', DataTransferItemList.prototype.add.length === 1);
// A WeakRef shows no property of its own, and only a WeakRef has a target.
var kept = {}, weak = new WeakRef(kept);
check('WeakRef keeps no property', Reflect.ownKeys(weak).length === 0 && weak.deref() === kept);
try { WeakRef.prototype.deref.call({}); constructed = 'made'; } catch (error) { constructed = error.name; }
check('deref of no WeakRef: ' + constructed, constructed === 'TypeError');
// An interface and the one it extends (null: none).
[['Clipboard', 'EventTarget'], ['StaticRange', 'AbstractRange'], ['LargestContentfulPaint', 'PerformanceEntry'],
 ['CSSStyleSheet', 'StyleSheet'], ['CSSPositionTryDescriptors', 'CSSStyleDeclaration'], ['PerformanceObserver', null],
 ['ViewTransitionTypeSet', null]].forEach(function (pair) {
	var own = window[pair[0]], parent = pair[1] === null ? null : window[pair[1]];
	check(pair[0] + ' inherits', Object.getPrototypeOf(own) === (parent === null ? Function.prototype : parent));
	check(pair[0] + '.prototype inherits', Object.getPrototypeOf(own.prototype) === (parent === null ? Object.prototype : parent.prototype));
});
// NodeFilter, a callback interface with constants, is a function that cannot be called and has no prototype.
check('NodeFilter', typeof NodeFilter === 'function' && NodeFilter.name === 'NodeFilter' && NodeFilter.length === 0 && !OWN.call(NodeFilter, 'prototype') && NodeFilter.SHOW_ELEMENT === 1 && NodeFilter.FILTER_SKIP === 3);
try { NodeFilter(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('NodeFilter(): ' + constructed, constructed === 'TypeError');
// Location's members are the location object's own and cannot be redefined; its prototype has none.
var places = ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'assign', 'replace', 'reload', 'toString'];
places.forEach(function (name) {
	var d = Object.getOwnPropertyDescriptor(location, name);
	check('location.' + name + ' is own', !!d && d.enumerable && !d.configurable && (d.value === undefined ? typeof d.get === 'function' : !d.writable) && !OWN.call(Location.prototype, name));
});
check('location.href has a setter', typeof Object.getOwnPropertyDescriptor(location, 'href').set === 'function' && Object.getOwnPropertyDescriptor(location, 'origin').set === undefined);
var own = Object.getOwnPropertyDescriptor(location, 'valueOf');
check('location.valueOf', !!own && own.value === Object.prototype.valueOf && !own.enumerable && !own.writable && !own.configurable);
own = Object.getOwnPropertyDescriptor(location, Symbol.toPrimitive);
check('location toPrimitive', !!own && own.value === undefined && !own.configurable);
check('location as text', String(location) === location.href && location + '' === location.href && document.location === location);
try { Object.defineProperty(location, 'href', { value: 'x' }); constructed = 'made'; } catch (error) { constructed = error.name; }
check('location.href redefined: ' + constructed, constructed === 'TypeError');
location.hash = 'probe';
check('location.hash is set', location.hash === '#probe' && location.href.slice(-6) === '#probe');
var frame = document.documentElement.appendChild(document.createElement('iframe'));
check('a frame\'s location', OWN.call(frame.contentWindow.location, 'href') && !OWN.call(frame.contentWindow.Location.prototype, 'href'));
var heard = 0;
navigator.clipboard.addEventListener('probe', function () { heard++; });
navigator.clipboard.dispatchEvent(new Event('probe'));
check('the clipboard takes listeners', heard === 1 && navigator.clipboard instanceof Clipboard);
var types = document.startViewTransition({ types: ['one'] }).types, seen = [];
check('types.add returns the set', types.add('two') === types);
types.forEach(function (value, key, set) { seen.push(value + key + (set === types)); });
check('types holds its strings: ' + seen + ' ' + Array.from(types), types.size === 2 && types.has('one') && String(Array.from(types)) === 'one,two' && String(seen) === 'oneonetrue,twotwotrue');
check('types.delete', types.delete('one') === true && types.delete('one') === false && String(Array.from(types.keys())) === 'two');
try { types.add(); constructed = 'made'; } catch (error) { constructed = error.name; }
check('types.add without a string: ' + constructed, constructed === 'TypeError');
try { PerformanceObserver.prototype.observe.call({}, { type: 'mark' }); constructed = 'made'; } catch (error) { constructed = error.name; }
check('observe of no observer: ' + constructed, constructed === 'TypeError');
try { new PerformanceObserver(1); constructed = 'made'; } catch (error) { constructed = error.name; }
check('observer of no function: ' + constructed, constructed === 'TypeError');
var delivered = [], observer = new PerformanceObserver(function (list, given) {
	delivered.push(list.getEntries().map(function (e) { return e.name; }).join() + (given === observer) + (this === observer));
});
observer.observe({ type: 'mark' });
performance.mark('first');
var quiet = new PerformanceObserver(function () { delivered.push('disconnected'); });
quiet.observe({ entryTypes: ['mark'] });
performance.mark('second');
check('takeRecords', quiet.takeRecords().map(function (e) { return e.name; }).join() === 'second');
quiet.disconnect();
check('supportedEntryTypes', PerformanceObserver.supportedEntryTypes.indexOf('mark') >= 0);
check('few operations: ' + operations, operations > 1200);
check('few interfaces: ' + interfaces, interfaces > 300);
setTimeout(function () {
	check('observer delivery: ' + delivered.join(';'), delivered.join(';') === 'first,secondtruetrue');
	console.log('DONE ' + operations + ' ' + interfaces);
}, 30);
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
