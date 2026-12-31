#!/bin/sh
# Checks a video and an audio whose source is the object URL of a Blob or a
# File: their events, size and duration, a seek, that a canvas may read the
# picture back, that a URL revoked once the media is loading does no harm and
# one revoked before does fail, that an empty Blob and one that is no media
# fail, that a policy without blob: refuses it, and that srcObject takes no
# Blob.
# Last line: browser-media-blob-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-blob-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-blob}
name=browser-media-blob-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg > /dev/null || { echo "$name: FAIL (ffmpeg)"; exit 1; }
mkdir -p "$work" || exit 1

# Two seconds of a white video, and of a tone; both are put into the page's script.
ffmpeg -v error -y -f lavfi -i color=white:size=320x240:rate=10 -t 2 -pix_fmt yuv420p -c:v libx264 "$work/v.mp4" < /dev/null || exit 1
ffmpeg -v error -y -f lavfi -i sine=440:sample_rate=8000 -t 2 "$work/a.wav" < /dev/null || exit 1
{
	printf "var MP4 = '%s';\n" "$(base64 -w 0 "$work/v.mp4")"
	printf "var WAV = '%s';\n" "$(base64 -w 0 "$work/a.wav")"
} > "$work/data.js"

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><div id="host"></div><script src="data.js"></script>
<script>
function bytes(text) { return Uint8Array.from(atob(text), function (c) { return c.charCodeAt(0); }); }
function url(parts, type) { return URL.createObjectURL(new Blob(parts, { type: type })); }
function wait(target, types) {
	return new Promise(function (resolve) {
		types.forEach(function (type) { target.addEventListener(type, function () { resolve(type); }, { once: true }); });
		setTimeout(function () { resolve('timeout'); }, 4000);
	});
}
async function load(label, element, source) {
	var type;
	element.src = source;
	type = await wait(element, ['canplaythrough', 'error']);
	console.log('RES ' + label + ' ' + type + ' ' + element.networkState + ' ' + (element.videoWidth | 0) + 'x' + (element.videoHeight | 0) + ' ' +
	    Math.round(element.duration) + ' ' + (element.error ? element.error.code : 0) + ' ' + (element.currentSrc === source));
}
(async function () {
	var mp4 = bytes(MP4), wav = bytes(WAV), video = document.createElement('video'), canvas = document.createElement('canvas');
	var source = url([mp4], 'video/mp4'), context, other;
	await load('video', video, source);
	URL.revokeObjectURL(source);
	video.currentTime = 1;
	console.log('RES seek ' + await wait(video, ['seeked']) + ' ' + video.currentTime);
	context = canvas.getContext('2d');
	context.drawImage(video, 0, 0);
	try { console.log('RES pixel ' + (context.getImageData(9, 9, 1, 1).data[0] > 200)); } catch (e) { console.log('RES pixel ' + e.name); }
	await load('revoked', document.createElement('video'), source);
	await load('file', document.createElement('video'), URL.createObjectURL(new File([mp4], 'v.mp4')));
	await load('audio', new Audio(), url([wav], 'audio/wav'));
	await load('empty', document.createElement('video'), url([], 'video/mp4'));
	await load('broken', document.createElement('video'), url(['no media here'], 'video/mp4'));
	host.innerHTML = '<video><source src="' + url(['x'], '') + '"><source src="' + url([mp4], '') + '" type="video/mp4"></video>';
	other = host.firstChild;
	console.log('RES source ' + await wait(other, ['canplaythrough']) + ' ' + other.videoWidth);
	try { other.srcObject = new Blob([mp4]); console.log('RES object taken'); } catch (e) { console.log('RES object ' + e.name + ' ' + other.srcObject); }
})();
</script>
PAGE
cat > "$work/csp.html" <<'PAGE'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="media-src 'self'"><script src="data.js"></script>
<script>
document.addEventListener('securitypolicyviolation', function (e) { console.log('RES violation ' + e.effectiveDirective + ' ' + e.blockedURI); });
var video = document.createElement('video');
video.onerror = function () { console.log('RES refused ' + video.error.code); };
video.src = URL.createObjectURL(new Blob([Uint8Array.from(atob(MP4), function (c) { return c.charCodeAt(0); })]));
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES video canplaythrough 1 320x240 2 0 true
RES seek seeked 1
RES pixel true
RES revoked error 3 0x0 NaN 4 true
RES file canplaythrough 1 320x240 2 0 true
RES audio canplaythrough 1 0x0 2 0 true
RES empty error 3 0x0 NaN 4 true
RES broken error 3 0x0 NaN 4 true
RES source canplaythrough 320
RES object TypeError null
RES refused 4
RES violation media-src blob
WANT

# Runs both pages and compares what they told.
timeout 100 "$browser" --run --threads --settle-ms=9000 --output="$work/page.ppm" "$work/page.html" 2>&1 | grep '^.*RES ' | sed 's/^.*RES /RES /' > "$work/got.txt"
timeout 60 "$browser" --run --threads --settle-ms=2000 --output="$work/csp.ppm" "$work/csp.html" 2>&1 | grep 'RES ' | sed 's/^.*RES /RES /' | sort >> "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
