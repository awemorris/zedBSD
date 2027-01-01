#!/bin/sh
# Checks document.caretPositionFromPoint() and caretRangeFromPoint() in the
# document of a frame: a point on a character gives the boundary on its side,
# measured against the rectangle the character itself tells, as in the page's
# own document.  The frames are scrolled, zoomed, nested and transformed.
# Last line: browser-frame-caret-point-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-caret-point-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-caret-point}
name=browser-frame-caret-point-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat >"$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>caret point in a frame</title>
<style>body{margin:8px;font:16px/24px monospace}iframe{display:block;border:3px solid;width:300px;height:120px;margin:10px 0 0 20px}</style>
<div id="own">hello world</div>
<script>
var failures = 0, asked = 0;

function check(name, got, want) {
  asked++;
  if (got === want) return;
  failures++;
  console.log('FAIL: ' + name + ': ' + got + ', not ' + want);
}

// Names a boundary point.
function place(node, offset) {
  return node ? (node.nodeType === 3 ? JSON.stringify(node.data) : node.nodeName) + '@' + offset : 'none';
}

// Asks for the point a quarter into a character, and for the one a quarter before its end, by both functions.
function characters(name, doc, node) {
  var range = doc.createRange(), index, side, r, x, y, p;
  for (index = 0; index < node.length; index++) {
    range.setStart(node, index);
    range.setEnd(node, index + 1);
    r = range.getBoundingClientRect();
    if (r.width === 0) { check(name + ' character ' + index, 'no width', 'a width'); continue; }
    for (side = 0; side < 2; side++) {
      x = r.left + r.width * (side ? 0.75 : 0.25);
      y = (r.top + r.bottom) / 2;
      p = doc.caretPositionFromPoint(x, y);
      check(name + ' position ' + index + '.' + side, p ? place(p.offsetNode, p.offset) : 'none', place(node, index + side));
      p = doc.caretRangeFromPoint(x, y);
      check(name + ' range ' + index + '.' + side, p ? place(p.startContainer, p.startOffset) : 'none', place(node, index + side));
    }
  }
}

// Shows a document in a new frame of a document and runs then(its document) once it is loaded.
function frame(doc, html, style, then) {
  var f = doc.createElement('iframe');
  f.style.cssText = style;
  f.onload = function () { then(f.contentDocument); };
  f.srcdoc = '<!DOCTYPE html><style>body{margin:8px;font:16px/24px monospace}</style>' + html;
  doc.body.appendChild(f);
  return f;
}

var steps = [
  function (next) { characters('page', document, document.getElementById('own').firstChild); next(); },
  function (next) {
    frame(document, '<p>first line</p><div id=t>hello world</div>', '', function (doc) {
      characters('frame', doc, doc.getElementById('t').firstChild);
      next();
    });
  },
  function (next) {
    frame(document, '<div style="height:400px"></div><div id=t style="margin-left:300px;width:400px">hello world</div><div style="height:400px"></div>', '', function (doc) {
      doc.defaultView.scrollTo(200, 380);
      check('scrolled frame', doc.defaultView.scrollX + ' ' + doc.defaultView.scrollY, '200 380');
      characters('scrolled frame', doc, doc.getElementById('t').firstChild);
      next();
    });
  },
  function (next) {
    frame(document, '<div id=t>hello world</div>', 'transform:translate(40px,30px) scale(1.5);transform-origin:0 0', function (doc) {
      characters('transformed frame', doc, doc.getElementById('t').firstChild);
      next();
    });
  },
  function (next) {
    frame(document, '<div style="height:200px"></div><div id=t>hello world</div><div style="height:400px"></div>', 'zoom:1.5', function (doc) {
      doc.defaultView.scrollTo(0, 150);
      characters('zoomed frame', doc, doc.getElementById('t').firstChild);
      next();
    });
  },
  function (next) {
    frame(document, 'outer', '', function (outer) {
      frame(outer, '<div id=t>hello world</div>', 'width:200px;height:60px', function (doc) {
        characters('nested frame', doc, doc.getElementById('t').firstChild);
        next();
      });
    });
  },
  function (next) {
    frame(document, 'before<div id=h></div>', '', function (doc) {
      var host = doc.getElementById('h'), shadow = host.attachShadow({ mode: 'open' }), text, range, r, p, x, y;
      shadow.innerHTML = '<div>hello world</div>';
      text = shadow.firstChild.firstChild;
      range = doc.createRange();
      range.setStart(text, 4);
      range.setEnd(text, 5);
      r = range.getBoundingClientRect();
      x = r.left + r.width / 4;
      y = (r.top + r.bottom) / 2;
      p = doc.caretPositionFromPoint(x, y);
      check('closed to a shadow tree', place(p.offsetNode, p.offset), 'BODY@1');
      p = doc.caretPositionFromPoint(x, y, { shadowRoots: [shadow] });
      check('let into a shadow tree', place(p.offsetNode, p.offset), '"hello world"@4');
      p = doc.caretPositionFromPoint(301, 10);
      check('outside the viewport', p === null, true);
      p = doc.caretPositionFromPoint(5, 5);
      check('beside the text', place(p.offsetNode, p.offset), '"before"@0');
      next();
    });
  },
  function () { console.log('ENDED ' + asked + ' asked, ' + failures + ' failed'); }
];

function run() { var step = steps.shift(); if (step) step(run); }
onload = run;
</script>
PAGE

timeout 100 "$browser" --run --settle-ms=3000 --width=800 --height=1100 "$work/page.html" >"$work/out.txt" 2>&1
grep 'FAIL: ' "$work/out.txt" | head -n 20
grep 'ENDED ' "$work/out.txt"
if grep -q 'ENDED [1-9][0-9]* asked, 0 failed' "$work/out.txt"; then
    echo "$name: PASS"
else
    echo "$name: FAIL (see $work/out.txt)"
    exit 1
fi
