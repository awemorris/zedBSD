#!/bin/sh
# Checks that form controls whose text is wider than a length can tell (six
# million characters) are laid out and drawn as wide ones: a button and a
# select are not narrower than a part of their text, a field keeps its own
# width and a textarea of one long line has it to scroll.
# Last line: browser-long-field-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-long-field-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-long-field}
name=browser-long-field-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><script>
var text = 'x'.repeat(6 * 1024 * 1024), field = document.createElement('input'), usual;
document.body.append(field);
usual = field.offsetWidth;
function check(what, html, fill, wide) {
  var box = document.createElement('div'), control;
  box.innerHTML = html;
  document.body.append(box);
  control = box.firstChild;
  fill(control);
  console.log('CHK ' + what + ' ' + (wide(control) ? 'ok' : 'wrong ' + control.offsetWidth + ' ' + control.scrollWidth));
}
check('field', '<input>', e => { e.value = text; e.focus(); e.setSelectionRange(1, text.length); }, e => e.offsetWidth === usual);
check('right to left', '<input dir="rtl">', e => { e.value = text; }, e => e.offsetWidth === usual);
check('button', '<input type="button">', e => { e.value = text; }, e => e.offsetWidth > 1000000);
check('select', '<select><option></option></select>', e => { e.options[0].text = text; }, e => e.offsetWidth > 1000000);
check('textarea', '<textarea wrap="off"></textarea>', e => { e.value = text; }, e => e.scrollWidth > 1000000 && e.offsetWidth < 1000);
console.log('CHK end');
</script>
HTML
cat > "$work/expected" <<'EXPECTED'
CHK field ok
CHK right to left ok
CHK button ok
CHK select ok
CHK textarea ok
CHK end
EXPECTED

timeout 240 "$browser" --run --threads --settle-ms=3000 "$work/page.html" > "$work/out" 2>&1
status=$?
grep '^CHK ' "$work/out" > "$work/lines"
if [ "$status" -eq 0 ] && cmp -s "$work/expected" "$work/lines" && ! grep -q 'runtime error' "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
diff "$work/expected" "$work/lines"
echo "$name: FAIL"
exit 1
