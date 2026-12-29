#!/bin/sh
# Checks drawing on an OffscreenCanvas in a dedicated worker: the same script
# gives the same pixels there as in the page, an ImageBitmap goes both ways
# between them (copied, or transferred and then without a size at its sender),
# an OffscreenCanvas without a context is transferred to the worker (not copied,
# and not with a context), and the worker's global has a font face set.
# Last line: browser-worker-offscreen-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-offscreen-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-worker-offscreen}
name=browser-worker-offscreen-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'EOT'
<!DOCTYPE html>
<script>
// Drawn the same way in the page and in the worker.
function draw() {
	var c = new OffscreenCanvas(64, 48), x = c.getContext('2d'), g, data, i, hash = 0x811c9dc5;
	g = x.createLinearGradient(0, 0, 64, 0);
	g.addColorStop(0, '#f00');
	g.addColorStop(1, '#00f');
	x.fillStyle = g;
	x.fillRect(0, 0, 64, 48);
	x.fillStyle = 'rgba(0, 255, 0, 0.5)';
	x.beginPath();
	x.arc(20, 20, 12.5, 0, 5);
	x.fill();
	x.strokeStyle = '#fff';
	x.lineWidth = 2.5;
	x.strokeRect(30.5, 10.5, 25, 17);
	x.fillStyle = '#000';
	x.font = '14px sans-serif';
	x.fillText('Ab 12', 4, 40);
	data = x.getImageData(0, 0, 64, 48).data;
	for (i = 0; i < data.length; i++)
		hash = ((hash ^ data[i]) * 16777619) >>> 0;
	return { canvas: c, hash: hash };
}
var worker_source = draw.toString() + `
function pixel(bitmap) {
	var c = new OffscreenCanvas(bitmap.width, bitmap.height), x = c.getContext('2d');
	x.drawImage(bitmap, 0, 0);
	return Array.from(x.getImageData(1, 1, 1, 1).data).join();
}
onmessage = function (e) {
	var d = e.data, made;
	if (d.what === 'draw') {
		made = draw();
		var picture = made.canvas.transferToImageBitmap();
		postMessage({ what: 'drawn', hash: made.hash, picture: picture }, [picture]);
		postMessage({ what: 'left', width: picture.width });
	} else if (d.what === 'take') {
		postMessage({ what: 'took', width: d.picture.width, pixel: pixel(d.picture), tag: d.tag });
	} else if (d.what === 'canvas') {
		var x = d.canvas.getContext('2d');
		x.fillStyle = '#0f0';
		x.fillRect(0, 0, 4, 4);
		postMessage({ what: 'canvas', width: d.canvas.width, height: d.canvas.height, pixel: Array.from(x.getImageData(1, 1, 1, 1).data).join() });
	}
};
postMessage({ what: 'global', fonts: typeof fonts + ' ' + (fonts === self.fonts) + ' ' + typeof FontFace, same: fonts.check('12px serif') });
fonts.ready.then(function () { postMessage({ what: 'ready' }); });
`;
var results = {}, order = [];
function note(key, value) { results[key] = value; console.log('RES ' + key + ' ' + value); }
function err(f) { try { f(); return 'sent'; } catch (e) { return e.name; } }
var worker = new Worker(URL.createObjectURL(new Blob([worker_source], { type: 'text/javascript' })));
var here = draw();
var red = new OffscreenCanvas(3, 2), rx = red.getContext('2d');
rx.fillStyle = '#f00';
rx.fillRect(0, 0, 3, 2);
var copied = red.transferToImageBitmap();
rx.fillStyle = '#f00';
rx.fillRect(0, 0, 3, 2);
var moved = red.transferToImageBitmap();
var empty = new OffscreenCanvas(5, 7);
var bound = new OffscreenCanvas(2, 2);
bound.getContext('2d');
worker.onmessage = function (e) {
	var d = e.data, x;
	if (d.what === 'global') {
		note('global', d.fonts + ' ' + d.same);
	} else if (d.what === 'ready') {
		note('ready', 'yes');
	} else if (d.what === 'drawn') {
		note('same-pixels', d.hash === here.hash);
		x = new OffscreenCanvas(64, 48).getContext('2d');
		x.drawImage(d.picture, 0, 0);
		var data = x.getImageData(0, 0, 64, 48).data, i, hash = 0x811c9dc5;
		for (i = 0; i < data.length; i++)
			hash = ((hash ^ data[i]) * 16777619) >>> 0;
		note('picture-back', (hash === here.hash) + ' ' + d.picture.width + 'x' + d.picture.height + ' ' + Object.prototype.toString.call(d.picture));
	} else if (d.what === 'left') {
		note('worker-detached', d.width);
	} else if (d.what === 'took') {
		note('took-' + d.tag, d.width + ' ' + d.pixel);
	} else if (d.what === 'canvas') {
		note('canvas', d.width + 'x' + d.height + ' ' + d.pixel);
	}
};
worker.postMessage({ what: 'draw' });
worker.postMessage({ what: 'take', picture: copied, tag: 'copy' });
note('kept-after-copy', copied.width);
worker.postMessage({ what: 'take', picture: moved, tag: 'move' }, [moved]);
note('gone-after-move', moved.width);
note('closed', err(function () { worker.postMessage(moved); }));
note('unlisted-canvas', err(function () { worker.postMessage({ c: empty }); }));
note('bound-canvas', err(function () { worker.postMessage({ c: bound }, [bound]); }));
worker.postMessage({ what: 'canvas', canvas: empty }, [empty]);
note('canvas-gone', empty.width + 'x' + empty.height);
note('clone-bitmap', structuredClone(copied).width);
</script>
EOT
BROWSER_WORKER=1 timeout 120 "$browser" --run --async --threads --settle-ms=3000 --width=400 --height=300 "file://$work/page.html" > "$work/page.out" 2>&1
status=$?
failed=0
expect() {
	line=$(grep "^RES $1 " "$work/page.out" | head -n 1)
	if [ "$line" != "RES $1 $2" ]; then
		echo "$1: expected '$2', got '${line#RES $1 }'"
		failed=1
	fi
}
expect global 'object true function true'
expect ready yes
expect same-pixels true
expect picture-back 'true 64x48 [object ImageBitmap]'
expect worker-detached 0
expect kept-after-copy 3
expect gone-after-move 0
expect closed DataCloneError
expect unlisted-canvas DataCloneError
expect bound-canvas InvalidStateError
expect canvas-gone '0x0'
expect took-copy '3 255,0,0,255'
expect took-move '3 255,0,0,255'
expect canvas '5x7 0,255,0,255'
expect clone-bitmap 3
[ "$status" -eq 0 ] || { echo "exit $status"; failed=1; }
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
head -n 20 "$work/page.out"
echo "$name: FAIL"
exit 1
