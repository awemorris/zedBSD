#!/bin/sh
# Checks that FontFaceSet members (ready, status, size, load, check, setlike
# methods, and onloading/onloadingdone/onloadingerror) live on
# FontFaceSet.prototype with Web IDL descriptors (enumerable, configurable,
# TypeError on wrong receiver) rather than as own properties on document.fonts.
# Last line: browser-fontfaceset-prototype-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fontfaceset-prototype-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fontfaceset-prototype}
name=browser-fontfaceset-prototype-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/fontfaceset-prototype.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>FontFaceSet prototype</title>
<script>
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
	}
}

var proto = FontFaceSet.prototype;
var fonts = document.fonts;

/* 1. document.fonts must NOT have own properties or symbols. */
var ownNames = Object.getOwnPropertyNames(fonts);
var ownSyms = Object.getOwnPropertySymbols(fonts);
check('own-names-empty', ownNames.length === 0, 'got ' + JSON.stringify(ownNames));
check('own-symbols-empty', ownSyms.length === 0, 'got ' + ownSyms.length);
check('instanceof-FontFaceSet', fonts instanceof FontFaceSet, 'got false');

/* 2. Accessors on FontFaceSet.prototype: enumerable, configurable, TypeError on wrong this. */
var roAccessors = ['ready', 'status', 'size'];
for (var i = 0; i < roAccessors.length; i++) {
	var prop = roAccessors[i];
	var d = Object.getOwnPropertyDescriptor(proto, prop);
	check('proto-accessor-' + prop + '-exists', !!d && typeof d.get === 'function' && d.set === undefined, 'desc=' + JSON.stringify(d));
	check('proto-accessor-' + prop + '-attrs', !!d && d.enumerable === true && d.configurable === true, 'enum=' + (d && d.enumerable) + ', conf=' + (d && d.configurable));
	var threw = false;
	try { d.get.call({}); } catch (e) { threw = e instanceof TypeError; }
	check('proto-accessor-' + prop + '-wrong-this', threw, 'did not throw TypeError');
}

/* 3. Event handlers on FontFaceSet.prototype: getter & setter, enumerable, configurable, TypeError on wrong this. */
var handlers = ['onloading', 'onloadingdone', 'onloadingerror'];
for (var j = 0; j < handlers.length; j++) {
	var h = handlers[j];
	var hd = Object.getOwnPropertyDescriptor(proto, h);
	check('proto-handler-' + h + '-exists', !!hd && typeof hd.get === 'function' && typeof hd.set === 'function', 'desc=' + JSON.stringify(hd));
	check('proto-handler-' + h + '-attrs', !!hd && hd.enumerable === true && hd.configurable === true, 'enum=' + (hd && hd.enumerable) + ', conf=' + (hd && hd.configurable));
	var getThrew = false;
	try { hd.get.call({}); } catch (e) { getThrew = e instanceof TypeError; }
	check('proto-handler-' + h + '-get-wrong-this', getThrew, 'getter did not throw TypeError');
	var setThrew = false;
	try { hd.set.call({}, null); } catch (e) { setThrew = e instanceof TypeError; }
	check('proto-handler-' + h + '-set-wrong-this', setThrew, 'setter did not throw TypeError');
	var setEtThrew = false;
	try { hd.set.call(new EventTarget(), function () {}); } catch (e) { setEtThrew = e instanceof TypeError; }
	check('proto-handler-' + h + '-set-eventtarget-wrong-this', setEtThrew, 'setter on EventTarget did not throw TypeError');
}

/* 4. Sync methods on FontFaceSet.prototype: writable, enumerable, configurable, TypeError on wrong this. */
var syncMethods = ['check', 'add', 'delete', 'clear', 'has', 'forEach', 'values', 'keys', 'entries'];
for (var k = 0; k < syncMethods.length; k++) {
	var m = syncMethods[k];
	var md = Object.getOwnPropertyDescriptor(proto, m);
	check('proto-method-' + m + '-exists', !!md && typeof md.value === 'function', 'desc=' + JSON.stringify(md));
	check('proto-method-' + m + '-attrs', !!md && md.writable === true && md.enumerable === true && md.configurable === true, 'desc=' + JSON.stringify(md));
	var mThrew = false;
	try { md.value.call({}, '12px sans-serif'); } catch (e) { mThrew = e instanceof TypeError; }
	check('proto-method-' + m + '-wrong-this', mThrew, 'did not throw TypeError');
}

/* 5. Symbol.iterator on FontFaceSet.prototype equals values. */
var symDesc = Object.getOwnPropertyDescriptor(proto, Symbol.iterator);
check('proto-iterator-exists', !!symDesc && symDesc.value === proto.values && symDesc.enumerable === false && symDesc.configurable === true && symDesc.writable === true, 'desc=' + JSON.stringify(symDesc));

/* 6. load() on FontFaceSet.prototype: returns rejected Promise with TypeError on wrong this. */
var loadDesc = Object.getOwnPropertyDescriptor(proto, 'load');
check('proto-method-load-exists', !!loadDesc && typeof loadDesc.value === 'function', 'desc=' + JSON.stringify(loadDesc));
check('proto-method-load-attrs', !!loadDesc && loadDesc.writable === true && loadDesc.enumerable === true && loadDesc.configurable === true, 'desc=' + JSON.stringify(loadDesc));

/* 7. Regression: normal document.fonts behavior still works. */
check('fonts-status-string', fonts.status === 'loaded' || fonts.status === 'loading', 'status=' + fonts.status);
check('fonts-size-zero', fonts.size === 0, 'size=' + fonts.size);
check('fonts-check-works', typeof fonts.check('12px sans-serif') === 'boolean', 'check=' + typeof fonts.check('12px sans-serif'));
var fn = function () {};
fonts.onloading = fn;
check('fonts-onloading-roundtrip', fonts.onloading === fn, 'got ' + fonts.onloading);
fonts.onloading = null;
check('fonts-onloading-clear', fonts.onloading === null, 'got ' + fonts.onloading);

var face = new FontFace('TestFace', 'local("sans-serif")');
check('fonts-add-returns-self', fonts.add(face) === fonts, 'did not return fonts');
check('fonts-has-true', fonts.has(face) === true, 'has=false');
check('fonts-size-one', fonts.size === 1, 'size=' + fonts.size);
check('fonts-delete-true', fonts.delete(face) === true, 'delete=false');
check('fonts-size-back-zero', fonts.size === 0, 'size=' + fonts.size);

Promise.all([
	fonts.ready.then(function (v) { check('fonts-ready-resolves-self', v === fonts, 'v=' + v); }),
	(loadDesc && typeof loadDesc.value === 'function'
		? loadDesc.value.call({}, '12px sans-serif').then(
			function () { check('proto-method-load-wrong-this', false, 'resolved instead of rejecting'); },
			function (e) { check('proto-method-load-wrong-this', e instanceof TypeError, 'err=' + e); }
		)
		: Promise.resolve(check('proto-method-load-wrong-this', false, 'no proto.load')))
]);
</script>
HTML

timeout 60 "$browser" --run "$work/fontfaceset-prototype.html" > "$work/fontfaceset-prototype.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/fontfaceset-prototype.out" > "$work/fontfaceset-prototype.got" || true
cat "$work/fontfaceset-prototype.got"

if [ ! -s "$work/fontfaceset-prototype.got" ] || grep -q '^FAIL ' "$work/fontfaceset-prototype.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
