#!/bin/sh
# Checks that an inline block or a float inside an inline element moves with the
# lines around it when a button centers its content, or a table cell aligns it.
# Last line: browser-inline-block-centered-in-inline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-block-centered-in-inline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-inline-block-centered.XXXXXX")}
name=browser-inline-block-centered-in-inline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>inline blocks inside inline elements</title>
<style>
  body { margin: 0; }
  button { display: block; width: 40px; height: 40px; margin: 0; border: 0; padding: 0; font-size: 0; line-height: 0; }
  td { height: 40px; width: 40px; padding: 0; font-size: 0; line-height: 0; }
  .i { display: inline-block; position: relative; width: 24px; height: 24px; vertical-align: top; }
  .f { float: left; width: 24px; height: 24px; }
  .d { position: absolute; top: -4px; left: 12px; width: 8px; height: 8px; }
</style>
<button><span class="i"></span></button>
<button><icon-badge><span class="i"><span class="d"></span></span></icon-badge></button>
<button><b><i><em><span class="i"></span></em></i></b></button>
<button style="height:auto; min-height:40px"><b><span class="i"></span></b></button>
<div style="position:relative; height:40px"><button style="position:absolute; top:0; bottom:0; height:auto"><b><span class="i"></span></b></button></div>
<button><b><span class="f"></span></b></button>
<button><b><svg class="i" viewBox="0 0 24 24"><foreignObject width="24" height="24"><p>x</p></foreignObject></svg></b></button>
<table cellspacing="0">
  <tr><td style="vertical-align:middle"><span class="i"></span></td></tr>
  <tr><td style="vertical-align:middle"><b><span class="i"><span class="d"></span></span></b></td></tr>
  <tr><td style="vertical-align:bottom"><b><i><span class="i"></span></i></b></td></tr>
  <tr><td style="vertical-align:middle"><b><svg class="i" viewBox="0 0 24 24"><foreignObject width="24" height="24"><p>x</p></foreignObject></svg></b></td></tr>
</table>

<script>
var failed = 0;
function check(label, got, wanted) {
  if (Math.abs(got - wanted) < 0.1) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': ' + got + ', not ' + wanted);
    failed = 1;
  }
}
function top_of(element) { return element.getBoundingClientRect().top; }

document.querySelectorAll('button, td').forEach(function (holder, index) {
  var inner = holder.querySelector('.i, .f');
  var dot = holder.querySelector('.d');
  var wanted = holder.style.verticalAlign === 'bottom' ? 16 : 8;
  check(holder.localName + ' ' + index, top_of(inner) - top_of(holder), wanted);
  if (dot)
    check(holder.localName + ' ' + index + ' mark', top_of(dot) - top_of(holder), wanted - 4);
});

console.log(failed ? 'MAIN_FAIL' : 'MAIN_OK');
document.title = failed ? 'MAIN_FAIL' : 'MAIN_OK';
</script>
HTML

out=$("$browser" --run --settle-ms=50 "$work/test.html" 2>&1)
printf '%s\n' "$out"
case "$out" in
  *MAIN_OK*) ;;
  *) echo "$name: FAIL"; exit 1 ;;
esac

echo "$name: PASS"
