#!/bin/sh
# Checks DataTransferItemList.add(File): kind 'file', lowercased type,
# duplicate file MIME types allowed, DataTransfer.files and types ('Files'),
# and negative guards (non-File 1-arg TypeError, duplicate string type
# NotSupportedError, clearData preserves files, getAsFile/getAsString separation).
# Last line: browser-data-transfer-add-file-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-data-transfer-add-file-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-data-transfer-add-file-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-data-transfer-add-file.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>DataTransferItemList.add(File)</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}

var dt = new DataTransfer();
var f1 = new File(['abc'], 'a.txt', { type: 'Text/Plain' });
var f2 = new File(['def'], 'b.txt', { type: 'text/plain' });
var it1 = dt.items.add(f1);
var it2 = dt.items.add(f2);
check('items-len', String(dt.items.length), '2');
check('files-len', String(dt.files.length), '2');
check('item1-kind', it1.kind, 'file');
check('item1-type', it1.type, 'text/plain');
check('item1-getAsFile', String(it1.getAsFile() === f1), 'true');
check('item2-kind', it2.kind, 'file');
check('item2-type', it2.type, 'text/plain');
check('item2-getAsFile', String(it2.getAsFile() === f2), 'true');
check('files-0', String(dt.files[0] === f1), 'true');
check('files-1', String(dt.files[1] === f2), 'true');
check('types-has-Files', Array.prototype.join.call(dt.types, ','), 'Files');

/* Negative guard 1: 1 non-File argument throws TypeError. */
var neg1Str = 'none', neg1Obj = 'none';
try { dt.items.add('only-one'); } catch (e) { neg1Str = e.name; }
try { dt.items.add({}); } catch (e) { neg1Obj = e.name; }
check('neg1-one-string-typeerror', neg1Str, 'TypeError');
check('neg1-one-obj-typeerror', neg1Obj, 'TypeError');

/* Negative guard 2: duplicate string type throws NotSupportedError even when file of same type exists. */
var s1 = dt.items.add('hello', 'text/plain');
check('str-alongside-file', s1.kind + ':' + s1.type, 'string:text/plain');
var neg2Dup = 'none';
try { dt.items.add('world', 'text/plain'); } catch (e) { neg2Dup = e.name; }
check('neg2-dup-string-notsupported', neg2Dup, 'NotSupportedError');

/* Negative guard 3: clearData clears strings only; getAsFile on string returns null; getAsString on file does not fire. */
check('neg3-str-getAsFile-null', String(s1.getAsFile()), 'null');
var fileStrCalled = false;
it1.getAsString(function () { fileStrCalled = true; });
dt.clearData();
check('neg3-clearData-keeps-files', String(dt.files.length), '2');
check('neg3-clearData-removes-str', String(dt.items.length), '2');

setTimeout(function () {
	check('neg3-file-getAsString-noop', String(fileStrCalled), 'false');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 50);
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
