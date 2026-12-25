#!/bin/sh
# Checks that mutating CharacterData children (Comment, ProcessingInstruction,
# Text) directly inside a connected <style> element rebuilds style.sheet and
# discards prior CSSOM edits, while non-target mutations keep the existing sheet.
# Last line: browser-style-comment-data-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-style-comment-data.XXXXXX")}
[ -x "$browser" ] || { echo "browser-style-comment-data-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=t>x</div>
<style id=s>#t { color: rgb(255, 0, 0); }</style>
<div id=other></div>
<script>
var s = document.getElementById('s');
var t = document.getElementById('t');
function col() { return getComputedStyle(t).color; }
function log(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

var cm = document.createComment('a');
s.appendChild(cm);
var sh1 = s.sheet;
cm.data = 'b';
var sh2 = s.sheet;
log('comment_mutate', (sh1 === sh2) + '|' + col());

var sh3 = s.sheet;
cm.data = 'b';
var sh4 = s.sheet;
log('comment_noop', sh3 === sh4);

var tx = s.firstChild;
var sh5 = s.sheet;
tx.data = tx.data;
var sh6 = s.sheet;
log('text_noop', sh5 === sh6);

var sh7 = s.sheet;
tx.data = '#t { color: rgb(0, 128, 0); }';
var sh8 = s.sheet;
log('text_mutate', (sh7 === sh8) + '|' + col());

var sh9 = s.sheet;
s.setAttribute('title', 't1');
var sh10 = s.sheet;
s.setAttribute('title', 't2');
var sh11 = s.sheet;
log('title_attr', (sh9 === sh10) + '|' + (sh10 === sh11));

var pi = document.createProcessingInstruction('p', 'v1');
s.appendChild(pi);
var sh12 = s.sheet;
pi.data = 'v2';
var sh13 = s.sheet;
log('pi_mutate', sh12 === sh13);

/* Negative guard 1: comment mutation inside a non-style element. */
var oc = document.createComment('x');
document.getElementById('other').appendChild(oc);
var sh14 = s.sheet;
oc.data = 'y';
var sh15 = s.sheet;
log('neg_other_comment', sh14 === sh15);

/* Negative guard 2: comment mutation inside a grandchild element of <style>. */
var sp = document.createElement('span');
var gc = document.createComment('g1');
sp.appendChild(gc);
s.appendChild(sp);
var sh16 = s.sheet;
gc.data = 'g2';
var sh17 = s.sheet;
log('neg_grandchild_comment', sh16 === sh17);

/* Negative guard 3: comment mutation inside a disconnected <style>. */
var ds = document.createElement('style');
var dc = document.createComment('d1');
ds.appendChild(dc);
var dsh1 = ds.sheet;
dc.data = 'd2';
var dsh2 = ds.sheet;
log('neg_disconnected_style', dsh1 + '|' + dsh2);

/* CSSOM insertRule is discarded when comment data is mutated. */
var sh18 = s.sheet;
sh18.insertRule('#t { color: rgb(0, 0, 255); }', sh18.cssRules.length);
var colCssom = col();
cm.data = 'c';
var sh19 = s.sheet;
var colAfter = col();
log('cssom_then_comment', colCssom + '|' + (sh18 === sh19) + '|' + colAfter);

/* CharacterData methods on comment inside <style>. */
var sh20 = s.sheet;
cm.appendData('d');
var sh21 = s.sheet;
cm.deleteData(0, 1);
var sh22 = s.sheet;
cm.insertData(0, 'z');
var sh23 = s.sheet;
cm.replaceData(0, 1, 'q');
var sh24 = s.sheet;
log('comment_methods', (sh20 === sh21) + ',' + (sh21 === sh22) + ',' + (sh22 === sh23) + ',' + (sh23 === sh24));

onload = function () {
  var before = s.sheet;
  cm.data = 'post';
  var after = s.sheet;
  log('post_render', (before === after) + '|' + col());
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ comment_mutate = "false|rgb(255, 0, 0)"
@@ comment_noop = false
@@ text_noop = false
@@ text_mutate = "false|rgb(0, 128, 0)"
@@ title_attr = "true|true"
@@ pi_mutate = false
@@ neg_other_comment = true
@@ neg_grandchild_comment = true
@@ neg_disconnected_style = "null|null"
@@ cssom_then_comment = "rgb(0, 0, 255)|false|rgb(0, 128, 0)"
@@ comment_methods = "false,false,false,false"
@@ post_render = "false|rgb(0, 128, 0)"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-style-comment-data-host-test: PASS"
  exit 0
fi
echo "browser-style-comment-data-host-test: FAIL"
exit 1
