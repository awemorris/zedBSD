#!/bin/sh
# Checks textarea wrap=hard submission wrapping across FormData, requestSubmit, and submit,
# verifies value and textLength remain unchanged, and ensures non-hard textareas do not force layout.
# Last line: browser-textarea-wrap-hard-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-wrap-hard-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-textarea-wrap-hard.XXXXXX")}
name=browser-textarea-wrap-hard-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea wrap=hard</title>
<style>
  textarea { font-family: monospace; font-size: 16px; }
</style>
<form id="f" action="test.html" method="get">
  <textarea id="t-hard-cols" name="hard_cols" wrap="hard" cols="10">hello world foo bar</textarea>
  <textarea id="t-hard-upper" name="hard_upper" wrap="HARD" cols="10">hello world foo bar</textarea>
  <textarea id="t-hard-nocols" name="hard_nocols" wrap="hard">one two three four five six seven eight</textarea>
  <textarea id="t-soft-cols" name="soft_cols" wrap="soft" cols="10">hello world foo bar</textarea>
  <textarea id="t-jp" name="jp" wrap="hard" cols="10">あいうえおかきくけこさしすせそ</textarea>
  <textarea id="t-long" name="long_word" wrap="hard" cols="10">abcdefghijklmnop</textarea>
  <textarea id="t-wide" name="wide_css" wrap="hard" cols="10" style="width:400px">hello world foo bar baz qux</textarea>
  <textarea id="t-hidden" name="hidden_ta" wrap="hard" cols="10" style="display:none">hello world foo bar</textarea>
  <textarea id="t-nl" name="with_nl" wrap="hard" cols="10">hello world
foo bar baz qux</textarea>
</form>
<form id="f2" action="test.html" method="get">
  <textarea id="t-sub" name="sub_hard" wrap="hard" cols="10">hello world foo bar</textarea>
</form>
<script>
if (location.search) {
  console.log('QUERY ' + location.search);
} else {
  var failed = 0;
  function check(label, got, expected) {
    if (got === expected) {
      console.log('PASS ' + label);
    } else {
      console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ' expected ' + JSON.stringify(expected));
      failed = 1;
    }
  }
  function checkCond(label, cond, detail) {
    if (cond) {
      console.log('PASS ' + label);
    } else {
      console.log('FAIL ' + label + ': ' + detail);
      failed = 1;
    }
  }

  var f = document.getElementById('f');
  var fd = new FormData(f);
  check('fd.hard_cols', fd.get('hard_cols'), 'hello world \nfoo bar');
  check('fd.hard_upper', fd.get('hard_upper'), 'hello world \nfoo bar');
  check('fd.hard_nocols', fd.get('hard_nocols'), 'one two three four \nfive six seven eight');
  check('fd.soft_cols', fd.get('soft_cols'), 'hello world foo bar');
  checkCond('fd.jp_wraps', fd.get('jp').indexOf('\n') > 0 && fd.get('jp').replace(/\n/g, '') === 'あいうえおかきくけこさしすせそ', JSON.stringify(fd.get('jp')));
  check('fd.long_word', fd.get('long_word'), 'abcdefghijk\nlmnop');
  check('fd.wide_css', fd.get('wide_css'), 'hello world foo bar baz qux');
  check('fd.hidden_ta', fd.get('hidden_ta'), 'hello world foo bar');
  checkCond('fd.with_nl', fd.get('with_nl').indexOf('hello world\n') === 0 && fd.get('with_nl').split('\n').length >= 3, JSON.stringify(fd.get('with_nl')));

  var detForm = document.createElement('form');
  var detTa = document.createElement('textarea');
  detTa.name = 'detached';
  detTa.wrap = 'hard';
  detTa.cols = 10;
  detTa.value = 'hello world foo bar';
  detForm.appendChild(detTa);
  check('fd.detached', new FormData(detForm).get('detached'), 'hello world foo bar');

  var hc = document.getElementById('t-hard-cols');
  check('value.after_fd', hc.value, 'hello world foo bar');
  check('textLength.after_fd', hc.textLength, 19);

  var reqFd = {};
  f.addEventListener('formdata', function (e) {
    for (var p of e.formData.entries()) reqFd[p[0]] = p[1];
  });

  var ifr1 = document.createElement('iframe');
  ifr1.name = 'sink1';
  document.body.appendChild(ifr1);
  f.target = 'sink1';
  f.requestSubmit();

  var ifr2 = document.createElement('iframe');
  ifr2.name = 'sink2';
  document.body.appendChild(ifr2);
  var f2 = document.getElementById('f2');
  f2.target = 'sink2';
  f2.submit();

  setTimeout(function () {
    check('reqSubmit.hard_cols', reqFd.hard_cols, 'hello world \nfoo bar');
    check('reqSubmit.hard_nocols', reqFd.hard_nocols, 'one two three four \nfive six seven eight');
    check('reqSubmit.soft_cols', reqFd.soft_cols, 'hello world foo bar');
    check('value.after_submit', hc.value, 'hello world foo bar');
    check('textLength.after_submit', hc.textLength, 19);
    console.log(failed ? 'MAIN_FAIL' : 'MAIN_OK');
  }, 60);
}
</script>
HTML

cat > "$work/soft-only.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea soft no layout</title>
<form id="f">
  <textarea id="ta" name="a" wrap="soft" cols="10">hello world foo bar</textarea>
  <textarea name="b" cols="10">one two three four five six seven eight</textarea>
</form>
<script>
var f = document.getElementById('f');
var ta = document.getElementById('ta');
var fd = null;
for (var i = 0; i < 5; i++) {
  ta.style.width = (100 + i * 10) + 'px';
  fd = new FormData(f);
}
console.log('SOFT_OK ' + fd.get('a') + ' | ' + fd.get('b'));
</script>
HTML

cat > "$work/hard-only.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea hard layout</title>
<form id="f">
  <textarea id="ta" name="a" wrap="hard" cols="10">hello world foo bar</textarea>
</form>
<script>
var f = document.getElementById('f');
var ta = document.getElementById('ta');
var fd = null;
for (var i = 0; i < 5; i++) {
  ta.style.width = (100 + i * 10) + 'px';
  fd = new FormData(f);
}
console.log('HARD_OK ' + JSON.stringify(fd.get('a')));
</script>
HTML

out=$("$browser" --run --settle-ms=200 "$work/test.html" 2>&1)
printf '%s\n' "$out"
case "$out" in
  *MAIN_OK*) ;;
  *) echo "$name: FAIL (main)"; exit 1 ;;
esac
case "$out" in
  *"hard_cols=hello+world+%0D%0Afoo+bar"*) ;;
  *) echo "$name: FAIL (requestSubmit query)"; exit 1 ;;
esac
case "$out" in
  *"sub_hard=hello+world+%0D%0Afoo+bar"*) ;;
  *) echo "$name: FAIL (submit query)"; exit 1 ;;
esac

soft_out=$("$browser" --run --stats --settle-ms=50 "$work/soft-only.html" 2>&1)
printf '%s\n' "$soft_out"
case "$soft_out" in
  *"SOFT_OK hello world foo bar | one two three four five six seven eight"*) ;;
  *) echo "$name: FAIL (soft value)"; exit 1 ;;
esac
case "$soft_out" in
  *"layout.count=1 "*) ;;
  *) echo "$name: FAIL (soft triggered extra layout)"; exit 1 ;;
esac

hard_out=$("$browser" --run --stats --settle-ms=50 "$work/hard-only.html" 2>&1)
printf '%s\n' "$hard_out"
case "$hard_out" in
  *"HARD_OK "*) ;;
  *) echo "$name: FAIL (hard value)"; exit 1 ;;
esac
case "$hard_out" in
  *"layout.count=5 "*|*"layout.count=6 "*) ;;
  *) echo "$name: FAIL (hard did not trigger layout)"; exit 1 ;;
esac

echo "$name: PASS"
