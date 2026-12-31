#!/bin/sh
# Checks the keyframes a script gives as an object of value lists by property
# (Element.animate, KeyframeEffect and setKeyframes): the easing, the offset
# and the composite, as one value or as a list, reach the keyframes and the
# values the animation shows.
# Last line: browser-keyframes-indexed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-indexed-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-keyframes-indexed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-keyframes-indexed.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>property-indexed keyframes</title>
<body>
<div id="box">box</div>
<script>
var box = document.getElementById('box'), failed = 0, effect;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}

/* The opacity (or another property) a second's animation shows at each time. */
function shown(keyframes, times, property) {
	return times.map(function (time) {
		var animation = box.animate(keyframes, 1000), value;
		animation.pause();
		animation.currentTime = time;
		value = getComputedStyle(box)[property || 'opacity'];
		animation.cancel();
		return value;
	}).join(' ');
}
function frames(made) {
	return made.getKeyframes().map(function (frame) { return [frame.offset, frame.computedOffset, frame.easing, frame.composite].join('/'); }).join(' ');
}
function thrown(keyframes) {
	try { box.animate(keyframes, 1000).cancel(); } catch (error) { return error.name; }
	return 'none';
}

/* One easing is every keyframe's. */
check('easing-keyword', shown({ opacity: [0, 1], easing: 'ease-in' }, [0, 300, 700]), '0 0.129577 0.554814');
check('easing-bezier', shown({ opacity: [0, 1], easing: 'cubic-bezier(0.1, 0.7, 1, 0.1)' }, [300]), '0.369156');
check('easing-steps', shown({ opacity: [0, 1], easing: 'steps(4)' }, [300]), '0.25');
check('easing-color', shown({ color: ['#000000', '#c86432'], easing: 'steps(2)' }, [600], 'color'), 'rgb(100, 50, 25)');
check('easing-none', shown({ opacity: [0, 1] }, [300]), '0.3');

/* A list of easings is given to the keyframes in order, and repeats; an empty one is linear. */
check('easing-list', shown({ opacity: [0, 1, 0], easing: ['linear', 'ease-in'] }, [250, 700]), '0.5 0.785139');
check('easing-repeat', shown({ opacity: [0, 1, 0.2, 0.6], easing: ['steps(2)', 'ease'] }, [100, 300, 700, 999]), '0 0.5 0.2 0.4');
check('easing-empty', shown({ opacity: [0, 1], easing: [] }, [300]), '0.3');
check('easing-bad', thrown({ opacity: [0, 1], easing: 'nope' }), 'TypeError');
check('easing-bad-list', thrown({ opacity: [0, 1], easing: ['ease', ''] }), 'TypeError');

/* The offsets and the composites. */
check('offset-list', shown({ opacity: [0, 1, 0.5], offset: [0, 0.2] }, [100, 300]), '0.5 0.9375');
check('offset-null', shown({ opacity: [0, 1, 0.3], offset: [null, 0.7] }, [300, 700]), '0.428571 1');
check('offset-one', shown({ opacity: [0, 1], offset: 0.4 }, [0, 100, 500]), '1 0.75 0.166667');
box.style.opacity = '0.5';
check('composite', shown({ opacity: [0, 0.25], composite: 'add' }, [0, 500]), '0.5 0.625');
box.style.opacity = '';

/* The keyframes read back: those of one offset are one, and a copy and setKeyframes keep them. */
effect = new KeyframeEffect(box, { opacity: [0, 1], width: ['10px', '20px', '90px'], easing: 'ease', composite: ['add', 'replace'] }, 1000);
check('frames', frames(effect), '/0/ease/add /0.5/ease/replace /1/ease/add');
check('frames-merged', JSON.stringify(effect.getKeyframes().map(function (frame) { return [frame.opacity, frame.width]; })), '[["0","10px"],[null,"20px"],["1","90px"]]');
check('frames-copy', frames(new KeyframeEffect(effect)), frames(effect));
effect.setKeyframes({ opacity: [1, 0], easing: 'ease-out' });
check('frames-set', frames(effect), '/0/ease-out/auto /1/ease-out/auto');
effect.setKeyframes({ opacity: 0.2 });
check('frames-single', frames(effect), '/1/linear/auto');
console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
</script>
HTML

timeout 60 "$browser" --run "$work/test.html" > "$work/out.txt" 2>&1
grep FAIL "$work/out.txt"
if grep -q 'RESULT PASS' "$work/out.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
