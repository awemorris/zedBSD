#!/bin/sh
# Checks that min(), max() and clamp() with a percentage are measured against the
# box in transform-origin, translate and perspective-origin (CSS Values 4 section 10),
# at once, after a change of the box, in a transition, and added to the value under an
# animation (composite add and accumulate), in translate and in transform's translate().
# Chromium differs only in the row of transform's accumulate, where it counts a calculation as 0; it adds
# the same values in the other three rows, so the sum is expected in all four.
# Last line: browser-transform-origin-minmax-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transform-origin-minmax-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-transform-origin-minmax-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# The box is 100 pixels wide and the view is not, so a percentage of the view shows.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; }
#b { position: absolute; left: 0; top: 0; width: 100px; height: 100px; }
</style>
<div id=b></div>
<script>
var b = document.getElementById('b'), c = getComputedStyle(b);
function row(value) {
	var out = [];
	b.style.cssText = 'transform: scale(2); transform-origin: ' + value + ' 0px';
	out.push(c.transformOrigin, b.getBoundingClientRect().x);
	b.style.cssText = 'translate: ' + value + ' ' + value;
	out.push(c.translate, b.getBoundingClientRect().x, b.getBoundingClientRect().y);
	b.style.cssText = 'perspective-origin: ' + value + ' ' + value;
	out.push(c.perspectiveOrigin);
	console.log('ROW ' + out.join('|'));
}
['max(10%, 60px)', 'min(10%, 60px)', 'clamp(20px, 10%, 60px)', 'calc(max(10%, 60px) + 5px)', 'calc(10% + 60px)', '33%', '7px'].forEach(row);

/* The width the percentage is of changes with no change of the value. */
b.style.cssText = 'translate: max(10%, 60px)';
b.style.width = '1000px';
console.log('ROW wide ' + b.getBoundingClientRect().x);

/* Halfway of a transition between two of them. */
b.style.cssText = 'translate: 0px';
c.translate;
b.style.transition = 'translate 1s linear -0.5s';
c.translate;
b.style.translate = 'max(10%, 60px)';
c.translate;
b.getAnimations().forEach(function (a) { a.pause(); a.currentTime = 0; });
console.log('ROW half ' + b.getBoundingClientRect().x);
b.getAnimations().forEach(function (a) { a.cancel(); });

/* The sum of the value under an animation and the animation's own, at an end and, with the last pair, halfway; transform's is the same sum as translate's. */
function sum(property, composite) {
	var pairs = [['max(10%, 60px)', 'min(10%, 60px)'], ['max(10%, 60px)', '5px'], ['5px', 'max(10%, 60px)'],
	    ['20%', 'max(10%, 60px)'], ['max(10%, 60px)', '20%'], ['20%', '5px'], ['max(10%, 60px)', 'max(20%, 10px)', '0px']];
	var out = pairs.map(function (pair) {
		var values = pair.map(function (value) { return property === 'transform' ? 'translate(' + value + ', 0px)' : value; });
		var animation, x;
		b.style.cssText = property + ': ' + values[0];
		animation = b.animate({ [property]: [values[2] || values[1], values[1]] }, { duration: 1000, composite: composite });
		animation.pause();
		animation.currentTime = 500;
		x = b.getBoundingClientRect().x;
		animation.cancel();
		return x;
	});
	console.log('ROW ' + property + ' ' + composite + ' ' + out.join(' '));
}
sum('translate', 'add');
sum('translate', 'accumulate');
sum('transform', 'add');
sum('transform', 'accumulate');
</script>
HTML

timeout 30 "$browser" --run --settle-ms=300 --width=700 --height=600 "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
sed -n 's/.*\(ROW .*\)/\1/p' "$work/page.out" > "$work/got.txt"
cat > "$work/want.txt" <<'WANT'
ROW 60px 0px|-60|max(10%, 60px) max(10%, 60px)|60|60|60px 60px
ROW 10px 0px|-10|min(10%, 60px) min(10%, 60px)|10|10|10px 10px
ROW 20px 0px|-20|clamp(20px, 10%, 60px) clamp(20px, 10%, 60px)|20|20|20px 20px
ROW 65px 0px|-65|calc(5px + max(10%, 60px)) calc(5px + max(10%, 60px))|65|65|65px 65px
ROW 70px 0px|-70|calc(10% + 60px) calc(10% + 60px)|70|70|70px 70px
ROW 33px 0px|-33|33% 33%|33|33|33px 33px
ROW 7px 0px|-7|7px 7px|7|7|7px 7px
ROW wide 100
ROW half 30
ROW translate add 70 65 65 80 80 25 70
ROW translate accumulate 70 65 65 80 80 25 70
ROW transform add 70 65 65 80 80 25 70
ROW transform accumulate 70 65 65 80 80 25 70
WANT
if ! diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
