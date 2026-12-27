#!/bin/sh
# Verifies that composed ToggleEvent and CommandEvent with a source inside a
# shadow tree do not propagate past the shadow host, while an outer source
# propagates normally and listener-triggered element removal stays safe.
# Last line: browser-toggle-command-source-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-toggle-command-source-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-toggle-command-source-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-toggle-source-shadow.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<div id="outer"></div>
<script>
function run(mode, Ctor, makeSrc, removeInListener) {
  var h = document.createElement('div');
  document.body.appendChild(h);
  var sr = h.attachShadow({ mode: mode });
  var a = document.createElement('div');
  var b = document.createElement('div');
  sr.appendChild(a);
  sr.appendChild(b);
  var log = [];
  a.addEventListener('x', function(e) {
    log.push('a:' + (e.source === a ? 'a' : e.source === b ? 'b' : e.source === outer ? 'outer' : String(e.source)));
    if (removeInListener) {
      a.remove();
      h.remove();
    }
  });
  h.addEventListener('x', function(e) {
    log.push('h:' + (e.source === outer ? 'outer' : String(e.source)));
  });
  document.body.addEventListener('x', function(e) {
    log.push('body:' + (e.source === outer ? 'outer' : String(e.source)));
  });
  a.dispatchEvent(new Ctor('x', { composed: true, bubbles: true, source: makeSrc(a, b, outer) }));
  return log.join(',');
}
var r1 = run('closed', ToggleEvent, function(a) { return a; }, false);
var r2 = run('open', ToggleEvent, function(a, b) { return b; }, false);
var r3 = run('closed', ToggleEvent, function(a, b, o) { return o; }, false);
var r4 = run('closed', CommandEvent, function(a) { return a; }, true);
var r5 = run('closed', CommandEvent, function(a, b) { return b; }, false);
var ok = (r1 === 'a:a' && r2 === 'a:b' && r3 === 'a:outer,h:outer,body:outer' && r4 === 'a:a' && r5 === 'a:b');
console.log((ok ? 'PASS' : 'FAIL') + ' r1=' + r1 + ' r2=' + r2 + ' r3=' + r3 + ' r4=' + r4 + ' r5=' + r5);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
