#!/bin/sh
# Checks the JPEG a canvas is exported as (toDataURL, toBlob, convertToBlob):
# which types and qualities give it, its tables and sampling, how close it
# decodes to the canvas, and the ends of the sizes; and the encoder itself at
# its limits and with failing allocations, under AddressSanitizer and
# UndefinedBehaviorSanitizer.
# Last line: browser-canvas-jpeg-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-jpeg-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-jpeg}
name=browser-canvas-jpeg-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
build=$(dirname -- "$(dirname -- "$browser")")
mkdir -p "$work" || exit 1
failed=0

# The encoder alone, decoded back with the tree's libjpeg.
sources="userland/desktop/libbrowser"
flags="-std=gnu17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$sources"
if ${CC:-cc} $flags -Drealloc=test_realloc -c $sources/base/buffer.c -o "$work/buffer.o" &&
   ${CC:-cc} $flags -c $sources/base/utf.c -o "$work/utf.o" &&
   ${CC:-cc} $flags -c $sources/image/jpeg-encode.c -o "$work/jpeg-encode.o" &&
   ${CC:-cc} $flags -I"$build/include" tests/browser-canvas-jpeg-host-test.c "$work/buffer.o" "$work/utf.o" "$work/jpeg-encode.o" \
	-L"$build/lib" -ljpeg -Wl,-rpath,"$build/lib" -o "$work/encoder"; then
	timeout 300 "$work/encoder" > "$work/encoder.out" 2>&1 || failed=1
	cat "$work/encoder.out"
else
	echo "FAIL encoder build"
	failed=1
fi

cat > "$work/canvas-jpeg.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>canvas JPEG</title>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (!ok) {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}
function make(w, h, paint) {
	var c = document.createElement('canvas');
	c.width = w;
	c.height = h;
	if (paint) paint(c.getContext('2d'), w, h);
	return c;
}
function gradient(x, w, h) {
	var g = x.createLinearGradient(0, 0, w, h);
	g.addColorStop(0, 'red');
	g.addColorStop(.5, 'lime');
	g.addColorStop(1, 'blue');
	x.fillStyle = g;
	x.fillRect(0, 0, w, h);
}
function fill(x, w, h, pixel) {
	var image = x.createImageData(w, h);
	for (var j = 0; j < h; j++) {
		for (var i = 0; i < w; i++) {
			var rgb = pixel(i, j, w, h), at = (j * w + i) * 4;
			image.data[at] = rgb[0];
			image.data[at + 1] = rgb[1];
			image.data[at + 2] = rgb[2];
			image.data[at + 3] = 255;
		}
	}
	x.putImageData(image, 0, 0);
}
function ramp(i, j, w, h) {
	var v = Math.floor(20 + 180 * (i + j) / (w + h));
	return [v + 30, v, v];
}
function bytes(url) {
	var s = atob(url.slice(url.indexOf(',') + 1));
	return Uint8Array.from(s, function (c) { return c.charCodeAt(0); });
}
function hex(a) {
	return Array.from(a, function (b) { return b.toString(16).padStart(2, '0'); }).join('');
}
function segments(u) {
	var i = 2, tables = [], frame = '';
	while (i < u.length) {
		var marker = u[i + 1], length = u[i + 2] * 256 + u[i + 3];
		var payload = u.subarray(i + 4, i + 2 + length);
		if (marker === 0xdb) tables.push(hex(payload));
		if (marker === 0xc0) frame = hex(payload);
		if (marker === 0xda) break;
		i += 2 + length;
	}
	return { tables: tables, frame: frame, sampling: frame.slice(14, 16) };
}
function kind(u) {
	if (u[0] === 0xff && u[1] === 0xd8 && u[2] === 0xff) return 'image/jpeg';
	if (u[0] === 0x89 && u[1] === 0x50) return 'image/png';
	return 'neither';
}
async function decode(url) {
	var image = new Image();
	image.src = url;
	await image.decode();
	var k = make(image.width, image.height, function (x) { x.drawImage(image, 0, 0); });
	return { width: image.width, height: image.height, data: k.getContext('2d').getImageData(0, 0, image.width, image.height).data };
}
function meanSquare(a, b) {
	var e = 0;
	for (var i = 0; i < a.length; i++) e += (a[i] - b[i]) * (a[i] - b[i]);
	return e / a.length * 4 / 3;
}
function blobOf(canvas, args) {
	return new Promise(function (resolve) { canvas.toBlob.apply(canvas, [resolve].concat(args)); });
}

/* The quantization tables (the number, then the steps in zigzag order) of each quality, as Chromium writes them. */
var TABLES = {
	0: ['00' + 'ff'.repeat(64), '01' + 'ff'.repeat(64)],
	10: ['0050373c463c32504641465a55505f78c882786e6e78f5afb991c8ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff',
		'01555a5a786978eb8282ebffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff'],
	50: ['00100b0c0e0c0a100e0d0e1211101318281a181616183123251d283a333d3c3933383740485c4e404457453738506d51575f626768673e4d71797064785c656763',
		'011112121815182f1a1a2f634238426363636363636363636363636363636363636363636363636363636363636363636363636363636363636363636363636363'],
	92: ['00030202020202030202020303030304060404040404080606050609080a0a090809090a0c0f0c0a0b0e0b09090d110d0e0f101011100a0c12131210130f101010',
		'0103030304030408040408100b090b1010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010'],
	95: ['000201010101010201010102020202020403020202020504040304060506060605060606070908060709070606080b08090a0a0a0a0a06080b0c0b0a0c090a0a0a',
		'01020202020202050303050a0706070a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a0a'],
	100: ['00' + '01'.repeat(64), '01' + '01'.repeat(64)]
};
/* The frame header of the 40 by 24 picture, its chroma halved and whole. */
var HALVED = '080018002803012200021101031101', WHOLE = '080018002803011100021101031101';

function checkQuality(label, url, quality) {
	var s = segments(bytes(url));
	check(label + ' tables', s.tables.join() === TABLES[quality].join(), s.tables.join());
	check(label + ' frame', s.frame === (quality === 100 ? WHOLE : HALVED), s.frame);
}

(async function () {
	var c = make(40, 24, gradient);
	var o = new OffscreenCanvas(40, 24);
	gradient(o.getContext('2d'), 40, 24);

	/* The type asked for decides the format, by an ASCII case-insensitive match of image/jpeg. */
	var types = [['image/jpeg', 'image/jpeg'], ['IMAGE/JPEG', 'image/jpeg'], ['Image/Jpeg', 'image/jpeg'], ['image/jpg', 'image/png'],
		['image/jpeg;q=1', 'image/png'], [' image/jpeg', 'image/png'], ['image/webp', 'image/png'], ['image/bmp', 'image/png'],
		['', 'image/png'], [null, 'image/png'], [undefined, 'image/png']];
	for (var [type, want] of types) {
		var url = c.toDataURL(type);
		check('toDataURL ' + type, url.startsWith('data:' + want + ';base64,') && kind(bytes(url)) === want, url.slice(0, 30));
		var blob = await blobOf(c, [type]);
		check('toBlob ' + type, blob.type === want && kind(new Uint8Array(await blob.arrayBuffer())) === want, blob.type);
		var converted = await o.convertToBlob(type === undefined ? {} : { type: type });
		check('convertToBlob ' + type, converted.type === want && kind(new Uint8Array(await converted.arrayBuffer())) === want, converted.type);
	}
	check('toDataURL without arguments', c.toDataURL().startsWith('data:image/png;base64,'), c.toDataURL().slice(0, 30));

	/* The quality: a number from 0 to 1, else 0.92; it is not converted. */
	var qualities = [[0, 0], [.004, 0], [.1, 10], [.5, 50], [.92, 92], [.95, 95], [1, 100], [.995, 100], [undefined, 92], [1.5, 92], [-1, 92],
		[NaN, 92], ['0.5', 92], [null, 92], [{}, 92], [{ valueOf: function () { return .1; } }, 92]];
	for (var [quality, level] of qualities)
		checkQuality('toDataURL quality ' + String(typeof quality === 'object' ? JSON.stringify(quality) : quality), c.toDataURL('image/jpeg', quality), level);
	check('quality .925 rounds up to 93', segments(bytes(c.toDataURL('image/jpeg', .925))).tables[0].slice(2, 4) === '02', 'first step');
	check('quality .92 is 92', segments(bytes(c.toDataURL('image/jpeg', .92))).tables[0].slice(2, 4) === '03', 'first step');
	check('quality .994 halves', segments(bytes(c.toDataURL('image/jpeg', .994))).sampling === '22', 'sampling');
	var half = await blobOf(c, ['image/jpeg', .5]);
	check('toBlob quality .5', half.size === bytes(c.toDataURL('image/jpeg', .5)).length, half.size);

	/* convertToBlob: the quality is converted to a number, and without one it is the best. */
	var converts = [[{ type: 'image/jpeg' }, 100], [{ type: 'image/jpeg', quality: .5 }, 50], [{ type: 'image/jpeg', quality: '0.5' }, 50],
		[{ type: 'image/jpeg', quality: 2 }, 92], [{ type: 'image/jpeg', quality: NaN }, 92], [{ type: 'image/jpeg', quality: null }, 0]];
	for (var [options, level] of converts) {
		var made = new Uint8Array(await (await o.convertToBlob(options)).arrayBuffer());
		var s = segments(made);
		check('convertToBlob quality ' + String(options.quality), s.tables.join() === TABLES[level].join() && s.frame === (level === 100 ? WHOLE : HALVED), s.frame);
	}

	/* The arguments are read as WebIDL reads them. */
	var order = [];
	c.toDataURL({ toString: function () { order.push('type'); return 'image/jpeg'; } }, { valueOf: function () { order.push('quality'); return 1; } });
	check('only the type is converted', order.join() === 'type', order.join());
	var thrown = 'nothing';
	try { c.toDataURL(Symbol()); } catch (e) { thrown = e.name; }
	check('toDataURL of a Symbol', thrown === 'TypeError', thrown);
	thrown = 'nothing';
	try { c.toBlob(function () {}, Symbol()); } catch (e) { thrown = e.name; }
	check('toBlob of a Symbol', thrown === 'TypeError', thrown);
	check('lengths', c.toDataURL.length === 0 && c.toBlob.length === 1 && o.convertToBlob.length === 0, c.toDataURL.length + ' ' + c.toBlob.length);

	/* How close a gradient decodes: within 1.3 times Chromium's mean square error. */
	var big = make(200, 100, gradient), source = big.getContext('2d').getImageData(0, 0, 200, 100).data;
	for (var [q, limit] of [[.1, 48.32], [.5, 3.69], [.8, 1.58], [.92, .81], [1, .41]]) {
		var d = await decode(big.toDataURL('image/jpeg', q));
		var e = meanSquare(d.data, source);
		console.log('note gradient quality ' + q + ' error ' + e.toFixed(2));
		check('gradient error at ' + q, d.width === 200 && d.height === 100 && e <= limit * 1.3, e);
	}

	/* Over black: half red is 128,0,0 and a canvas nobody drew on is black. */
	var red = (await decode(make(16, 16, function (x) { x.fillStyle = 'rgba(255,0,0,.5)'; x.fillRect(0, 0, 16, 16); }).toDataURL('image/jpeg', 1))).data;
	check('half red over black', Math.abs(red[0] - 128) <= 2 && red[1] <= 2 && red[2] <= 2 && red[3] === 255, Array.from(red.slice(0, 4)).join());
	var blank = (await decode(make(16, 16).toDataURL('image/jpeg', 1))).data;
	check('blank is black', Array.from(blank.slice(0, 4)).join() === '0,0,0,255', Array.from(blank.slice(0, 4)).join());

	/* The ends of the sizes: the corners come back, and a canvas without area gives nothing. */
	var sides = [0, 1, 7, 8, 9], sizes = [[16, 16], [17, 33], [16384, 1], [1, 16384]];
	sides.forEach(function (w) { sides.forEach(function (h) { sizes.push([w, h]); }); });
	for (var [w, h] of sizes) {
		for (var q of [.5, 1]) {
			var label = w + 'x' + h + ' at ' + q;
			var small = make(w, h);
			if (w > 0 && h > 0) fill(small.getContext('2d'), w, h, ramp);
			var url = small.toDataURL('image/jpeg', q);
			if (w === 0 || h === 0) {
				check(label + ' data URL', url === 'data:,', url.slice(0, 30));
				check(label + ' blob', await blobOf(small, ['image/jpeg', q]) === null, 'a blob');
				continue;
			}
			var back = await decode(url);
			check(label + ' size', back.width === w && back.height === h, back.width + 'x' + back.height);
			var want = small.getContext('2d').getImageData(0, 0, w, h).data;
			for (var corner of [0, w - 1, (h - 1) * w, h * w - 1]) {
				for (var channel = 0; channel < 3; channel++)
					check(label + ' corner ' + corner, Math.abs(back.data[corner * 4 + channel] - want[corner * 4 + channel]) <= 30,
						back.data[corner * 4 + channel] + ' for ' + want[corner * 4 + channel]);
			}
		}
	}

	/* Noise and finest stripes go through the long codes, the runs of sixteen zeros and the 0xff bytes. */
	var seed = 12345;
	var patterns = {
		noise: function () { seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; var a = seed >>> 24; seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; return [a, seed >>> 24, a]; },
		stripes: function (i) { var v = i % 2 ? 255 : 0; return [v, v, v]; },
		checks: function (i, j) { var v = (i + j) % 2 ? 255 : 0; return [v, v, v]; }
	};
	for (var pattern of ['stripes', 'checks', 'noise']) {
		var canvas = make(64, 64, function (x, w, h) { fill(x, w, h, patterns[pattern]); });
		var original = canvas.getContext('2d').getImageData(0, 0, 64, 64).data;
		var file = bytes(canvas.toDataURL('image/jpeg', 1));
		var read = await decode(canvas.toDataURL('image/jpeg', 1));
		var error = meanSquare(read.data, original);
		console.log('note ' + pattern + ' error ' + error.toFixed(2) + ' bytes ' + file.length);
		/* Green of the colored noise is as free as the others, so only the gray ones must be nearly exact. */
		check(pattern + ' error', error < (pattern === 'noise' ? 3 : 2), error);
	}

	/* Sizes past the canvas's limits fail as they did: no data, no blob, an EncodingError. */
	for (var [w, h] of [[16385, 1], [65535, 1], [65536, 1], [1, 65535], [1, 65536], [8193, 8192], [2147483647, 2147483647]]) {
		var huge = make(w, h);
		var url = huge.toDataURL('image/jpeg');
		check(w + 'x' + h + ' data URL', url === 'data:,', url.slice(0, 30));
		check(w + 'x' + h + ' blob', await blobOf(huge, ['image/jpeg']) === null, 'a blob');
		var name = 'nothing';
		try { await new OffscreenCanvas(w, h).convertToBlob({ type: 'image/jpeg' }); } catch (e) { name = e.name; }
		check(w + 'x' + h + ' convertToBlob', name === 'EncodingError', name);
	}
	var name = 'nothing';
	try { await new OffscreenCanvas(0, 5).convertToBlob({ type: 'image/jpeg' }); } catch (e) { name = e.name; }
	check('0x5 convertToBlob', name === 'IndexSizeError', name);
	var largest = await blobOf(make(8192, 8192), ['image/jpeg', .5]);
	check('8192x8192 blob', largest !== null && largest.type === 'image/jpeg' && largest.size > 1000, largest && largest.size);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
})().catch(function (e) { console.log('FAIL exception ' + e.name + ' ' + e.message); });
</script>
HTML

timeout 600 "$browser" --run --settle-ms=20000 "$work/canvas-jpeg.html" > "$work/canvas-jpeg.out" 2>&1
grep -E '^(FAIL|DONE|note) ' "$work/canvas-jpeg.out"
grep -q '^DONE PASS$' "$work/canvas-jpeg.out" || failed=1

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
