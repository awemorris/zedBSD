#!/bin/sh
# Checks body.offsetTop/offsetLeft (always 0), positioned body child offsets,
# html margin, quirks mode, zoom, and null offsetParent on the Linux host.
# Last line: browser-body-offset-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-body-offset}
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

onload = function () {
  document.body.style.cssText = 'position:relative;margin:24px';
  var post = [document.body.offsetLeft, root.offsetLeft].join(',');
  document.body.style.cssText = '';
  T('post-render mutate', post + '|' + root.offsetLeft);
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
@@ quirks = "BackCompat,0,0,12"
EXPECTED

: > "$work/out"
timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/page.log" 2>&1
grep '^@@' "$work/page.log" >> "$work/out"
timeout 60 "$browser" --run --settle-ms=600 "file://$work/quirks.html" > "$work/quirks.log" 2>&1
grep '^@@' "$work/quirks.log" >> "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-body-offset-host-test: PASS"
  exit 0
fi
echo "browser-body-offset-host-test: FAIL"
exit 1
