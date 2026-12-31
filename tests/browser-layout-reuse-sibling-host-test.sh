#!/bin/sh
# Checks that what stays in a flex container, a grid or a table keeps the right
# size when a sibling goes, comes, or changes: each page is laid out with what
# the tree before it left (BROWSER_LAYOUT_CACHE=on) and whole (off), and the
# sizes of all its elements are the same after every step.
# Last line: browser-layout-reuse-sibling-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-sibling-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-layout-reuse-sibling-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

# Every container, content and step is a page part of its own.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:8px;width:784px;font:16px/20px sans-serif}</style><body><script>
const word = 'paragraph of several words here';
const around = {
	flex: c => `<div style="display:flex"><main style="flex:1">${c}</main></div>`,
	column: c => `<div style="display:flex;flex-direction:column"><main>${c}</main></div>`,
	pair: c => `<div style="display:flex"><main>${c}</main><main>${c.replace(/id=\w+/g, '')}</main></div>`,
	grid: c => `<div style="display:grid;grid-template-columns:1fr 2fr"><main>${c}</main><aside>beside</aside></div>`,
	auto: c => `<div style="display:grid;grid-template-columns:auto min-content"><main>${c}</main><aside>two words</aside></div>`,
	table: c => `<table><tr><td>${c}<td>a cell</table>`,
	fieldset: c => `<fieldset><legend>a legend</legend>${c}</fieldset>`,
	button: c => `<button>${c}</button>`,
	shrink: c => `<div style="float:left">${c}</div>`,
	minimum: c => `<div style="width:min-content">${c}</div>`,
	inline: c => `<span>before <div style="display:inline-block">${c}</div> after</span>`,
};
const inside = {
	blocks: `<article><section><p id=s>${word}</p></section></article>`,
	padded: `<article style="padding:0 5%"><section style="padding:2% 3%;margin:0 4%"><p id=s>${word}</p></section></article>`,
	nested: `<article><div style="display:flex"><div style="flex:1;padding:0 5%"><section><p id=s>${word}</p></section></div></div></article>`,
	table: `<article><section><table><tr><td><p id=s>${word}</p><td>cell</table></section></article>`,
	floating: `<article><section><b style="float:left">fl</b><p id=s>${word}</p></section></article>`,
	atomic: `<article><section>text <span style="display:inline-block"><p id=s>${word}</p></span></section></article>`,
};
const steps = {
	hide: t => { t.style.display = 'none'; },
	remove: t => { t.remove(); },
	add: t => { t.insertAdjacentHTML('beforebegin', '<div style="width:60px">new</div>'); },
	flex: t => { t.style.display = 'flex'; },
	text: t => { t.firstChild.data = 'other text than there was'; },
	narrow: t => { t.style.width = '40px'; },
};
for (const a in around) for (const i in inside) for (const s in steps) {
	document.body.innerHTML = around[a](`<div id=t style="width:100px">ad</div>${inside[i]}`);
	const t = document.getElementById('t'), sizes = [];
	const read = () => sizes.push([...document.body.querySelectorAll('*')].map(e => { const r = e.getBoundingClientRect(); return [r.x, r.y, r.width, r.height].join(); }).join(' '));
	document.body.offsetHeight;
	steps[s](t);
	read();
	t.style.display = '';
	t.style.color = 'red';
	read();
	document.getElementById('s').firstChild.data = 'fewer words';
	read();
	console.log('SIZES', a, i, s, sizes.join(' | '));
}
console.log('SIZES done');
</script>
HTML

# The page with the layout kept, and with every layout whole.
for mode in on off; do
	BROWSER_LAYOUT_CACHE=$mode timeout 170 "$browser" --run --settle-ms=50 "$work/page.html" >"$work/$mode.log" 2>&1
	grep -o 'SIZES .*' "$work/$mode.log" >"$work/$mode.txt"
done
cases=$(wc -l <"$work/off.txt")
if ! grep -q '^SIZES done' "$work/off.txt" || [ "$cases" -ne 397 ]; then
	echo "$name: FAIL ($cases lines of 397)"
	exit 1
fi
if ! cmp -s "$work/on.txt" "$work/off.txt"; then
	diff "$work/on.txt" "$work/off.txt" | sed -n 's/^< \(SIZES [a-z]* [a-z]* [a-z]*\) .*/differs: \1/p'
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
