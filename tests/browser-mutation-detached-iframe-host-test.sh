#!/bin/sh
# Checks that a MutationObserver constructed in a detached iframe continues to
# queue records for takeRecords() without invoking callbacks, survives 1000
# detach + GC + mutate cycles, and preserves live/parent/disconnected behavior.
# Last line: browser-mutation-detached-iframe-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-mutation-detached-iframe.XXXXXX")}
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

    /* Post-render detached iframe observer: callback must NOT fire, records stay in takeRecords(). */
    var fr2 = document.createElement('iframe');
    document.body.append(fr2);
    var p = document.createElement('p');
    var seenDetached = 0;
    var moDetached = new fr2.contentWindow.MutationObserver(function (recs) { seenDetached += recs.length; });
    moDetached.observe(p, { attributes: true });
    fr2.remove();
    p.setAttribute('data-post', '1');

    /* Negative guard 1: parent-window observer watching a node in a detached iframe DOES fire callback. */
    var fr3 = document.createElement('iframe');
    document.body.append(fr3);
    var seenParent = 0;
    var moParent = new MutationObserver(function (recs) { seenParent += recs.length; });
    var d3 = fr3.contentDocument.createElement('div');
    moParent.observe(d3, { attributes: true });
    fr3.remove();
    d3.setAttribute('a', '1');

    /* Negative guard 2: live (non-detached) iframe observer DOES fire callback. */
    var fr4 = document.createElement('iframe');
    document.body.append(fr4);
    var seenLive = 0;
    var moLive = new fr4.contentWindow.MutationObserver(function (recs) { seenLive += recs.length; });
    var d4 = fr4.contentDocument.createElement('div');
    moLive.observe(d4, { attributes: true });
    d4.setAttribute('a', '1');

    /* Negative guard 3: disconnected iframe observer queues no records and fires no callback. */
    var fr5 = document.createElement('iframe');
    document.body.append(fr5);
    var seenDisc = 0;
    var moDisc = new fr5.contentWindow.MutationObserver(function (recs) { seenDisc += recs.length; });
    var d5 = fr5.contentDocument.createElement('div');
    moDisc.observe(d5, { attributes: true });
    moDisc.disconnect();
    fr5.remove();
    d5.setAttribute('a', '1');

    Promise.resolve().then(function () {
      setTimeout(function () {
        T('post-render detached cb_and_take', seenDetached + '|' + moDetached.takeRecords().length);
        T('neg1 parent observer on detached node', seenParent);
        T('neg2 live iframe observer', seenLive);
        T('neg3 disconnected iframe observer', seenDisc + '|' + moDisc.takeRecords().length);
      }, 50);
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
@@ post-render detached cb_and_take = "0|1"
@@ neg1 parent observer on detached node = 1
@@ neg2 live iframe observer = 1
@@ neg3 disconnected iframe observer = "0|0"
EXPECTED

timeout 120 "$browser" --run --settle-ms=1000 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-mutation-detached-iframe-host-test: PASS"
  exit 0
fi
echo "browser-mutation-detached-iframe-host-test: FAIL"
exit 1
