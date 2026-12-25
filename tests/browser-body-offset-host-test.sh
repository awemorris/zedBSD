#!/bin/sh
# Checks body.offsetTop/offsetLeft (always 0), positioned body border-box
# child offsets, static body with transform/filter/will-change/contain,
# html margin/border with static/relative/absolute children, quirks mode,
# zoom, and negative guards on the Linux host.
# Last line: browser-body-offset-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-body-offset.XXXXXX")}
[ -x "$browser" ] || { echo "browser-body-offset-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<style>
body { margin: 8px; }
#pos { position: relative; padding-left: 12px; }
#hidden { display: none; }
</style>
<div id=root></div>
<div id=pos><div id=inner></div></div>
<div id=hidden></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

T('body', [document.body.offsetTop, document.body.offsetLeft, document.body.offsetParent, document.documentElement.offsetTop, document.documentElement.offsetParent].join(','));

document.body.style.cssText = 'position:relative;top:5px;margin:20px';
var posRes = [document.body.offsetTop, document.body.offsetLeft, root.offsetLeft].join(',');
document.body.style.cssText = '';
T('body pos', posRes + '|' + root.offsetLeft);

document.documentElement.style.margin = '10px';
var hmRes = [document.body.offsetTop, document.body.offsetLeft, root.offsetLeft].join(',');
document.documentElement.style.margin = '';
T('html margin', hmRes);

T('control non-body', [inner.offsetLeft, hidden.offsetParent === null, hidden.offsetLeft].join(','));

document.body.style.zoom = '2';
var zRes = [document.body.offsetTop, document.body.offsetLeft].join(',');
document.body.style.zoom = '';
T('zoom', zRes);

function runCase(name, html) {
  return new Promise(function (resolve) {
    var f = document.createElement('iframe');
    f.style.width = '400px'; f.style.height = '400px';
    f.onload = function () {
      var d = f.contentDocument;
      var el = d.getElementById('el');
      var res = el.offsetTop + ',' + el.offsetLeft + ',' + (el.offsetParent ? el.offsetParent.tagName : 'null');
      f.remove();
      resolve([name, res]);
    };
    f.srcdoc = html;
    document.body.appendChild(f);
  });
}

onload = function () {
  document.body.style.cssText = 'position:relative;margin:24px';
  var post = [document.body.offsetLeft, root.offsetLeft].join(',');
  document.body.style.cssText = '';
  T('post-render mutate', post + '|' + root.offsetLeft);

  Promise.all([
    runCase('body_transform', '<!doctype html><style>html{margin:0}body{margin:20px;transform:translateX(0)}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('body_filter', '<!doctype html><style>html{margin:0}body{margin:20px;filter:blur(0px)}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('body_willchange', '<!doctype html><style>html{margin:0}body{margin:20px;will-change:transform}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('body_contain', '<!doctype html><style>html{margin:0}body{margin:20px;contain:layout}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('html_margin_abs', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{margin:10px}#el{position:absolute;top:40px;left:30px;width:10px;height:10px}</style><div id=el></div>'),
    runCase('html_posrel_abs', '<!doctype html><style>html{position:relative;margin:15px;border:5px solid transparent}body{margin:10px}#el{position:absolute;top:40px;left:30px;width:10px;height:10px}</style><div id=el></div>'),
    runCase('html_margin_static', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{margin:10px}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('html_margin_rel', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{margin:10px}#el{position:relative;top:4px;left:6px;width:10px;height:10px}</style><div id=el></div>'),
    runCase('pos_body_border', '<!doctype html><style>html{margin:0}body{position:relative;margin:20px;border:3px solid red;padding:0}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('pos_body_border_pad', '<!doctype html><style>html{margin:0}body{position:relative;margin:20px;border:3px solid red;padding:7px}#el{width:10px;height:10px}</style><div id=el></div>'),
    runCase('pos_body_border_abs', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{position:relative;margin:10px;border:3px solid red}#el{position:absolute;top:40px;left:30px;width:10px;height:10px}</style><div id=el></div>'),
    /* Negative guard 1: positioned non-body parent DOES subtract its border. */
    runCase('neg1_pos_div_border', '<!doctype html><style>html,body{margin:0}#p{position:relative;margin:20px;border:3px solid red;padding:7px}#el{width:10px;height:10px}</style><div id=p><div id=el></div></div>'),
    /* Negative guard 2: body itself is always 0, 0, null. */
    runCase('neg2_body_self', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{position:relative;margin:20px;border:3px solid red}</style><body id=el></body>'),
    /* Negative guard 3: position:fixed child ignores html margin/border. */
    runCase('neg3_fixed', '<!doctype html><style>html{margin:15px;border:5px solid transparent}body{margin:20px}#el{position:fixed;top:12px;left:18px;width:10px;height:10px}</style><div id=el></div>')
  ]).then(function (rows) {
    for (var i = 0; i < rows.length; i++)
      T(rows[i][0], rows[i][1]);
  });
};
</script>
PAGE

cat > "$work/quirks.html" <<'PAGE'
<style>body{margin:12px}</style>
<div id=q></div>
<script>
console.log('@@ quirks = ' + JSON.stringify([document.compatMode, document.body.offsetTop, document.body.offsetLeft, q.offsetLeft].join(',')));
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ body = "0,0,,0,"
@@ body pos = "0,0,0|8"
@@ html margin = "0,0,8"
@@ control non-body = "12,true,0"
@@ zoom = "0,0"
@@ post-render mutate = "0,0|8"
@@ body_transform = "20,20,BODY"
@@ body_filter = "20,20,BODY"
@@ body_willchange = "20,20,BODY"
@@ body_contain = "20,20,BODY"
@@ html_margin_abs = "40,30,BODY"
@@ html_posrel_abs = "45,35,BODY"
@@ html_margin_static = "15,15,BODY"
@@ html_margin_rel = "19,21,BODY"
@@ pos_body_border = "3,3,BODY"
@@ pos_body_border_pad = "10,10,BODY"
@@ pos_body_border_abs = "43,33,BODY"
@@ neg1_pos_div_border = "7,7,DIV"
@@ neg2_body_self = "0,0,null"
@@ neg3_fixed = "12,18,null"
@@ quirks = "BackCompat,0,0,12"
EXPECTED

: > "$work/out"
timeout 60 "$browser" --run --settle-ms=800 "file://$work/page.html" > "$work/page.log" 2>&1
grep '^@@' "$work/page.log" >> "$work/out"
timeout 60 "$browser" --run --settle-ms=600 "file://$work/quirks.html" > "$work/quirks.log" 2>&1
grep '^@@' "$work/quirks.log" >> "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-body-offset-host-test: PASS"
  exit 0
fi
echo "browser-body-offset-host-test: FAIL"
exit 1
