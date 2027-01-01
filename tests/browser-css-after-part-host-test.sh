#!/bin/sh
# Checks which simple selectors may follow ::part() and ::slotted(): the
# pseudo-classes of a part's own state and the pseudo-elements, and neither
# what tells of its place in its tree nor anything else.
# Last line: browser-css-after-part-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-after-part-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-css-after-part-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>#h::part(p):focus { color: rgb(6, 0, 0) } #h::part(p):is(:focus) { width: 7px }</style><div id="h"></div><script>
const ask = s => CSS.supports('selector(' + s + ')') ? 1 : 0;
const tell = (name, before, list) => console.log('CHK', name, list.map(s => ask(before + s)).join(''));
tell('part state', '::part(x)', [':hover', ':focus', ':disabled', ':checked', ':lang(en)', ':dir(ltr)', ':is(:hover)', ':not(:hover)', '::before', ':hover::before', '::placeholder']);
tell('part tree', '::part(x)', [':empty', ':first-child', ':only-of-type', ':root', ':scope', ':nth-child(1)', ':has(a)', ':host', ':is(:empty)', ':is(.a)', '.a', '#a', '[a]', ':empty::before', '::part(y)', '::slotted(a)']);
tell('slotted', '::slotted(a)', ['', '::before', '::after', '::placeholder']);
tell('slotted more', '::slotted(a)', [':hover', ':empty', ':is(:hover)', ':not(.a)', '.a', '[a]', '::part(y)', ':hover::before']);
const part = document.createElement('div');
part.setAttribute('part', 'p');
part.tabIndex = 0;
h.attachShadow({ mode: 'open' }).append(part);
part.focus();
console.log('CHK focus', getComputedStyle(part).color, getComputedStyle(part).width);
</script>
HTML
cat > "$work/want" <<'WANT'
CHK part state 11111111111
CHK part tree 0000000000000000
CHK slotted 1111
CHK slotted more 00000000
CHK focus rgb(6, 0, 0) 7px
WANT
timeout 60 "$browser" --run --settle-ms=500 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep "^CHK" "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
