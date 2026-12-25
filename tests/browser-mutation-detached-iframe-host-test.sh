#!/bin/sh
# Checks that a MutationObserver constructed in an iframe continues to receive
# records after the iframe is detached, and survives 1000 detach + GC + mutate
# cycles without touching a freed window.
# Last line: browser-mutation-detached-iframe-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mutation-detached-iframe}
[ -x "$browser" ] || { echo "browser-mutation-detached-iframe-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=ctrl></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

(function () {
  var i = document.createElement('iframe');
  document.body.append(i);
  var t = document.createElement('p');
  var d2 = document.implementation.createHTMLDocument('');
  var t2 = d2.createElement('p');
  var W = i.contentWindow;
  var a = new W.MutationObserver(function () {});
  var b = new W.MutationObserver(function () {});
  a.observe(t, { attributes: true });
  b.observe(t2, { attributes: true });
  i.remove();
  t.id = 'x';
  t2.id = 'x';
  T('detached takeRecords', a.takeRecords().length + ' ' + b.takeRecords().length);
})();

(function () {
  var c = document.getElementById('ctrl');
  var mo = new MutationObserver(function () {});
  mo.observe(c, { attributes: true });
  c.setAttribute('data-a', '1');
  T('control same window', mo.takeRecords().length);
})();

onload = function () {
  var ok = 0;
  var target = document.createElement('div');
  var n = 0;
  function step() {
    for (var k = 0; k < 4 && n < 1000; k++, n++) {
      var fr = document.createElement('iframe');
      document.body.append(fr);
      var obs = new fr.contentWindow.MutationObserver(function () {});
      obs.observe(target, { attributes: true });
      fr.remove();
      target.setAttribute('data-n', String(n));
      if (obs.takeRecords().length === 1) ok++;
      obs.disconnect();
    }
    if (n < 1000) {
      Promise.resolve().then(step);
      return;
    }
    T('stress 1000x detach gc mutate', ok);

    var fr2 = document.createElement('iframe');
    document.body.append(fr2);
    var p = document.createElement('p');
    var seen = 0;
    var mo = new fr2.contentWindow.MutationObserver(function (recs) { seen += recs.length; });
    mo.observe(p, { attributes: true });
    fr2.remove();
    p.setAttribute('data-post', '1');
    Promise.resolve().then(function () {
      T('post-render callback', seen);
    });
  }
  step();
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ detached takeRecords = "1 1"
@@ control same window = 1
@@ stress 1000x detach gc mutate = 1000
@@ post-render callback = 1
EXPECTED

timeout 120 "$browser" --run --settle-ms=800 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-mutation-detached-iframe-host-test: PASS"
  exit 0
fi
echo "browser-mutation-detached-iframe-host-test: FAIL"
exit 1
