#!/bin/sh
# Checks script type/language matching and deferred execution for scripts
# inserted via document.open()/document.write() on the Linux host.
# Last line: browser-document-write-script-type-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-document-write-script-type}
[ -x "$browser" ] || { echo "browser-document-write-script-type-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<iframe id=fr></iframe>
<script>
function frun(html) {
  var d = fr.contentDocument;
  d.open();
  fr.contentWindow.R = [];
  d.write(html);
  d.close();
  return fr.contentWindow.R.length;
}
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

T('upper', frun('<script type="TEXT/JavaScript">R.push(1)<\/script>'));
T('spaces', frun('<script type=" text/javascript ">R.push(1)<\/script>'));
T('js15', frun('<script type="text/javascript1.5">R.push(1)<\/script>'));
T('xjs', frun('<script type="text/x-javascript">R.push(1)<\/script>'));
T('livescript', frun('<script type="text/livescript">R.push(1)<\/script>'));
T('vbscript', frun('<script language="vbscript">R.push(1)<\/script>'));
T('lang js', frun('<script language="JavaScript">R.push(1)<\/script>'));
T('charset param', frun('<script type="text/javascript;charset=utf-8">R.push(1)<\/script>'));
T('space only', frun('<script type=" ">R.push(1)<\/script>'));
T('plain control', frun('<script type="text/plain">R.push(1)<\/script>'));
T('nomodule control', frun('<script nomodule>R.push(1)<\/script>'));

(function () {
  var d = fr.contentDocument;
  d.open(); fr.contentWindow.R = [];
  d.write('<script id=s><\/script>');
  d.close();
  d.getElementById('s').textContent = 'R.push(2)';
  T('late text', fr.contentWindow.R.length);
})();

(function () {
  var d = fr.contentDocument;
  d.open(); fr.contentWindow.R = [];
  d.write('<script id=s type=text/plain>R.push(2)<\/script>');
  d.close();
  var s = d.getElementById('s');
  s.type = '';
  s.append(' ');
  T('late type', fr.contentWindow.R.length);
})();

onload = function () {
  var d = fr.contentDocument;
  d.open(); fr.contentWindow.R = [];
  d.write('<script id=p><\/script>');
  d.close();
  d.getElementById('p').textContent = 'R.push(9)';
  T('post-render late text', fr.contentWindow.R.length);
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ upper = 1
@@ spaces = 1
@@ js15 = 1
@@ xjs = 1
@@ livescript = 1
@@ vbscript = 0
@@ lang js = 1
@@ charset param = 0
@@ space only = 0
@@ plain control = 0
@@ nomodule control = 0
@@ late text = 1
@@ late type = 1
@@ post-render late text = 1
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-document-write-script-type-host-test: PASS"
  exit 0
fi
echo "browser-document-write-script-type-host-test: FAIL"
exit 1
