#!/bin/sh
# Checks where CSS Scroll Snap rests (layout/snap.c): the places inside an area
# larger than the scrollport, scroll-snap-stop, areas out of view on the other
# axis; scroll-margin and scroll-padding of scrollIntoView() and focus(); and
# how the specified values are written.  On the Linux host, no other site.
# Last line: browser-snap-place-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-snap-place-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-snap-place}
[ -x "$browser" ] || { echo "browser-snap-place-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

# A scroller given a size and content for each case.  An area is a box placed in the scrolled content; along one
# axis, "from-to" is where it starts and ends.
cat > "$work/place.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}
#feed{overflow:auto;scrollbar-width:none;position:relative}
#feed div{position:absolute}</style><body><div id="feed"></div><script>
var feed = document.getElementById('feed');
function make(css, w, h, areas, end) {
	feed.style.cssText = 'width:' + w + 'px;height:' + h + 'px;' + css;
	feed.innerHTML = '';
	areas.forEach(function (a) {
		var d = document.createElement('div');
		d.style.cssText = 'left:' + a[0] + 'px;top:' + a[1] + 'px;width:' + a[2] + 'px;height:' + a[3] +
		    'px;scroll-snap-align:start;' + (a[4] || '');
		feed.appendChild(d);
	});
	var last = document.createElement('div');
	last.style.cssText = 'left:' + end[0] + 'px;top:' + end[1] + 'px;width:1px;height:1px';
	feed.appendChild(last);
	feed.scrollTo(0, 0);
	void feed.scrollHeight;
}
function to(x, y) {
	feed.scrollTo(0, 0);
	feed.scrollTo(x, y);
	return feed.scrollLeft + ',' + feed.scrollTop;
}
function by(from, x) {
	feed.scrollTo(from, 0);
	feed.scrollBy(x, 0);
	return feed.scrollLeft;
}

make('scroll-snap-type:x mandatory', 500, 100, [[200, 0, 3000, 100], [400, 0, 200, 100], [800, 0, 200, 100],
    [1400, 0, 200, 100]], [4000, 0]);
console.log('SC large ' + [450, 950, 1650].map(function (x) { return to(x, 0).split(',')[0]; }).join(' '));
make('scroll-snap-type:x mandatory', 400, 100, [[400, 0, 900, 100], [900, 0, 50, 100, 'scroll-snap-stop:always']],
    [2000, 0]);
console.log('SC large-inner ' + [600, 800].map(function (x) { return to(x, 0).split(',')[0]; }).join(' '));
make('scroll-snap-type:x mandatory', 200, 100, [[0, 0, 1000, 100], [100, 0, 100, 100]], [1500, 0]);
console.log('SC large-short ' + to(190, 0).split(',')[0]);
make('scroll-snap-type:x mandatory', 400, 100, [[0, 0, 50, 100], [100, 0, 500, 100, 'scroll-snap-stop:always']], [1500, 0]);
console.log('SC stop ' + by(0, 150) + ' ' + by(100, 50));
make('scroll-snap-type:both mandatory', 400, 400, [[800, 0, 200, 200], [0, 800, 200, 200]], [1500, 1500]);
console.log('SC visible ' + to(500, 600) + ' ' + to(600, 500));

// scroll-margin and scroll-padding move where scrollIntoView() and focus() put a target.
function reveal(css, target, options) {
	feed.style.cssText = 'width:300px;height:300px;' + css;
	feed.innerHTML = '<div id="t" tabindex="0" style="left:0;top:2000px;width:100px;height:100px;' + target +
	    '"></div><div style="left:0;top:4000px;width:1px;height:1px"></div>';
	feed.scrollTo(0, 0);
	var t = document.getElementById('t');
	if (options === 'focus')
		t.focus();
	else
		t.scrollIntoView(options);
	return feed.scrollTop;
}
console.log('SC margin ' + reveal('', 'scroll-margin-top:20px'));
console.log('SC padding ' + reveal('scroll-padding-top:30px', 'scroll-margin-top:20px'));
console.log('SC padding-percent ' + reveal('scroll-padding-top:10%', ''));
console.log('SC padding-end ' + reveal('scroll-padding-bottom:30px', 'scroll-margin-bottom:20px', {block: 'end'}));
// focus() shows a target as any other whatever its scroll-snap-align; the snapping of its scroll container is what moves it on.
console.log('SC focus-snap ' + reveal('', 'scroll-snap-align:start', 'focus'));
console.log('SC focus-plain ' + reveal('', '', 'focus'));
feed.style.cssText = 'display:none';

// The document: its root's scroll-padding, and it moves sideways too.
var far = document.createElement('div');
far.style.cssText = 'position:absolute;left:2000px;top:3000px;width:100px;height:100px';
var wide = document.createElement('div');
wide.style.cssText = 'position:absolute;left:4000px;top:6000px;width:1px;height:1px';
document.body.appendChild(far);
document.body.appendChild(wide);
document.documentElement.style.scrollPadding = '50px';
far.scrollIntoView({inline: 'start'});
console.log('SC document ' + scrollX + ',' + scrollY);
window.scrollTo(0, 0);

// The specified values.
var s = document.createElement('div').style;
console.log('SC written ' + [['scrollSnapAlign', 'start start'], ['scrollSnapAlign', 'start end'],
    ['scrollSnapType', 'x proximity'], ['scrollSnapType', 'inline proximity'], ['scrollSnapType', 'y mandatory'],
    ['scrollSnapType', 'none']].map(function (p) {
	s[p[0]] = p[1];
	return s[p[0]];
}).join('/'));
</script>
PAGE

timeout 60 "$browser" --run --width=800 --height=600 "file://$work/place.html" > "$work/place.out" 2>&1
grep -o 'SC .*' "$work/place.out" > "$work/got"
cat > "$work/expected" <<'WANT'
SC large 400 1000 1650
SC large-inner 500 900
SC large-short 200
SC stop 100 150
SC visible 0,800 800,0
SC margin 1980
SC padding 1950
SC padding-percent 1970
SC padding-end 1850
SC focus-snap 1900
SC focus-plain 1900
SC document 1950,2950
SC written start/start end/x/inline/y mandatory/none
WANT
if diff "$work/expected" "$work/got"; then
	echo "browser-snap-place-host-test: PASS"
	exit 0
fi
echo "browser-snap-place-host-test: FAIL"
exit 1
