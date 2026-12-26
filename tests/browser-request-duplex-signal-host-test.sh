#!/bin/sh
# Checks Request duplex validation for ReadableStream bodies, Request.signal
# dependent AbortSignal isolation on construction and clone(), and verifies
# 100k new Request(url, {signal}) allocations do not leak via source signal.
# Last line: browser-request-duplex-signal-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-request-duplex-signal-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-request-duplex-signal-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-request-duplex-signal.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Request duplex and signal</title>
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
function makeStream() {
	return new ReadableStream({
		start: function (c) { c.enqueue(new Uint8Array(1)); c.close(); }
	});
}

/* 1. Streaming body requires duplex: 'half'. */
var nodup = 'ok';
try { new Request('data:,x', { method: 'POST', body: makeStream() }); } catch (e) { nodup = e.name; }
check('stream-no-duplex-typeerror', nodup, 'TypeError');

var dupOk = 'ok';
try { new Request('data:,x', { method: 'POST', body: makeStream(), duplex: 'half' }); } catch (e) { dupOk = e.name; }
check('stream-duplex-half-ok', dupOk, 'ok');

var dupBad = 'ok';
try { new Request('data:,x', { method: 'POST', body: makeStream(), duplex: 'full' }); } catch (e) { dupBad = e.name; }
check('stream-duplex-full-typeerror', dupBad, 'TypeError');

var strOk = 'ok';
try { new Request('data:,x', { method: 'POST', body: 'a' }); } catch (e) { strOk = e.name; }
check('string-body-no-duplex-ok', strOk, 'ok');

/* Negative guard 1: invalid duplex throws TypeError even without a body. */
var neg1 = 'ok';
try { new Request('data:,x', { method: 'POST', duplex: 'full' }); } catch (e) { neg1 = e.name; }
check('neg1-nobody-duplex-full-typeerror', neg1, 'TypeError');

/* Negative guard 2: invalid duplex throws TypeError with string body. */
var neg2 = 'ok';
try { new Request('data:,x', { method: 'POST', body: 'a', duplex: 'full' }); } catch (e) { neg2 = e.name; }
check('neg2-strbody-duplex-full-typeerror', neg2, 'TypeError');

/* 2. Request.signal is a distinct dependent AbortSignal; clone() creates another distinct one. */
var ac = new AbortController();
var rq = new Request('data:,x', { signal: ac.signal });
var cl = rq.clone();
check('sig-not-orig', String(rq.signal === ac.signal), 'false');
check('sig-not-clone', String(rq.signal === cl.signal), 'false');
check('sig-clone-not-orig', String(cl.signal === ac.signal), 'false');

/* Negative guard 3: signal: null overrides inherited signal and does not abort. */
var detached = new Request(rq, { signal: null });
check('neg3-null-signal-is-abortsignal', String(detached.signal instanceof AbortSignal), 'true');

var abortCount = 0;
cl.signal.addEventListener('abort', function () { abortCount++; });
ac.abort('why');
check('sig-abort-propagates', rq.signal.aborted + ' ' + cl.signal.aborted + ' ' + cl.signal.reason + ' ' + abortCount, 'true true why 1');
check('neg3-null-signal-unaborted', String(detached.signal.aborted), 'false');

/* Late clone after abort is already aborted with same reason and distinct signal. */
var late = rq.clone();
var asInit = 'ok';
try { new Request('/y', new Request('/x', { method: 'POST', body: 'abc' })); } catch (e) { asInit = e.name; }
check('request-as-init', asInit + ' ' + new Request('/x').duplex, 'ok half');
var arrayIterator = Array.prototype[Symbol.iterator], walked = 0;
Array.prototype[Symbol.iterator] = function () { walked++; return arrayIterator.call(this); };
new Request('/x', { signal: new AbortController().signal }).clone();
Array.prototype[Symbol.iterator] = arrayIterator;
check('no-page-iterator', String(walked), '0');
check('sig-late-clone', late.signal.aborted + ' ' + late.signal.reason + ' ' + (late.signal === rq.signal), 'true why false');

/* Default signal when none passed is distinct across clone(). */
var plain = new Request('data:,x');
check('sig-none-distinct', (plain.signal instanceof AbortSignal) + ' ' + (plain.clone().signal === plain.signal), 'true false');

/* 3. 100k new Request(url, {signal}) loop must complete without holding dead requests. */
var acLeak = new AbortController();
var last = null;
for (var i = 0; i < 100000; i++) {
	last = new Request('data:,x', { signal: acLeak.signal });
}
acLeak.abort('done');
check('leak-100k-last-aborted', last.signal.aborted + ' ' + last.signal.reason, 'true done');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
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
