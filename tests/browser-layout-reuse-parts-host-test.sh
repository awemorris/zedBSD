#!/bin/sh
# Checks what the layout takes from the previous tree where something outside a
# box decides what is in it, where it is or how it is numbered: the
# ::first-letter of an element above it, an anchor, the size of a flex item, and
# the count a list item above it starts.  Each page is changed by its script and
# measured after each change: it says the same laid out with the previous tree
# and laid out whole, and no layout differs in its boxes or its painting from
# one made whole (BROWSER_LAYOUT_CACHE=verify).
# Last line: browser-layout-reuse-parts-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-parts-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-layout-reuse-parts-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# Runs a page, its style and content the second argument and the changes its script makes the third (say tells a value).
check() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset=utf-8><style>body{margin:8px;font:16px/20px sans-serif}</style>$2
<script>
const at = id => document.getElementById(id), say = (...values) => console.log('SAY', values.join());
const box = e => { const r = e.getBoundingClientRect(); return [r.left, r.top, r.width, r.height]; };
const letters = e => { const r = document.createRange(), t = e.firstChild, all = [];
	for (let i = 0; i < 8; i++) { r.setStart(t, i); r.setEnd(t, i + 1); all.push(r.getBoundingClientRect().height); } return all; };
onload = () => { $3; say('done'); };
</script>
HTML
	for mode in on off verify; do
		BROWSER_LAYOUT_CACHE=$mode BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --settle-ms=50 "$work/$1.html" >"$work/$1.$mode.log" 2>&1
		grep -o 'SAY .*' "$work/$1.$mode.log" >"$work/$1.$mode.txt"
	done
	mismatches=$(grep -o ' mismatches=[0-9]*' "$work/$1.verify.log" | tail -1)
	if grep -q '^SAY done' "$work/$1.off.txt" && cmp -s "$work/$1.on.txt" "$work/$1.off.txt" && [ "$mismatches" = ' mismatches=0' ]; then
		echo "ok: $1"
	else
		echo "FAIL: $1 (${mismatches# })"
		failures=$((failures + 1))
	fi
}

# The first letter of a block, cut from the text of a paragraph in it.
letter='<style>.a::first-letter{font-size:40px;line-height:1;color:red}.f::first-letter{float:left}</style>'
paragraphs='<section><p id=p>Once upon a time</p></section><p id=q>z</p></div>'
check letter-goes "$letter<div id=d class=a>$paragraphs" \
	"say(box(at('p')), letters(at('p'))); at('d').className = ''; say(box(at('p')), letters(at('p')))"
check letter-comes "$letter<div id=d>$paragraphs" \
	"say(box(at('p')), letters(at('p'))); at('d').className = 'a'; say(box(at('p')), letters(at('p')))"
check letter-floats "$letter<div class='a f'>$paragraphs" \
	"for (let i = 0; i < 4; i++) { at('q').textContent = 'w' + i; say(letters(at('p'))); }"
check letter-stays "<style>.a::first-letter{font-size:200%}</style><div class=a><p id=p>Once upon a time</p><p id=q>z</p></div>" \
	"for (let i = 0; i < 4; i++) { at('q').textContent = 'w' + i; say(box(at('p')), letters(at('p'))); } document.body.style.width = '300px'; say(box(at('p')))"
check letter-moves "$letter<div class=a><p id=o>First of them</p>$paragraphs" \
	"say(letters(at('p'))); at('o').remove(); say(box(at('p')), letters(at('p')))"

# A box placed or sized by an anchor that is laid out again.
anchor='<style>.c{position:relative;border:1px solid}.t{anchor-name:--a;width:fit-content}.b{position:absolute;position-anchor:--a}</style>'
anchored='<div id=w style="width:300px"><div class=c><div class=t>text of some words to wrap</div>'
narrow="say(box(at('p'))); at('w').style.width = '60px'; say(box(at('p')))"
check anchor-place "$anchor$anchored<div class=b id=p style='top:anchor(bottom)'>tip</div></div></div>" "$narrow"
check anchor-size "$anchor$anchored<div class=b id=p style='width:anchor-size(width)'>tip</div></div></div>" "$narrow"
check anchor-area "$anchor$anchored<div class=b id=p style='position-area:bottom center'>tip</div></div></div>" "$narrow"

# A flex item whose content is given its size again after a sibling of it went.
check item-width "<div style='display:flex'><main style='flex:1'><div id=t style='width:100px'>ad</div><article><section><p id=s>paragraph of several words here</p></section></article></main></div>" \
	"say(box(at('s'))); at('t').style.display = 'none'; say(box(at('s'))); document.body.append('x'); say(box(at('s')))"

# An item with a disc, in no list, whose parent becomes an item that starts the count.
check item-count "<style>.i{display:list-item}.n{list-style:inside decimal}</style><div id=d><div><li></li></div></div><div class=n><div class=i id=n></div></div>" \
	"say(box(at('n'))); at('d').className = 'i'; say(box(at('n')))"

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
