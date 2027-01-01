#!/bin/sh
# Checks on the Linux host how the media of a page with iframes are found
# (page/media.c): a <video> of the page, of an iframe's document, of the
# document that took its place and of an iframe inside it starts whenever it
# comes, and the page's own elements are not all looked at again at each
# layout because one of them is an iframe.
# Last line: browser-media-frame-walk-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-frame-walk-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-frame-walk}
name=browser-media-frame-walk-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Each video tells the page when it starts to load; its source need not exist.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><body><script>
var told = [];
function note(what) { told.push(what); }
function video(what, up) { return '<video src="none.mp4" onloadstart="' + up + 'note(\'' + what + '\')"></video>'; }
function wait() { return new Promise(function (resolve) { setTimeout(resolve, 300); }); }
function frame(content) {
	var made = document.createElement('iframe');
	made.srcdoc = content;
	document.body.append(made);
	return made;
}
async function step(what, act) {
	told = [];
	act();
	await wait();
	console.log('RES ' + what + ': ' + (told.join(' ') || 'none'));
}
onload = async function () {
	var first, second, holder;
	holder = document.createElement('div');
	document.body.append(holder);
	await step('no iframe', function () { holder.innerHTML = video('own', ''); });
	await step('empty iframe', function () { first = frame('<p>text</p>'); });
	await step('nothing new', function () { holder.style.width = '50px'; });
	await step('iframe with one', function () { second = frame(video('shown', 'parent.')); });
	await step('into the first iframe', function () { first.contentDocument.body.innerHTML = video('later', 'parent.'); });
	await step('another document', function () { first.srcdoc = video('replaced', 'parent.'); });
	await step('iframe in an iframe', function () {
		second.contentDocument.body.innerHTML = '<iframe srcdoc="' + video('nested', 'parent.parent.').replace(/"/g, '&quot;') + '"></iframe>';
	});
	await step('own again', function () { holder.innerHTML = video('newer', ''); });
	await step('iframe moved', function () { second.remove(); holder.append(second); second.srcdoc = video('moved', 'parent.'); });
	await step('iframes gone', function () { first.remove(); second.remove(); });
	await step('own after them', function () { holder.innerHTML = video('last', ''); });
};
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES no iframe: own
RES empty iframe: none
RES nothing new: none
RES iframe with one: shown
RES into the first iframe: later
RES another document: replaced
RES iframe in an iframe: nested
RES own again: newer
RES iframe moved: moved
RES iframes gone: none
RES own after them: last
WANT

# The page with its iframes on its own thread and on theirs.
for threads in "" --threads; do
	timeout 100 "$browser" --run $threads --settle-ms=6000 --output="$work/page.ppm" "$work/page.html" 2>&1 | grep 'RES ' | sed 's/^.*RES /RES /' > "$work/got.txt"
	if diff "$work/want.txt" "$work/got.txt"; then
		echo "PASS media ${threads:-plain}"
	else
		echo "FAIL media ${threads:-plain}"
		status=1
	fi
done

# A page of 80,000 elements that a script lays out 3000 times, without and with an iframe; the page's clock stands still
# while a script runs, so the whole run is timed.
for kind in without with; do
	{
		echo '<!DOCTYPE html><div id="box" style="position: absolute; width: 10px; height: 10px"></div><div id="host"></div>'
		[ "$kind" = without ] || echo '<iframe></iframe>'
		cat <<'PAGE'
<script>
var box = document.getElementById('box'), sum = 0, i;
document.getElementById('host').innerHTML = ('<div style="display: none">' + '<b></b>'.repeat(200) + '</div>').repeat(400);
setTimeout(function () {
	for (i = 0; i < 3000; i++) {
		box.style.width = (10 + i % 2) + 'px';
		sum += box.offsetWidth;
	}
	console.log('RES ' + sum);
}, 300);
</script>
PAGE
	} > "$work/large-$kind.html"
	began=$(date +%s%3N)
	got=$(timeout 100 "$browser" --run --settle-ms=500 --output="$work/large.ppm" "$work/large-$kind.html" 2>&1 | grep -o 'RES .*')
	took=$(($(date +%s%3N) - began))
	echo "large page $kind an iframe: $took ms, $got"
	if [ "$got" != "RES 31500" ]; then
		echo "FAIL large $kind"
		status=1
	fi
	[ "$kind" = with ] || alone=$took
done

# The iframe may cost a little, but not a walk of the page at each layout.
if [ "$took" -lt $((alone * 3 + 1000)) ]; then
	echo "PASS large"
else
	echo "FAIL large: the iframe makes each layout slow"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
