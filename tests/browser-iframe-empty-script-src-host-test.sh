#!/bin/sh
# Checks that an iframe classic <script> with an empty (or whitespace-only) src
# queues a task to fire an error event per HTML section 4.12.1.1, while
# sandboxed iframes, non-script types, and nomodule scripts remain silent.
# Last line: browser-iframe-empty-script-src-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-empty-script-src-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-empty-script-src}
name=browser-iframe-empty-script-src-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>iframe empty script src</title>
<script>
window.events = [];
window.record = function (tag) {
	window.events.push(tag);
};
</script>

<!-- 1. Classic script with empty src: error must fire asynchronously (after following inline script). -->
<iframe id="f1" srcdoc='<script src="" onerror="parent.record(&#39;f1-err&#39;)"></script><script>parent.record("f1-after")</script>'></iframe>

<!-- 2. Classic script with whitespace-only src: error must fire asynchronously. -->
<iframe id="f2" srcdoc='<script src="   " onerror="parent.record(&#39;f2-err&#39;)"></script><script>parent.record("f2-after")</script>'></iframe>

<!-- 3. Regression: sandbox without allow-scripts fires nothing. -->
<iframe id="f3" sandbox="" srcdoc='<script src="" onerror="parent.record(&#39;f3-err&#39;)"></script>'></iframe>

<!-- 4. Regression: non-JS type fires nothing. -->
<iframe id="f4" srcdoc='<script type="text/plain" src="" onerror="parent.record(&#39;f4-err&#39;)"></script><script>parent.record("f4-ok")</script>'></iframe>

<!-- 5. Regression: nomodule fires nothing. -->
<iframe id="f5" srcdoc='<script nomodule src="" onerror="parent.record(&#39;f5-err&#39;)"></script><script>parent.record("f5-ok")</script>'></iframe>

<script>
window.addEventListener('load', function () {
	setTimeout(function () {
		var f1After = window.events.indexOf('f1-after');
		var f1Err = window.events.indexOf('f1-err');
		var f2After = window.events.indexOf('f2-after');
		var f2Err = window.events.indexOf('f2-err');
		console.log('EVENTS ' + window.events.join(','));
		console.log('CHECK f1-order ' + (f1After >= 0 && f1Err > f1After ? 'PASS' : 'FAIL'));
		console.log('CHECK f2-order ' + (f2After >= 0 && f2Err > f2After ? 'PASS' : 'FAIL'));
		console.log('CHECK f3-sandbox ' + (window.events.indexOf('f3-err') === -1 ? 'PASS' : 'FAIL'));
		console.log('CHECK f4-type ' + (window.events.indexOf('f4-ok') >= 0 && window.events.indexOf('f4-err') === -1 ? 'PASS' : 'FAIL'));
		console.log('CHECK f5-nomodule ' + (window.events.indexOf('f5-ok') >= 0 && window.events.indexOf('f5-err') === -1 ? 'PASS' : 'FAIL'));
	}, 100);
});
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(EVENTS|CHECK) ' "$work/test.out"
failed=0
for tag in f1-order f2-order f3-sandbox f4-type f5-nomodule; do
	if ! grep -q "^CHECK $tag PASS$" "$work/test.out"; then
		failed=1
	fi
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
