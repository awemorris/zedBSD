#!/bin/sh
# Checks the rectangles of many inline boxes in one long block
# (layout/line-index.c, layout/bounds.c) on the Linux host: a box that is
# looked for only on the lines it is known to be on has the rectangle it has
# when every line is looked at, a line of a long block lists the rectangles
# the same line lists in a block of its own, also after the block changed,
# and the time of a box does not grow with the number of boxes around it.
# Last line: browser-inline-many-rects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-many-rects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-inline-many-rects}
name=browser-inline-many-rects-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs one page, with the options given after it: it must say no FAIL and end with "done".
run() {
	what=$1
	shift
	output=$(timeout 300 "$browser" --run --width=800 --height=600 "$@" "$work/$what.html" 2>&1)
	code=$?
	if [ "$code" -eq 0 ] &&
	    ! printf '%s\n' "$output" | grep -q 'FAIL' &&
	    printf '%s\n' "$output" | grep -q 'done$'; then
		echo "PASS $what ($(printf '%s\n' "$output" | head -n 1))"
	else
		printf '%s\n' "$output" | head -n 20
		echo "FAIL $what (exit $code)"
		status=1
	fi
}

# The content of one line, by its number: plain, with edges, nested, right to left, with a replaced box, raised.
cat > "$work/common.js" <<'JS'
var kinds = [
	'<span>plain</span> and <b>bold</b>',
	'a <span class="e">edges</span><span class="e">more <i>inside</i></span>',
	'<a href="#">a <i>nest of <u>three</u></i> levels</a>',
	'x <span>\u05e2\u05d1\u05e8\u05d9\u05ea <i>abc</i> \u05d1</span> y',
	'<span>an <img width="20" height="10"> image</span><img width="9" height="9">',
	'up <sup class="e">raised</sup> <span class="ib">box <i>in it</i></span>',
	'<span class="bf">before</span><span class="r">moved</span>'
];
function line(n) { return '<em>' + n + '</em> ' + kinds[n % kinds.length]; }
function rect(r) { return [r.x, r.y, r.width, r.height].map(function (v) { return v.toFixed(2); }).join(','); }
JS
style='<!DOCTYPE html><meta charset="utf-8"><style>body{margin:8px;font:16px sans-serif}p,pre,div{margin:0;font:16px sans-serif}.e{border:1px solid;padding:2px;margin:3px}.ib{display:inline-block;padding:2px}.bf::before{content:"<<"}.r{position:relative;left:3px;top:2px}.f{float:right}.a{position:absolute}</style>'

# One block of wrapped lines: each box after one of another long block (all lines are looked at), and among its neighbours.
cat > "$work/same.html" <<HTML
$style<body><p id="other"></p><p id="long"></p><script src="common.js"></script><script>
var other = document.getElementById('other'), long = document.getElementById('long'), text = '', i, count = 0;
for (i = 0; i < 200; i++) text += line(i) + ' <span class="w">several words that wrap <i>over the lines</i></span><span></span>' + (i % 9 ? ' ' : '<br>') + (i % 31 ? '' : '<span>floats <b class="f">f</b><b class="a">a</b></span>');
for (i = 0; i < 300; i++) other.appendChild(document.createElement('span')).textContent = 'other ';
long.innerHTML = text;
function check(when) {
	var all = long.querySelectorAll('*'), whole = [], i, near;
	for (i = 0; i < all.length; i++) {
		other.firstChild.getBoundingClientRect();
		whole.push(rect(all[i].getBoundingClientRect()));
	}
	for (i = 0; i < all.length; i++) {
		near = rect(all[i].getBoundingClientRect());
		if (near !== whole[i] && count++ < 5) console.log('FAIL ' + when + ' ' + i + ' ' + all[i].tagName + ': ' + near + ', want ' + whole[i]);
	}
	return all.length;
}
i = check('first');
long.insertBefore(document.createTextNode('new words before all the others that move every line '), long.firstChild);
check('after words were added');
long.style.width = '300px';
check('in a narrower block');
long.style.direction = 'rtl';
check('from right to left');
long.style.writingMode = 'vertical-rl';
check('in vertical lines');
console.log(i + ' boxes');
console.log('done');
</script>
HTML

# The lines of one block, and the same lines each in a block of its own.
cat > "$work/lines.html" <<HTML
$style<body><pre id="one"></pre><div id="each"></div><script src="common.js"></script><script>
var one = document.getElementById('one'), each = document.getElementById('each'), lines = [], i, k, a, b, ra, rb, down, count = 0;
for (i = 0; i < 210; i++) lines.push(line(i));
one.innerHTML = lines.join('\n');
each.innerHTML = '<div>' + lines.join('</div><div>') + '</div>';
function check(when) {
	a = one.querySelectorAll('*');
	b = document.querySelectorAll('#each > div :not(br)');
	down = each.getBoundingClientRect().y - one.getBoundingClientRect().y;
	if (a.length !== b.length) console.log('FAIL ' + a.length + ' boxes and ' + b.length);
	for (i = 0; i < a.length; i++) {
		ra = a[i].getClientRects();
		rb = b[i].getClientRects();
		if (ra.length !== rb.length && count++ < 5) console.log('FAIL ' + when + ' ' + i + ' ' + a[i].tagName + ': ' + ra.length + ' rectangles, want ' + rb.length);
		for (k = 0; k < ra.length && k < rb.length; k++) {
			if ((Math.abs(ra[k].x - rb[k].x) > 0.1 || Math.abs(ra[k].y + down - rb[k].y) > 0.1 || Math.abs(ra[k].width - rb[k].width) > 0.1 || Math.abs(ra[k].height - rb[k].height) > 0.1) && count++ < 5)
				console.log('FAIL ' + when + ' ' + i + ' ' + a[i].tagName + ': ' + rect(ra[k]) + ', want ' + rect(rb[k]) + ' less ' + down);
		}
	}
}
check('first');
one.insertBefore(document.createTextNode('\n\n'), one.firstChild);
each.insertAdjacentHTML('afterbegin', '<div><br></div><div><br></div>');
check('after lines were added');
console.log(a.length + ' boxes');
console.log('done');
</script>
HTML

# Eight times the boxes take about eight times the time, and not sixty-four times.
cat > "$work/time.html" <<HTML
$style<body><script>
function measure(n) {
	var p = document.createElement('p'), all, began, best = 1e9, k, i, text = [];
	for (i = 0; i < n; i++) text.push('<span>w' + i + '</span>');
	p.innerHTML = text.join(' ');
	document.body.appendChild(p);
	all = p.querySelectorAll('span');
	for (k = 0; k < 3; k++) {
		document.body.style.paddingTop = (k + 1) + 'px';
		document.body.offsetHeight;
		began = performance.now();
		for (i = 0; i < n; i++) { all[i].getBoundingClientRect(); all[i].getClientRects(); }
		best = Math.min(best, performance.now() - began);
	}
	p.remove();
	return best;
}
var few = measure(500), many = measure(4000);
console.log(few.toFixed(1) + ' ms for 500, ' + many.toFixed(1) + ' ms for 4000');
if (many > Math.max(few, 2) * 30) console.log('FAIL the time of a box grows with the number of boxes');
console.log('done');
</script>
HTML

run same
run lines
run time --threads --settle-ms=60000
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
