#!/bin/sh
# Checks an <img> of a damaged PNG: one cut short or damaged after its pixels
# began loads and shows the rows before that, one without pixels fails, and
# createImageBitmap() takes only a whole one.
# Last line: browser-png-partial-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-png-partial-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-png-partial}
name=browser-png-partial-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat >"$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>damaged PNG</title>
<script>
var W = 40, H = 30, failures = 0, asked = 0, picture, file;

function check(name, got, want) {
  asked++;
  if (got === want) return;
  failures++;
  console.log('FAIL: ' + name + ': ' + got + ', not ' + want);
}

// The pixels of a picture drawn on a cleared canvas.
function pixels(image) {
  var c = document.createElement('canvas'), k = c.getContext('2d');
  c.width = W;
  c.height = H;
  k.drawImage(image, 0, 0);
  return k.getImageData(0, 0, W, H).data;
}

// How many of the first rows are the whole picture's, and whether every row after the next is clear.
function shown(image) {
  var d = pixels(image), row, i, rows = 0, clear = true;
  for (row = 0; row < H && rows === row; row++) {
    for (i = row * W * 4; i < (row + 1) * W * 4 && d[i] === picture[i]; i++) { }
    if (i === (row + 1) * W * 4) rows++;
  }
  for (i = (rows + 1) * W * 4; i < d.length; i++) if (d[i]) clear = false;
  return [rows, clear];
}

// Loads bytes as an <img> and as an ImageBitmap: [event, size, decode(), rows, clear, bitmap].
function load(bytes) {
  var image = new Image(), blob = new Blob([bytes], { type: 'image/png' }), out = [];
  return new Promise(function (done) {
    image.onload = function () { done('load'); };
    image.onerror = function () { done('error'); };
    image.src = URL.createObjectURL(blob);
  }).then(function (event) {
    out.push(event, image.naturalWidth + 'x' + image.naturalHeight);
    return image.decode().then(function () { return 'decoded'; }, function (e) { return e.name; });
  }).then(function (decoded) {
    out.push(decoded);
    out.push.apply(out, out[0] === 'load' ? shown(image) : [0, true]);
    return createImageBitmap(blob).then(function () { return 'bitmap'; }, function (e) { return e.name; });
  }).then(function (bitmap) { out.push(bitmap); return out; });
}

// The whole file, from a canvas of noise.
function make() {
  var c = document.createElement('canvas'), k = c.getContext('2d'), d, i, seed = 7, text;
  c.width = W;
  c.height = H;
  d = k.createImageData(W, H);
  for (i = 0; i < d.data.length; i++) {
    seed = (seed * 1103515245 + 12345) % 2147483648;
    d.data[i] = i % 4 === 3 ? 255 : seed >> 16;
  }
  k.putImageData(d, 0, 0);
  picture = k.getImageData(0, 0, W, H).data;
  text = atob(c.toDataURL().split(',')[1]);
  file = Uint8Array.from(text, function (x) { return x.charCodeAt(0); });
}

// Where the first IDAT chunk starts.
function pixelsAt() {
  for (var i = 8; i < file.length; i++)
    if (file[i] === 73 && file[i + 1] === 68 && file[i + 2] === 65 && file[i + 3] === 84) return i - 4;
  return -1;
}

make();
load(file).then(function (r) {
  check('whole', r.join(), 'load,40x30,decoded,30,true,bitmap');
  return load(file.slice(0, file.length >> 1));
}).then(function (r) {
  check('half', r.slice(0, 3).join(), 'load,40x30,decoded');
  check('half: some rows', r[3] >= 8 && r[3] <= 15, true);
  check('half: nothing else', r[4], true);
  check('half: bitmap', r[5], 'InvalidStateError');
  return load(file.slice(0, file.length - 12));
}).then(function (r) {
  check('no end', r.join(), 'load,40x30,decoded,30,true,InvalidStateError');
  var changed = file.slice();
  changed[changed.length - 13] ^= 1;
  return load(changed);
}).then(function (r) {
  check('wrong CRC', r.join(), 'load,40x30,decoded,30,true,InvalidStateError');
  return load(file.slice(0, pixelsAt()));
}).then(function (r) {
  check('no pixels', r.join(), 'error,0x0,EncodingError,0,true,InvalidStateError');
  console.log('ENDED ' + asked + ' asked, ' + failures + ' failed');
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=2000 --width=400 --height=300 "$work/page.html" >"$work/out.txt" 2>&1
grep 'FAIL: ' "$work/out.txt"
grep 'ENDED ' "$work/out.txt"
if grep -q 'ENDED 8 asked, 0 failed' "$work/out.txt"; then
    echo "$name: PASS"
else
    echo "$name: FAIL (see $work/out.txt)"
    exit 1
fi
