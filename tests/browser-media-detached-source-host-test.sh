#!/bin/sh
# Checks a video and an audio outside the document's tree whose resource comes
# from <source> children or from markup: put in by appendChild, innerHTML and
# insertAdjacentHTML, a source given its src after, a source taken out before
# the choice, and a src attribute that goes before the children.
# Last line: browser-media-detached-source-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-detached-source-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-detached-source}
name=browser-media-detached-source-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg > /dev/null || { echo "$name: FAIL (ffmpeg)"; exit 1; }
mkdir -p "$work" || exit 1

# One second of a white video, and of a tone.
ffmpeg -v error -y -f lavfi -i color=white:size=320x240:rate=10 -t 1 -pix_fmt yuv420p -c:v libx264 "$work/v.mp4" < /dev/null || exit 1
ffmpeg -v error -y -f lavfi -i sine=440:sample_rate=8000 -t 1 "$work/a.wav" < /dev/null || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><div id="host"></div>
<script>
function make(tag, src) { var e = document.createElement(tag); if (src) e.src = src; return e; }
function tell(label, element) {
	return new Promise(function (resolve) {
		var types = [];
		['loadstart', 'loadedmetadata', 'error'].forEach(function (type) { element.addEventListener(type, function () { types.push(type); }); });
		setTimeout(function () { console.log('RES ' + label + ' ' + types + ' ' + element.networkState); resolve(); }, 700);
	});
}
(async function () {
	var video, source;
	video = make('video'); video.appendChild(make('source', 'v.mp4')); await tell('append', video);
	video = make('video'); video.innerHTML = '<source src="v.mp4">'; await tell('markup', video);
	video = make('video'); video.insertAdjacentHTML('beforeend', '<source src="v.mp4">'); await tell('adjacent', video);
	video = make('audio'); video.append(make('source', 'a.wav')); await tell('audio', video);
	source = make('div'); source.innerHTML = '<video src="v.mp4"></video>'; await tell('attribute', source.firstChild);
	source = make('div'); source.innerHTML = '<video><source src="v.mp4"></video>'; await tell('child', source.firstChild);
	video = make('video'); source = make('source'); video.append(source); source.src = 'v.mp4'; await tell('later', video);
	video = make('video'); source = make('source', 'v.mp4'); video.append(source); source.remove(); await tell('removed', video);
	video = make('video', 'none.mp4'); video.append(make('source', 'v.mp4')); await tell('both', video);
	video = make('video'); video.append(make('source', 'v.mp4')); host.append(video); await tell('attached', video);
	video = make('video'); await tell('empty', video);
})();
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES append loadstart,loadedmetadata 1
RES markup loadstart,loadedmetadata 1
RES adjacent loadstart,loadedmetadata 1
RES audio loadstart,loadedmetadata 1
RES attribute loadstart,loadedmetadata 1
RES child loadstart,loadedmetadata 1
RES later loadstart,loadedmetadata 1
RES removed  0
RES both loadstart,error 3
RES attached loadstart,loadedmetadata 1
RES empty  0
WANT

# Runs the page and compares what it told.
timeout 100 "$browser" --run --threads --settle-ms=10000 --output="$work/page.ppm" "$work/page.html" 2>&1 | grep 'RES ' | sed 's/^.*RES /RES /' > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
