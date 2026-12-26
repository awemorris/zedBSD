#!/bin/sh
# Checks that non-rendered SVG elements (script, style, title, desc, metadata)
# are excluded from HTMLElement.prototype.innerText while keeping their computed
# display value and preserving rendered SVG text and foreignObject content
# (HTML Living Standard section 8.1.3.1; SVG 2 sections 2.1, 5.5, 5.12.1).
# Last line: browser-svg-innertext-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-innertext-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-innertext-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-innertext.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>svg innerText</title>
<body>
<div id="c_script"><svg><script>var _s=1;</script></svg></div>
<div id="c_style"><svg><style>.a{fill:red}</style></svg></div>
<div id="c_title"><svg><title>svg-title</title></svg></div>
<div id="c_desc"><svg><desc>svg-desc</desc></svg></div>
<div id="c_metadata"><svg><metadata>svg-meta</metadata></svg></div>
<div id="c_defs"><svg><defs><text>svg-defs-text</text></defs></svg></div>
<div id="c_text"><svg><text>svg-text</text></svg></div>
<div id="c_fo"><svg><foreignObject><div>svg-fo</div></foreignObject></svg></div>
<div id="c_html_script"><script>var _h=1;</script></div>
<div id="c_html_style"><style>.b{color:blue}</style></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

var cases = [
	['c_script', 'inline', ''],
	['c_style', 'inline', ''],
	['c_title', 'inline', ''],
	['c_desc', 'inline', ''],
	['c_metadata', 'inline', ''],
	['c_defs', 'inline', 'svg-defs-text'],
	['c_text', 'inline', 'svg-text'],
	['c_fo', 'inline', 'svg-fo'],
	['c_html_script', 'none', ''],
	['c_html_style', 'none', '']
];
for (var i = 0; i < cases.length; i++) {
	var el = document.getElementById(cases[i][0]);
	var target = el.firstElementChild;
	if (target && target.localName === 'svg') target = target.firstElementChild;
	check(cases[i][0] + ' display', getComputedStyle(target).display, cases[i][1]);
	check(cases[i][0] + ' innerText', el.innerText, cases[i][2]);
}

var bodyText = document.body.innerText;
check('body excludes svg script', bodyText.indexOf('var _s=1;') === -1, true);
check('body excludes svg style', bodyText.indexOf('fill:red') === -1, true);
check('body excludes svg title', bodyText.indexOf('svg-title') === -1, true);
check('body excludes svg desc', bodyText.indexOf('svg-desc') === -1, true);
check('body excludes svg metadata', bodyText.indexOf('svg-meta') === -1, true);
check('body includes svg text', bodyText.indexOf('svg-text') !== -1, true);
check('body includes svg fo', bodyText.indexOf('svg-fo') !== -1, true);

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
