#!/bin/sh
# Checks CSS container shorthand expansion into container-name and
# container-type, re-serialization, removal, CSS-wide keywords, var(), and
# @container queries (CSS Containment 3 section 4.3; CSSOM).
# Last line: browser-container-shorthand-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-container-shorthand-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-container-shorthand.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-container-shorthand-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>container shorthand</title>
<body>
<div id="d"></div>
<div id="o"></div>
<script>
var d = document.getElementById('d');
var o = document.getElementById('o');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* Target cases: shorthand expansion, re-joining, name-only, CSS-wide, rules. */
d.style.cssText = 'container: a / size';
check('expand a / size', [d.style.containerName, d.style.containerType, d.style.length, d.style.cssText].join('|'), 'a|size|2|container: a / size;');

/* Round-trip re-parse of serialized cssText. */
var serialized = d.style.cssText;
d.style.cssText = '';
d.style.cssText = serialized;
check('round-trip a / size', [d.style.containerName, d.style.containerType, d.style.cssText].join('|'), 'a|size|container: a / size;');

d.style.cssText = 'container-name: a; container-type: size';
check('join longhands', [d.style.container, d.style.cssText].join('|'), 'a / size|container: a / size;');

d.style.cssText = 'container: a';
check('name only implies normal', [d.style.containerName, d.style.containerType, d.style.cssText].join('|'), 'a|normal|container: a;');

d.style.cssText = 'container: a b / size';
d.style.containerType = 'inline-size';
check('update containerType', [d.style.container, d.style.cssText].join('|'), 'a b / inline-size|container: a b / inline-size;');

d.style.cssText = 'container: inherit';
check('CSS-wide inherit', [d.style.container, d.style.containerName, d.style.containerType, d.style.cssText].join('|'), 'inherit|inherit|inherit|container: inherit;');

d.style.cssText = 'container-name: a; container-type: size; color: red';
d.style.removeProperty('container');
check('remove container shorthand', [d.style.cssText, d.style.length].join('|'), 'color: red;|1');

/* Negative/non-target case 1: single longhand does not produce shorthand. */
d.style.cssText = 'container-name: a';
check('single longhand empty shorthand', [d.style.container, d.style.cssText].join('|'), '|container-name: a;');

/* Negative/non-target case 2: mismatched priority or partial CSS-wide does not combine. */
d.style.cssText = 'container-name: a; container-type: size !important';
check('mismatched important', [d.style.container, d.style.cssText].join('|'), '|container-name: a; container-type: size !important;');

d.style.cssText = 'container-name: inherit; container-type: size';
check('partial CSS-wide', [d.style.container, d.style.cssText].join('|'), '|container-name: inherit; container-type: size;');

/* Negative/non-target case 3: var(--x) keeps empty longhand values and preserves shorthand text. */
d.style.cssText = 'container: var(--x)';
check('var(--x)', [d.style.container, d.style.containerName, d.style.containerType, d.style.cssText].join('|'), 'var(--x)|||container: var(--x);');

/* Negative/non-target case 4: invalid values rejected. */
var bad = ['a /', '/ size', 'a / size x', 'size / a', 'a / none'].map(function(v) {
	d.style.cssText = 'container: ' + v;
	return '[' + d.style.cssText + ']';
}).join(' ');
check('invalid values rejected', bad, '[] [] [] [] []');

/* Negative/non-target case 5: removeProperty(container-type) leaves container-name only. */
d.style.cssText = 'container: a / size';
d.style.removeProperty('container-type');
check('remove container-type', [d.style.container, d.style.cssText, d.style.length].join('|'), '|container-name: a;|1');

/* Negative/non-target case 6: @container query still evaluates on shorthand-styled container. */
o.innerHTML = '<style>@container q (min-width: 150px) { #qc { color: rgb(0, 128, 0); } }</style><div style="width:200px;container:q / inline-size"><div id="qc">x</div></div>';
check('@container query works', getComputedStyle(document.getElementById('qc')).color, 'rgb(0, 128, 0)');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
