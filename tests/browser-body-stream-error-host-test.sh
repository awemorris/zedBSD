#!/bin/sh
# Checks that reading the whole body of a Response made of a stream
# (arrayBuffer, bytes, text, json, blob, formData) is refused with what the
# stream was errored with, itself, whether it was errored at its start, in a pull,
# by what its source threw or later; and that a chunk that is not
# bytes is a TypeError.
# Last line: browser-body-stream-error-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-body-stream-error-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-body-stream-error}
name=browser-body-stream-error-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

cat > "$work/index.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><script>
(async () => {
	const form = { headers: { 'Content-Type': 'application/x-www-form-urlencoded' } };
	const sources = {
		start: reason => ({ start(c) { c.error(reason); } }),
		pull: reason => ({ start(c) { c.enqueue(new Uint8Array([49])); }, pull(c) { c.error(reason); } }),
		thrown: reason => ({ pull() { throw reason; } }),
		later: reason => ({ start(c) { setTimeout(() => c.error(reason), 5); } }),
	};
	for (const source in sources)
		for (const how of ['arrayBuffer', 'bytes', 'text', 'json', 'blob', 'formData']) {
			const reason = new RangeError(source);
			let same = false;
			try { await new Response(new ReadableStream(sources[source](reason)), form)[how](); } catch (e) { same = e === reason; }
			if (!same) console.log('GOT ' + source + ' ' + how + ' another reason');
		}
	for (const reason of [undefined, null, 'text'])
		try { await new Response(new ReadableStream(sources.start(reason))).arrayBuffer(); console.log('GOT read'); } catch (e) { console.log('GOT ' + (e === reason) + ' ' + e); }
	try { await new Response(new ReadableStream({ start(c) { c.enqueue('x'); c.close(); } })).arrayBuffer(); console.log('GOT read'); } catch (e) { console.log('GOT chunk ' + e.name); }
	console.log('GOT end');
})();
</script>
HTML
timeout 60 "$browser" --run --settle-ms=2000 "$work/index.html" > "$work/out" 2>&1
got=$(sed -n 's/^.*GOT //p' "$work/out")
want='true undefined
true null
true text
chunk TypeError
end'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
printf '%s\n' "$got"
echo "$name: FAIL"
exit 1
