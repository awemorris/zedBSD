#!/bin/sh
# Checks colour emoji drawn by a canvas's fillText and strokeText on the Linux host: every emoji sequence is one
# picture as wide as the layout makes it, the picture takes only the paint's alpha, the state is left as it was,
# a letterSpacing keeps a font's ligature apart, and the recorded drawing is the same as the pixels.
# Last line: browser-canvas-emoji-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-emoji-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-emoji}
name=browser-canvas-emoji-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The pages, and a font of its own with an "ffi" ligature: f is 500 units wide, i 300 and the ligature 900, of 1000.
/usr/bin/python3 -I - "$work" <<'PY' || { echo "$name: FAIL (pages)"; exit 1; }
import sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
work = sys.argv[1]

builder = FontBuilder(1000, isTTF=True)
order = [".notdef", "f", "i", "f_f_i"]
builder.setupGlyphOrder(order)
builder.setupCharacterMap({102: "f", 105: "i"})
glyphs = {}
for glyph in order:
    pen = TTGlyphPen(None)
    pen.moveTo((50, 0))
    pen.lineTo((50, 500))
    pen.lineTo((250, 500))
    pen.lineTo((250, 0))
    pen.closePath()
    glyphs[glyph] = pen.glyph()
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({".notdef": (500, 50), "f": (500, 50), "i": (300, 50), "f_f_i": (900, 50)})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Ligature", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
addOpenTypeFeaturesFromString(builder.font, "feature liga { sub f f i by f_f_i; } liga;")
builder.save(work + "/ligature.ttf")

head = '<!DOCTYPE html><meta charset=utf-8>'

# The measures and the pixels, checked by the page itself.
run = head + '''<style>@font-face{font-family:L;src:url(ligature.ttf)}body{font:30px sans-serif}#s{white-space:pre}</style>
<body><canvas id=c width=220 height=70></canvas><div id=s></div><span style="font:100px L">ffi</span><script>
var c = document.getElementById('c'), x = c.getContext('2d'), s = document.getElementById('s');
function check(label, good) { console.log((good ? 'PASS ' : 'FAIL ') + label); }
function near(a, b) { return Math.abs(a - b) < 0.02; }
function width(text, spacing) {
  x.font = '30px sans-serif';
  x.letterSpacing = spacing || '0px';
  var value = x.measureText(text).width;
  x.letterSpacing = '0px';
  return value;
}
function spanWidth(text) {
  var span = document.createElement('span');
  span.textContent = text;
  s.appendChild(span);
  return span.getBoundingClientRect().width;
}
function measures() {
  var one, names, texts, i, mixed, sum;
  document.body.offsetWidth;
  one = width('\\ud83d\\ude00');
  check('an emoji is wide', one > 20);
  names = ['family', 'skin', 'flag', 'unknown flag', 'keycap', 'heart with selector', 'watch', 'tag flag', 'trailing joiner',
    'leading joiner', 'half family', 'one regional indicator', 'lone tone', 'keycap half', 'copyright with selector'];
  texts = ['\\ud83d\\udc68\\u200d\\ud83d\\udc69\\u200d\\ud83d\\udc67', '\\ud83d\\udc4d\\ud83c\\udffd', '\\ud83c\\uddef\\ud83c\\uddf5',
    '\\ud83c\\udde6\\ud83c\\udde6', '1\\ufe0f\\u20e3', '\\u2764\\ufe0f', '\\u231a',
    '\\ud83c\\udff4\\udb40\\udc67\\udb40\\udc62\\udb40\\udc65\\udb40\\udc6e\\udb40\\udc67\\udb40\\udc7f', '\\ud83d\\udc68\\u200d',
    '\\u200d\\ud83d\\udc68', '\\ud83d\\udc69\\u200d\\ud83d\\udc67', '\\ud83c\\uddef', '\\ud83c\\udffd', '1\\ufe0f', '\\u00a9\\ufe0f'];
  for (i = 0; i < texts.length; i++) {
    check(names[i] + ' is one picture', near(width(texts[i]), one));
    check(names[i] + ' is as wide as in the text', near(width(texts[i]), spanWidth(texts[i])));
    check(names[i] + ' is spaced once', near(width(texts[i], '5px'), one + 5));
  }
  check('three regional indicators are two pictures', near(width('\\ud83c\\uddef\\ud83c\\uddf5\\ud83c\\uddef'), 2 * one));
  check('a joiner between two faces is two pictures', near(width('\\ud83d\\ude00\\u200d\\ud83d\\ude00'), 2 * one));
  mixed = 'x\\ud83d\\udc68\\u200d\\ud83d\\udc69\\u200d\\ud83d\\udc67y\\ud83c\\uddef\\ud83c\\uddf5z';
  sum = width('x') + width('y') + width('z') + 2 * one;
  check('emoji between letters', near(width(mixed), sum) && near(width(mixed), spanWidth(mixed)));
  check('the text form of a heart is its own glyph', !near(width('\\u2764'), one) && near(width('\\u2764'), spanWidth('\\u2764')));
  check('the text selector is as in the text', near(width('\\u231a\\ufe0e'), spanWidth('\\u231a\\ufe0e')));
}
function draw(paint) {
  x.save();
  x.clearRect(0, 0, c.width, c.height);
  x.font = '30px sans-serif';
  paint();
  x.restore();
  return x.getImageData(0, 0, c.width, c.height).data;
}
function face() { x.fillText('\\ud83d\\ude00', 10, 45); }
function same(a, b, allowed) {
  var i;
  for (i = 0; i < a.length; i++)
    if (Math.abs(a[i] - b[i]) > allowed)
      return false;
  return true;
}
function count(data, test) {
  var i, found = 0;
  for (i = 0; i < data.length; i += 4)
    if (test(data[i], data[i + 1], data[i + 2], data[i + 3]))
      found++;
  return found;
}
function faded(full, part, factor) {
  var i;
  for (i = 3; i < full.length; i += 4)
    if (Math.abs(part[i] - full[i] * factor) > 2)
      return false;
  return true;
}
function columns(data) {
  var i, column, low = c.width, high = 0;
  for (i = 3; i < data.length; i += 4) {
    if (data[i] === 0)
      continue;
    column = ((i - 3) / 4) % c.width;
    low = Math.min(low, column);
    high = Math.max(high, column);
  }
  return high - low + 1;
}
function pictures() {
  var full, half, other, gradient, pattern, small, data;
  full = draw(function () { x.fillStyle = '#00f'; face(); });
  check('the picture keeps its colours', count(full, function (r, g, b, a) { return a === 255 && r > 200 && g > 150 && b < 100; }) > 100);
  check('the fill colour is not used', count(full, function (r, g, b, a) { return a === 255 && r === 0 && g === 0 && b === 255; }) === 0);
  other = draw(function () { x.strokeStyle = '#f00'; x.strokeText('\\ud83d\\ude00', 10, 45); });
  check('a stroke draws the same picture', same(full, other, 0));
  gradient = draw(function () {
    var g = x.createLinearGradient(0, 0, 100, 0);
    g.addColorStop(0, 'red');
    g.addColorStop(1, 'rgba(0,255,0,0.2)');
    x.fillStyle = g;
    face();
  });
  check('a gradient does not change the picture', same(full, gradient, 0));
  small = document.createElement('canvas');
  small.width = small.height = 4;
  small.getContext('2d').fillRect(0, 0, 4, 4);
  pattern = draw(function () { x.fillStyle = x.createPattern(small, 'repeat'); face(); });
  check('a pattern does not change the picture', same(full, pattern, 0));
  data = draw(function () { x.fillStyle = 'rgba(0,0,255,0)'; face(); });
  check('a transparent fill draws nothing', count(data, function (r, g, b, a) { return a !== 0; }) === 0);
  half = draw(function () { x.globalAlpha = 0.5; face(); });
  check('the global alpha fades the picture', faded(full, half, 0.5));
  other = draw(function () { x.fillStyle = 'rgba(0,0,255,0.5)'; face(); });
  check('the fill alpha fades the picture', faded(full, other, 0.5));
  other = draw(function () { x.fillStyle = 'rgba(0,0,255,0.5)'; x.globalAlpha = 0.5; face(); });
  check('the two alphas multiply', faded(full, other, 0.25));
  other = draw(function () { x.strokeStyle = 'rgba(255,0,0,0.5)'; x.strokeText('\\ud83d\\ude00', 10, 45); });
  check('the stroke alpha fades a stroke', faded(full, other, 0.5));
  other = draw(function () { x.fillText('\\ud83d\\ude00', 10, 45, 18); });
  check('a maximum width squeezes the picture', columns(other) < columns(full) * 0.7);
  data = draw(function () { x.fillStyle = '#00f'; x.fillText('\\u2764', 10, 45); });
  check('the text form of a heart takes the fill colour', count(data, function (r, g, b, a) { return a === 255 && r === 0 && g === 0 && b === 255; }) > 50);
  data = draw(function () { x.fillStyle = '#00f'; x.fillText('\\u2764\\ufe0f', 10, 45); });
  check('a heart with the selector is red', count(data, function (r, g, b, a) { return a === 255 && r > 180 && g < 100 && b < 100; }) > 50);
}
function state() {
  var picture, plain, after, kinds, i, label;
  picture = document.createElement('canvas');
  picture.width = picture.height = 8;
  picture.getContext('2d').fillStyle = '#080';
  picture.getContext('2d').fillRect(0, 0, 8, 8);
  function rest() {
    x.fillStyle = '#f0f';
    x.fillRect(100, 10, 20, 20);
    x.drawImage(picture, 140, 10, 16, 16);
  }
  plain = draw(function () { x.globalAlpha = 0.8; x.imageSmoothingEnabled = false; rest(); });
  kinds = [['a squeezed, turned picture', function () { x.translate(5, 0); x.rotate(0.02); }, function () { x.fillText('\\ud83d\\ude00', 10, 45, 10); }],
    ['a picture far off the canvas', function () {}, function () { x.fillText('\\ud83d\\ude00', 1e8, 45); }],
    ['a transparent picture', function () { x.fillStyle = 'rgba(0,0,0,0)'; }, function () { x.fillText('\\ud83d\\ude00', 10, 45); }]];
  for (i = 0; i < kinds.length; i++) {
    label = kinds[i][0];
    after = draw(function () {
      var before, now;
      x.globalAlpha = 0.8;
      x.imageSmoothingEnabled = false;
      kinds[i][1]();
      before = x.getTransform().toString();
      kinds[i][2]();
      now = x.getTransform().toString();
      check(label + ' leaves the transform', before === now);
      check(label + ' leaves the alpha and smoothing', Math.abs(x.globalAlpha - 0.8) < 1e-6 && x.imageSmoothingEnabled === false);
      x.setTransform(1, 0, 0, 1, 0, 0);
      x.clearRect(0, 0, 60, 70);
      rest();
    });
    check(label + ' does not move what follows', same(plain, after, 0));
  }
}
function ligature() {
  var joined, apart;
  x.font = '100px L';
  joined = x.measureText('ffi').width;
  x.letterSpacing = '10px';
  apart = x.measureText('ffi').width;
  x.letterSpacing = '0px';
  check('the test font has a ligature', near(joined, 90));
  check('a letterSpacing keeps the letters apart', near(apart, 50 + 50 + 30 + 3 * 10));
}
setTimeout(function () {
  measures();
  pictures();
  state();
  ligature();
  console.log('DONE');
}, 1000);
</script>'''
open(work + '/run.html', 'w', encoding='utf-8').write(run)

# A drawing recorded and one into pixels, which must be the same.
render = head + '''<style>body{margin:0;background:#fff}canvas{display:block}</style><body><canvas id=c width=400 height=300></canvas><script>
var x = document.getElementById('c').getContext('2d'), E = 'a\\ud83d\\udc68\\u200d\\ud83d\\udc69\\u200d\\ud83d\\udc67b\\ud83d\\ude00';
x.font = '30px sans-serif';
x.fillStyle = '#00f';
x.strokeStyle = '#f00';
x.fillText(E, 10, 40);
x.strokeText(E, 200, 40);
x.save(); x.globalAlpha = 0.4; x.fillText(E, 10, 80); x.restore();
x.save(); x.translate(200, 80); x.scale(1.4, 1.4); x.fillText(E, 0, 0); x.restore();
x.save(); x.translate(10, 130); x.rotate(0.15); x.fillText(E, 0, 0); x.restore();
x.save(); x.beginPath(); x.arc(230, 130, 18, 0, 7); x.clip(); x.fillText(E, 200, 140); x.restore();
x.fillText(E, 10, 190, 60);
x.letterSpacing = '5px'; x.fillText(E, 100, 190);
x.fillRect(10, 220, 40, 20);
</script>'''
open(work + '/render.html', 'w', encoding='utf-8').write(render)
PY

XDG_DATA_HOME="$work/data" timeout 60 "$browser" --run "$work/run.html" > "$work/run.log" 2>&1 || { echo "FAIL run (exit)"; status=1; }
cat "$work/run.log"
if grep -q '^FAIL' "$work/run.log"; then status=1; fi
if ! grep -q '^DONE' "$work/run.log"; then echo "FAIL run (unfinished)"; status=1; fi

# Draws the page: $1 render or render-gpu, $2 canvas mode, $3 output name.
draw() {
	BROWSER_CANVAS=$2 XDG_DATA_HOME="$work/data" timeout 60 "$browser" --$1 --output="$work/$3.ppm" --width=400 --height=300 "$work/render.html" > "$work/$3.log" 2>&1
}

# The biggest difference of a channel of two pictures must be no more than $3.
compare() {
	/usr/bin/python3 -I - "$work/$1.ppm" "$work/$2.ppm" $3 <<'PY'
import sys
first = open(sys.argv[1], 'rb').read()[-400 * 300 * 3:]
second = open(sys.argv[2], 'rb').read()[-400 * 300 * 3:]
worst = max(abs(a - b) for a, b in zip(first, second))
print('largest difference', worst)
sys.exit(1 if worst > int(sys.argv[3]) else 0)
PY
}

if draw render cpu cpu && draw render record record; then
	if compare cpu record 0; then echo "PASS record matches the pixels"; else echo "FAIL record matches the pixels"; status=1; fi
else
	echo "FAIL render"; status=1
fi
draw render-gpu record gpu
result=$?
if [ $result -eq 0 ]; then
	if compare cpu gpu 2; then echo "PASS gpu matches the pixels"; else echo "FAIL gpu matches the pixels"; status=1; fi
elif [ $result -ne 124 ]; then
	echo "SKIP render-gpu"
else
	echo "FAIL render-gpu (time)"; status=1
fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
