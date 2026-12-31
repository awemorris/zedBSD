#!/bin/sh
# Checks that undefined, as null, empties a node through nodeValue and
# textContent on the Linux host (a text, a comment, a processing instruction,
# an Attr, an element), while data and an Attr's value take the string
# "undefined".  The lines are those of Chromium 156.
# Last line: browser-node-value-undefined-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-node-value-undefined-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-node-value-undefined}
name=browser-node-value-undefined-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><script>
var make = {
	text: () => document.createTextNode('q'),
	comment: () => document.createComment('q'),
	instruction: () => document.createProcessingInstruction('q', 'q'),
	attribute: () => { var a = document.createAttribute('q'); a.value = 'q'; return a; },
	element: () => { var e = document.createElement('p'); e.append('q'); return e; }
};
for (var kind in make)
	for (var property of ['nodeValue', 'textContent', 'data', 'value'])
		if (property in make[kind]()) {
			var values = [undefined, null, 0].map(v => { var n = make[kind](); n[property] = v; return JSON.stringify(n[property]); });
			console.log('CHK ' + kind + ' ' + property + ' ' + values.join(' '));
		}
</script>
HTML
cat > "$work/expected" <<'EOF2'
CHK text nodeValue "" "" "0"
CHK text textContent "" "" "0"
CHK text data "undefined" "" "0"
CHK comment nodeValue "" "" "0"
CHK comment textContent "" "" "0"
CHK comment data "undefined" "" "0"
CHK instruction nodeValue "" "" "0"
CHK instruction textContent "" "" "0"
CHK instruction data "undefined" "" "0"
CHK attribute nodeValue "" "" "0"
CHK attribute textContent "" "" "0"
CHK attribute value "undefined" "null" "0"
CHK element nodeValue null null null
CHK element textContent "" "" "0"
EOF2
timeout 60 "$browser" --run --settle-ms=200 "$work/page.html" > "$work/out" 2>&1
grep -a '^CHK' "$work/out" > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
