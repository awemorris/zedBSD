#!/bin/sh
# Checks the promise the scrolls a script asks for return: when it is fulfilled (at the end of a
# smooth one), what it is rejected with, and scrollIntoViewIfNeeded.
# Last line: browser-scroll-promise-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-promise-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-scroll-promise-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-scroll-promise}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroll promises</title>
<body style="margin:0;height:3000px"><div id="box" style="height:100px;overflow:scroll"><div style="height:900px"><p id="low" style="margin:500px 0 0;height:20px">x</p></div></div>
<script>
const say = (name, good) => console.log('CHECK ' + (good ? 'ok ' : 'FAIL ') + name);
const failed = promise => promise.then(() => false, error => error instanceof TypeError);
(async () => {
	let turns = 0;
	const at = scrollTo(0, 40);
	say('a promise', at instanceof Promise && scrollTo.name === 'scrollTo' && scrollTo.length === 0);
	say('the scroll is done at once', scrollY === 40);
	Promise.resolve().then(() => turns++);
	say('what it gives', JSON.stringify(await at) === '{"interrupted":false}' && turns === 1);
	await scrollTo(0, 40);
	say('one that moves nothing ends', true);
	say('a number alone', await failed(scroll(1)));
	say('a wrong behavior', await failed(scrollBy({ behavior: 'fast' })));
	say('a wrong this', await failed(box.scrollTo.call({}, 0, 0)));
	say('no throw of a detached element', await document.createElement('p').scrollTo(0, 1) !== undefined);
	const smooth = box.scrollTo({ top: 300, behavior: 'smooth' });
	say('a smooth one has not moved', box.scrollTop < 300);
	scrollTo(0, 0);
	await smooth;
	say('it is there at its end', box.scrollTop === 300);
	await box.scrollTo({ top: 300, behavior: 'smooth' });
	say('a smooth one with no way to go ends', true);
	await low.scrollIntoView({ behavior: 'smooth' });
	say('a smooth reveal is there', box.scrollTop === 500);
	box.scrollTop = 0;
	say('no promise', low.scrollIntoViewIfNeeded() === undefined);
	say('the middle', box.scrollTop === 460);
	box.scrollTop = 450;
	low.scrollIntoViewIfNeeded();
	say('nothing moves for one in view', box.scrollTop === 450);
	box.scrollTop = 0;
	low.scrollIntoViewIfNeeded(false);
	say('the nearest edge', box.scrollTop === 420);
	say('done', true);
})();
</script>
HTML
timeout 60 "$browser" --run --settle-ms=6000 "$work/page.html" > "$work/out" 2>&1
grep -o 'CHECK .*' "$work/out"
if grep -q 'CHECK ok done' "$work/out" && ! grep -q 'CHECK FAIL' "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
