#!/bin/sh
# Checks that a tag of very many attributes is parsed in a time that grows with
# their number (not with its square), and that a repeated attribute is dropped
# whatever the number of the attributes.
# Last line: browser-many-attributes-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-many-attributes}
[ -x "$browser" ] || { echo "browser-many-attributes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Tags of a few and of many attributes: the first of a name stays, and the order of the names does too.
cat > "$work/repeat.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + v); }
function parse(open, n, tail) {
  var s = '<' + open, i, d, e, names;
  for (i = 0; i < n; i++)
    s += ' a' + i + '=' + i;
  d = document.createElement('div');
  d.innerHTML = s + tail;
  e = d.firstChild;
  if (e.content)
    e = e.content.firstChild;
  names = e.getAttributeNames();
  return [names.length, names[0], names[names.length - 1], e.getAttribute('a0'), e.getAttribute('a' + (n - 1)), e.getAttribute('z')].join(' ');
}
[1, 15, 16, 17, 33, 1000].forEach(function (n) {
  T('repeat ' + n, parse('div', n, ' z=1 A0=x z=2 a' + (n - 1) + '=y z>'));
  T('svg ' + n, parse('svg viewbox=v', n, ' z=1 ViewBox=w a0=x xlink:href=p xlink:href=q z=2>'));
  T('template ' + n, parse('template><p', n, ' z a0=x z=2></p></template>'));
});
var b = '<b';
for (var i = 0; i < 40; i++)
  b += ' a' + i;
var d = document.createElement('div');
d.innerHTML = '<p>' + (b + '>').repeat(5) + '</p>x';
T('equal ones kept', d.querySelectorAll('b').length);
</script>
PAGE
for n in 1 15 16 17 33 1000; do
	last=$((n - 1))
	echo "@@ repeat $n = $((n + 1)) a0 z 0 $last 1"
	echo "@@ svg $n = $((n + 3)) viewBox xlink:href 0 $last 1"
	echo "@@ template $n = $((n + 1)) a0 z 0 $last "
done > "$work/expected"
echo "@@ equal ones kept = 8" >> "$work/expected"
timeout 60 "$browser" --run --settle-ms=300 "file://$work/repeat.html" > "$work/repeat.log" 2>&1
grep '^@@' "$work/repeat.log" > "$work/out"
diff "$work/expected" "$work/out" || failed=1

# The time of the processor for a page of each kind, without the attributes, with some and with four times as many.
cat > "$work/growth.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<script>
var part = location.hash.slice(1).split(','), n = +part[1], a = [], i, s, d = document.createElement('div');
for (i = 0; i < n; i++)
  a.push(' a' + i + '=1');
s = a.join('');
if (part[0] == 'html')
  d.innerHTML = '<div' + s + '>x</div>';
else if (part[0] == 'svg')
  d.innerHTML = '<svg' + s + '></svg>';
else
  d.innerHTML = '<b' + s + '>x<b' + s + '>x<b' + s + '>x';
console.log('@@ ' + d.firstChild.attributes.length);
</script>
PAGE
cat > "$work/growth.py" <<'PROGRAM'
import resource
import subprocess
import sys

browser, page, kind, count = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])


def used(n):
    """The seconds of the processor the page takes."""
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    run = subprocess.run([browser, "--run", "--settle-ms=300", "file://%s#%s,%d" % (page, kind, n)],
                         capture_output=True, text=True, timeout=300, check=False)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    if "@@ %d" % n not in run.stdout + run.stderr:
        sys.exit("%s %d: not parsed" % (kind, n))
    return after.ru_utime - before.ru_utime


base = used(0)
some = max(used(count) - base, 0.0)
many = used(4 * count) - base
print("%s: %d attributes %.2f s, %d attributes %.2f s (%.2f s without)" % (kind, count, some, 4 * count, many, base))
# A square makes 16 times as much of four times the attributes; the second is for what the machine does besides.
sys.exit(many > 7.0 * some + 1.0)
PROGRAM
for kind in html,20000 svg,20000 b,15000; do
	/usr/bin/python3 -I "$work/growth.py" "$browser" "$work/growth.html" "${kind%,*}" "${kind#*,}" || failed=1
done

if [ "$failed" -eq 0 ]; then
	echo "browser-many-attributes-host-test: PASS"
	exit 0
fi
echo "browser-many-attributes-host-test: FAIL"
exit 1
