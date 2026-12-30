#!/bin/sh
# # Checks that while an animation runs without an end, the events of the other
# # animations and transitions come as they begin, repeat, end, stop and start
# # again, a pseudo-element's and one inside an svg among them.
# Last line: browser-animation-events-while-turning-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-events-while-turning-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-animation-events-while-turning.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-animation-events-while-turning-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
@keyframes turn{to{transform:rotate(1turn)}}
@keyframes fade{from{opacity:0}}
div{width:20px;height:20px;background:#08f}
#spin{animation:turn 1s linear infinite}
.fade{animation:fade 200ms linear}
.long{animation:fade 100ms linear 3}
.stop{animation:turn 60s linear}
#move{transition:opacity 150ms linear}
</style><div id="spin"></div><div id="a"></div><div id="b"></div><div id="c"></div><div id="move"></div><p id="box"></p><script>
const seen = [], check = (name, got, want) => console.log((got === want ? 'PASS ' : 'FAIL ') + name + (got === want ? '' : ': ' + got + ' not ' + want));
for (const type of ['animationstart', 'animationiteration', 'animationend', 'animationcancel', 'transitionrun', 'transitionstart', 'transitionend', 'transitioncancel'])
	addEventListener(type, e => { if (e.target.id !== 'spin') seen.push(e.target.id + ' ' + type.replace(/^(animation|transition)/, (all) => all[0] + '-') + e.pseudoElement); });
const wait = ms => new Promise(go => setTimeout(go, ms));
const step = async (name, act, ms, want) => { seen.length = 0; act(); await wait(ms); check(name, seen.join(), want); };
onload = async () => {
	// Many frames of the one that turns go by before each step.
	await wait(300);
	await step('one that starts and ends', () => { a.className = 'fade'; }, 500, 'a a-start,a a-end');
	await step('one that repeats', () => { b.className = 'long'; }, 700, 'b a-start,b a-iteration,b a-iteration,b a-end');
	await step('one that starts', () => { c.className = 'stop'; }, 200, 'c a-start');
	await step('one paused, and going on', () => { c.style.animationPlayState = 'paused'; setTimeout(() => { c.style.animationPlayState = ''; }, 100); }, 250, '');
	await step('one no longer shown', () => { c.style.display = 'none'; }, 200, 'c a-cancel');
	await step('shown again', () => { c.style.display = ''; }, 200, 'c a-start');
	await step('one out of the document', () => { c.remove(); }, 200, '');
	await step('a transition', () => { move.style.opacity = '.5'; }, 500, 'move t-run,move t-start,move t-end');
	await step('a transition turned back', () => { move.style.opacity = '1'; setTimeout(() => { move.style.opacity = '.5'; }, 60); }, 500, 'move t-run,move t-start,move t-cancel,move t-run,move t-start,move t-end');
	await step('one in an element added', () => { box.innerHTML = '<svg id="s" width="20" height="20"><rect id="r" class="fade" width="9" height="9"/></svg>'; }, 500, 'r a-start,r a-end');
	await step('the one that turns still does', () => { const first = getComputedStyle(spin).transform; setTimeout(() => { if (getComputedStyle(spin).transform !== first) seen.push('turned'); }, 110); }, 200, 'turned');
	console.log('done');
};
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600  --threads --settle-ms=8000 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
