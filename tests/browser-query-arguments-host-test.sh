#!/bin/sh
# Checks that the methods that find elements throw a TypeError without their
# argument on the Linux host (querySelector() is not querySelector(undefined)),
# and that undefined, null and "" go on as selectors.  The lines are those of
# Chromium 156.
# Last line: browser-query-arguments-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-query-arguments-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-query-arguments}
name=browser-query-arguments-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><body><script>
var objects = { Document: document, Element: document.body, DocumentFragment: document.createDocumentFragment() };
var methods = ['querySelector', 'querySelectorAll', 'closest', 'matches', 'webkitMatchesSelector', 'getElementById', 'getElementsByClassName', 'getElementsByTagName'];
for (var kind in objects)
	for (var method of methods)
		if (method in objects[kind]) {
			var text = 'nothing thrown';
			try { objects[kind][method](); } catch (e) { text = e.name + ' ' + e.message; }
			var wanted = "TypeError Failed to execute '" + method + "' on '" + kind + "': 1 argument required, but only 0 present.";
			console.log('CHK ' + kind + '.' + method + ' ' + (text === wanted ? 'refused' : text));
		}
document.body.append(document.createElement('undefined'), document.createElement('null'));
console.log('CHK ' + document.querySelector(undefined).localName + ' ' + document.body.querySelectorAll(null).length);
try { document.querySelector(''); } catch (e) { console.log('CHK ' + e.name); }
try { document.body.webkitMatchesSelector('['); } catch (e) { console.log('CHK ' + e.message); }
</script>
HTML
cat > "$work/expected" <<'EOF2'
CHK Document.querySelector refused
CHK Document.querySelectorAll refused
CHK Document.getElementById refused
CHK Document.getElementsByClassName refused
CHK Document.getElementsByTagName refused
CHK Element.querySelector refused
CHK Element.querySelectorAll refused
CHK Element.closest refused
CHK Element.matches refused
CHK Element.webkitMatchesSelector refused
CHK Element.getElementsByClassName refused
CHK Element.getElementsByTagName refused
CHK DocumentFragment.querySelector refused
CHK DocumentFragment.querySelectorAll refused
CHK DocumentFragment.getElementById refused
CHK undefined 1
CHK SyntaxError
CHK Failed to execute 'webkitMatchesSelector' on 'Element': '[' is not a valid selector.
EOF2
timeout 60 "$browser" --run --settle-ms=200 "$work/page.html" > "$work/out" 2>&1
grep -a '^CHK' "$work/out" > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
