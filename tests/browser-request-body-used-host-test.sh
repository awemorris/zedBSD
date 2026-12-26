#!/bin/sh
# Checks that constructing a Request from another Request with a body marks
# the source body used, rejects reused or locked bodies, leaves bodyless or
# failed-construction sources unused, transfers stream bodies, and keeps
# Request.prototype.clone() non-disturbing.
# Last line: browser-request-body-used-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-request-body-used-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-request-body-used.XXXXXX")}
name=browser-request-body-used-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Request bodyUsed</title>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

(async function () {
	// 1. Constructing a Request from a Request with a body consumes the source.
	var r1 = new Request('/a', { method: 'POST', body: 'abc' });
	var q1 = new Request(r1);
	check('consume-source', r1.bodyUsed === true && q1.bodyUsed === false, r1.bodyUsed + ',' + q1.bodyUsed);
	var errClone = null, errReuse = null, errOverride = null;
	try { r1.clone(); } catch (e) { errClone = e.name; }
	try { new Request(r1); } catch (e) { errReuse = e.name; }
	try { new Request(r1, { method: 'POST', body: 'z' }); } catch (e) { errOverride = e.name; }
	check('reject-used', errClone === 'TypeError' && errReuse === 'TypeError' && errOverride === null,
		[errClone, errReuse, errOverride].join());
	check('copied-body-text', (await q1.text()) === 'abc', 'wrong text');

	// 2. Unchanged control: bodyless Request does not become bodyUsed.
	var r2 = new Request('/b');
	var q2 = new Request(r2);
	check('bodyless-control', r2.bodyUsed === false && q2.bodyUsed === false, r2.bodyUsed + ',' + q2.bodyUsed);

	// 3. Overriding init.body still marks source bodyUsed, new Request unused.
	var r3 = new Request('/c', { method: 'POST', body: 'old' });
	var q3 = new Request(r3, { body: 'new' });
	check('override-body', r3.bodyUsed === true && q3.bodyUsed === false && (await q3.text()) === 'new',
		r3.bodyUsed + ',' + q3.bodyUsed);

	// 4. Failed construction must not mark source bodyUsed.
	var r4 = new Request('/d', { method: 'POST', body: 'keep' });
	var failErr = null;
	try { new Request(r4, { method: 'GET' }); } catch (e) { failErr = e.name; }
	check('failed-ctor-unused', failErr === 'TypeError' && r4.bodyUsed === false, failErr + ',' + r4.bodyUsed);
	var failErr2 = null;
	try { new Request(r4, { mode: 'navigate' }); } catch (e) { failErr2 = e.name; }
	check('failed-mode-unused', failErr2 === 'TypeError' && r4.bodyUsed === false && (await r4.text()) === 'keep',
		failErr2 + ',' + r4.bodyUsed);

	// 5. Locked body stream rejects with TypeError.
	var r5 = new Request('/e', { method: 'POST', body: 'locked' });
	var reader = r5.body.getReader();
	var lockErr = null;
	try { new Request(r5); } catch (e) { lockErr = e.name; }
	check('locked-reject', lockErr === 'TypeError', String(lockErr));
	reader.releaseLock();

	// 6. ReadableStream body transfers cleanly to the new Request.
	var rs = new ReadableStream({
		start: function (c) {
			c.enqueue(new TextEncoder().encode('from-stream'));
			c.close();
		}
	});
	var r6 = new Request('/f', { method: 'POST', body: rs, duplex: 'half' });
	var q6 = new Request(r6);
	var streamText = await q6.text();
	check('stream-transfer', r6.bodyUsed === true && streamText === 'from-stream', r6.bodyUsed + ':' + streamText);

	// 7. clone() leaves both requests unused and readable.
	var r7 = new Request('/g', { method: 'POST', body: 'cloneable' });
	var c7 = r7.clone();
	check('clone-unused', r7.bodyUsed === false && c7.bodyUsed === false, r7.bodyUsed + ',' + c7.bodyUsed);
	check('clone-both-read', (await r7.text()) === 'cloneable' && (await c7.text()) === 'cloneable', 'mismatch');

	// 8. Tampered Array.prototype/String.prototype/Promise does not break Request construction.
	var origSlice = String.prototype.slice;
	var origForEach = Array.prototype.forEach;
	String.prototype.slice = function () { throw new Error('tampered slice'); };
	Array.prototype.forEach = function () { throw new Error('tampered forEach'); };
	var r8 = new Request('/h', { method: 'POST', body: 'safe' });
	var q8 = new Request(r8);
	var ok8 = r8.bodyUsed === true && q8.bodyUsed === false;
	String.prototype.slice = origSlice;
	Array.prototype.forEach = origForEach;
	check('tamper-safe', ok8 && (await q8.text()) === 'safe', String(ok8));

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
})();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
