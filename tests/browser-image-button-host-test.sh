#!/bin/sh
# Checks <input type="image"> on the Linux host: its box is its picture's, as
# an <img> of the same attributes and style is, it follows a change of its
# source and of its type, it paints the picture without a button's frame, and
# one whose picture cannot be had shows its alternative text as its label.
# Each source it takes up fires one load or error event.  What its form sends
# of it is where it was last clicked.
# Last line: browser-image-button-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-button-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-button}
name=browser-image-button-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# A picture with a size, and one with a ratio alone.
cat > "$work/size.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><path fill="#00c" d="M0 0h40v20H0z"/></svg>
SVG
cat > "$work/ratio.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><path fill="#0a0" d="M0 0h10v10H0z"/></svg>
SVG

# The sizes, each beside those of an <img> of the same attributes.
cat > "$work/size.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}div{width:200px}</style><div id=root></div>
<iframe id=frame srcdoc="<!DOCTYPE html><input type=image id=in src=size.svg>"></iframe>
<script>
var cases = [
	['plain', 'src=size.svg'], ['upper', 'TYPE=IMAGE src=size.svg'],
	['both', 'src=size.svg width=30 height=30'], ['width', 'src=size.svg width=80'],
	['height', 'src=size.svg height=10'], ['percent', 'src=size.svg width=50%'],
	['css-width', 'src=size.svg style="width:100%"'], ['css-max', 'src=size.svg style="max-width:10px"'],
	['border', 'src=size.svg style="border:3px solid;padding:2px"'],
	['block', 'src=size.svg style="display:block"'], ['absolute', 'src=size.svg style="position:absolute"'],
	['ratio', 'src=ratio.svg'], ['ratio-width', 'src=ratio.svg width=50'],
	['missing-both', 'src=missing.svg width=90 height=45']
];
function size(e) { var r = e.getBoundingClientRect(); return r.width + 'x' + r.height; }
document.getElementById('root').innerHTML = cases.map(function (c) {
	return '<div><input type=image id="' + c[0] + '" ' + c[1] + '></div><div><img id="' + c[0] + '-img" ' + c[1] + '></div>';
}).join('');
onload = function () {
	var e, s;
	cases.forEach(function (c) {
		var input = size(document.getElementById(c[0])), image = size(document.getElementById(c[0] + '-img'));
		console.log(c[0] + ' ' + input + (input === image ? '' : ' img ' + image));
	});
	console.log('frame ' + size(document.getElementById('frame').contentDocument.getElementById('in')));
	e = document.getElementById('plain');
	s = getComputedStyle(e);
	console.log('style ' + s.borderTopWidth + ' ' + s.paddingLeft + ' ' + s.backgroundColor);
	e.src = 'missing.svg';
	setTimeout(function () {
		s = e.getBoundingClientRect();
		console.log('missing label ' + (s.width > 0 && s.height > 0 && size(e) !== '40x20'));
		e.src = 'ratio.svg'; e.width = 30;
		setTimeout(function () {
			console.log('changed ' + size(e));
			e.type = 'submit';
			console.log('submit ' + (size(e) !== '30x30'));
			e.type = 'image';
			setTimeout(function () { console.log('image ' + size(e)); }, 100);
		}, 100);
	}, 100);
};
</script>
HTML
cat > "$work/size.want" <<'TEXT'
plain 40x20
upper 40x20
both 30x30
width 80x40
height 20x10
percent 100x50
css-width 200x100
css-max 10x5
border 50x30
block 40x20
absolute 40x20
ratio 200x200
ratio-width 50x50
missing-both 90x45
frame 40x20
style 0px 0px rgba(0, 0, 0, 0)
missing label true
changed 30x30
submit true
image 30x30
TEXT
timeout 60 "$browser" --run "$work/size.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/size.out"
if diff "$work/size.want" "$work/size.out"; then echo "PASS size"; else echo "FAIL size"; status=1; fi

# The label without a picture: alt, even an empty one, then title, then value, then a word of its own.
cat > "$work/label.html" <<'HTML'
<!DOCTYPE html><body><script>
function make(attributes) {
	var e = document.createElement('input'), name;
	e.type = 'image';
	for (name in attributes) e.setAttribute(name, attributes[name]);
	document.body.appendChild(e);
	return e;
}
function width(e) { return e.getBoundingClientRect().width; }
var long = width(make({ value: 'A long alternative' })), title = width(make({ value: 'The title' })), value = width(make({ value: 'V' })), e;
console.log('alt ' + (width(make({ alt: 'A long alternative', title: 'The title', value: 'V' })) === long));
console.log('title ' + (width(make({ title: 'The title', value: 'V' })) === title));
console.log('value ' + (value > 0 && value < title && title < long));
console.log('empty alt ' + width(make({ alt: '', title: 'The title', value: 'V' })));
console.log('empty title ' + width(make({ title: '', value: 'V' })));
e = make({});
console.log('own ' + (width(e) === width(make({ value: 'Submit' }))));
e.alt = 'A long alternative';
console.log('later ' + (width(e) === long));
</script>
HTML
cat > "$work/label.want" <<'TEXT'
alt true
title true
value true
empty alt 0
empty title 16
own true
later true
TEXT
timeout 60 "$browser" --run "$work/label.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/label.out"
if diff "$work/label.want" "$work/label.out"; then echo "PASS label"; else echo "FAIL label"; status=1; fi

# The events: one for each source taken up, none for a source of another type of button.
cat > "$work/event.html" <<'HTML'
<!DOCTYPE html><script>
var log = [];
function watch(e, name) {
	e.addEventListener('load', function () { log.push(name + ':load'); });
	e.addEventListener('error', function () { log.push(name + ':error'); });
	return e;
}
</script>
<input type=image src=size.svg onload="log.push('good')"><input type=image src=missing.svg onerror="log.push('bad')">
<input type=image src="" onerror="log.push('empty')"><input type=image onerror="log.push('none')">
<iframe id=frame srcdoc="<!DOCTYPE html><input type=image id=in src=size.svg onload='parent.log.push(&quot;frame&quot;)'>"></iframe>
<script>
onload = function () {
	var made = watch(document.createElement('input'), 'made'), steps, at = 0;
	console.log('start ' + log.sort().join(' '));
	steps = [
		['made', function () { made.type = 'image'; made.src = 'size.svg'; }],
		['put in', function () { document.body.appendChild(made); }],
		['same', function () { made.src = 'size.svg'; }],
		['twice', function () { made.src = 'missing.svg'; made.src = 'ratio.svg'; }],
		['missing', function () { made.src = 'missing.svg'; }],
		['empty', function () { made.src = ''; }],
		['removed', function () { made.removeAttribute('src'); }],
		['submit', function () { made.type = 'submit'; made.src = 'size.svg'; }],
		['image', function () { made.type = 'image'; }],
		['image again', function () { made.setAttribute('type', 'image'); }],
		['no type', function () { made.removeAttribute('type'); made.src = 'ratio.svg'; }],
		['frame', function () { document.getElementById('frame').contentDocument.getElementById('in').src = 'ratio.svg'; }]
	];
	(function next() {
		if (at === steps.length) return;
		log = [];
		steps[at][1]();
		log.push('done');
		setTimeout(function () { console.log(steps[at++][0] + ': ' + log.join(' ')); next(); }, 100);
	})();
};
</script>
HTML
cat > "$work/event.want" <<'TEXT'
start bad empty frame good
made: done made:load
put in: done
same: done made:load
twice: done made:load
missing: done made:error
empty: done made:error
removed: done
submit: done
image: done made:load
image again: done
no type: done
frame: done frame
TEXT
timeout 60 "$browser" --run "$work/event.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/event.out"
if diff "$work/event.want" "$work/event.out"; then echo "PASS event"; else echo "FAIL event"; status=1; fi

# What is painted: the whole picture and nothing around it, and one fitted into a taller box.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff}input{position:absolute;left:0}</style>
<input type=image src=size.svg style="top:0"><input type=image src=size.svg style="top:30px;height:40px;width:40px;object-fit:contain">
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=100 --height=80 "$work/paint.html" || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 80 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
blue, white = (0, 0, 204), (255, 255, 255)
want = {(1, 1): blue, (20, 10): blue, (38, 18): blue, (42, 10): white, (20, 22): white,
        (20, 34): white, (20, 50): blue, (20, 66): white}
bad = [(p, at(*p)) for p, colour in want.items() if at(*p) != colour]
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

# The place of a click, from the padding edge in whole pixels: a form's entries have that of the last click not canceled.
cat > "$work/place.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}input[type=image]{position:absolute;border:5px solid;padding:3px;width:100px;height:50px}</style>
<form id=f><input type=image name=n id=i src=size.svg style="left:20.5px;top:30.25px">
<input type=image id=turned src=size.svg style="left:200px;top:100px;transform:scale(2);transform-origin:0 0"></form>
<script>
var f = document.getElementById('f'), i = document.getElementById('i'), turned = document.getElementById('turned');
function show(name, button) {
	console.log(name + ' ' + Array.from(new FormData(f, button || i)).map(function (e) { return e[0] + '=' + e[1]; }).join('&'));
}
function click(button, x, y) { button.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, clientX: x, clientY: y })); }
function stop(e) { e.preventDefault(); }
f.addEventListener('submit', function (e) { show('submit', e.submitter); e.preventDefault(); });
show('none');
click(i, 60.7, 70.9);
click(i, 1, 2);
i.dispatchEvent(new Event('click', { bubbles: true, cancelable: true }));
f.requestSubmit(i);
i.addEventListener('click', stop);
click(i, 90, 60);
show('canceled');
i.removeEventListener('click', stop);
i.click();
click(turned, 230, 150);
show('other');
</script>
HTML
cat > "$work/place.want" <<'TEXT'
none n.x=0&n.y=0
submit n.x=35&n.y=36
submit n.x=-25&n.y=-33
submit n.x=-25&n.y=-33
canceled n.x=-25&n.y=-33
submit n.x=0&n.y=0
submit x=10&y=20
other n.x=0&n.y=0
submit n.x=52&n.y=31
TEXT
timeout 60 "$browser" --run --threads --settle-ms=300 --click=77,66 "$work/place.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/place.out"
if diff "$work/place.want" "$work/place.out"; then echo "PASS place"; else echo "FAIL place"; status=1; fi

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
