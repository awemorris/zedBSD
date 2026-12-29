#!/bin/sh
# Checks that walking a large sheet through cssRules takes time in proportion
# to the number of rules, and that rule texts stay right after rules are
# inserted and deleted, including the text a deleted rule's object keeps.
# Last line: browser-cssom-rule-walk-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cssom-rule-walk-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-cssom-rule-walk.XXXXXX")}
name=browser-cssom-rule-walk-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>rule walk</title>
<style id="mix">.a { color: red; } .b { color: lime; } .c { color: blue; }</style>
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

// 2. Insertions and deletions keep every rule's text, and a deleted rule keeps its own.
var sheet = mix.sheet;
var removed = sheet.cssRules[1];
sheet.deleteRule(1);
sheet.insertRule('.d { color: cyan; }', 1);
sheet.insertRule('.e { color: teal; }', 0);
var gone = sheet.cssRules[3];
sheet.deleteRule(3);
var texts = [...sheet.cssRules].map(function (r) { return r.cssText; }).join('|');
check('mix-texts', texts === '.e { color: teal; }|.a { color: red; }|.d { color: cyan; }', texts);
check('deleted-text', removed.cssText === '.b { color: lime; }', removed.cssText);
check('deleted-last-text', gone.cssText === '.c { color: blue; }', gone.cssText);
console.log('WALK ' + (failed ? 'bad' : 'ok'));
</script>
HTML

# The page's clock does not run with the script, so the walk is timed from
# outside: a page of 20,000 rules may take at most three times one of 10,000.
for count in 10000 20000; do
	cat > "$work/walk-$count.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>rule walk $count</title>
<style id="st"></style>
<script>
var parts = [];
for (var i = 0; i < $count; i++)
	parts.push('.r' + i + ' { color: red; }');
st.textContent = parts.join('\\n');
var rules = st.sheet.cssRules;
var good = rules.length === $count;
for (var pass = 0; pass < 3; pass++)
	for (var j = 0; j < rules.length; j++)
		good = good && rules[j].cssText === '.r' + j + ' { color: red; }';
console.log('WALK ' + (good ? 'ok' : 'bad'));
</script>
HTML
done
failed=0
milliseconds() {
	start=$(date +%s%N)
	timeout 300 "$browser" --run --settle-ms=200 "$work/walk-$1.html" > "$work/out-$1" 2>&1
	end=$(date +%s%N)
	echo $(( (end - start) / 1000000 ))
}
small=$(milliseconds 10000)
large=$(milliseconds 20000)
echo "walk 10000: $small ms, 20000: $large ms"
grep -q '^WALK ok$' "$work/out-10000" || failed=1
grep -q '^WALK ok$' "$work/out-20000" || failed=1
if [ "$large" -gt $(( small * 3 )) ]; then
	echo "FAIL walk-linear"
	failed=1
fi

timeout 120 "$browser" --run --settle-ms=200 "$work/test.html" > "$work/out" 2>&1
grep -E '^(PASS|FAIL|WALK)' "$work/out"
if [ "$failed" -eq 0 ] && grep -q '^WALK ok$' "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
