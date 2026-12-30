#!/bin/sh
# Changes inside elements that make no box (a script, a style or a title that
# comes into the head, the text of a hidden element) leave the layout standing,
# and those that make or unmake a box are laid out.
# Last line: browser-layout-gate-head-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-gate-head-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-layout-gate-head.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-layout-gate-head-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<head><title>Page</title><style id="sheet">p { margin: 0 }</style></head>
<body><div id="a">A</div><div id="b" hidden>B<p id="inb">b</p></div><p id="tail">Tail</p>
<script>
const id = name => document.getElementById(name), top_ = () => id('tail').getBoundingClientRect().top;
const check = (name, ok) => console.log((ok ? 'PASS ' : 'FAIL ') + name + ' ' + top_());
const add = (tag, text) => { const e = document.createElement(tag); e.textContent = text; document.head.append(e); return e; };
top_();
let was = top_();

/* What makes no box, before or after: the layout stands. */
for (let i = 0; i < 10; i++) {
	add('script', 'window.count = ' + i);
	top_();
	add('style', '.none' + i + ' { color: red }');
	top_();
	document.title = 'Title ' + i;
	top_();
	id('inb').textContent = 'b' + i;
	top_();
}
check('nothing moved', top_() === was && document.title === 'Title 9' && window.count === 9);

/* What makes a box, now or before, moves what is below it. */
add('style', '#a { height: 100px }');
check('a rule that matches', top_() > was + 50);
was = top_();
id('b').hidden = false;
check('an element shown', top_() > was);
was = top_();
id('inb').style.height = '70px';
check('in the element shown', top_() > was);
was = top_();
id('inb').textContent = '';
id('b').hidden = true;
check('an element hidden with what changed in it', top_() < was);
was = top_();
const shown = add('style', 'head, #shown { display: block; height: 40px }');
shown.id = 'shown';
check('a head that is shown', top_() > was);
was = top_();
shown.textContent = 'head, #shown { display: block; height: 90px }';
check('a text in a head that is shown', top_() > was);
was = top_();
shown.remove();
check('a head hidden again', top_() < was);
id('a').attachShadow({ mode: 'open' }).innerHTML = '<style></style><b>x</b>';
was = top_();
id('a').shadowRoot.firstChild.textContent = ':host { height: 300px !important }';
check('a sheet in a shadow tree', top_() > was);
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"

# The layouts made (one for each of the 40 changes without boxes otherwise), and those that differ from ones made whole.
layouts=$(sed -n 's/^layout-cache:.* layouts=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
differ=$(sed -n 's/^layout-cache:.* mismatches=\([0-9]*\) restyles=.*/\1/p' "$work/out.log" | tail -1)
echo "$name: $layouts layouts, $differ differ"
if [ "${layouts:-999}" -gt 20 ] || [ "${differ:-1}" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
