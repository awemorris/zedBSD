#!/bin/sh
# Checks that the change event of a text control whose type changed while it
# was edited tells only what was typed after the change: none when the control
# is left at once, one when something was typed in the new type, and that
# :user-valid stays.
# Last line: browser-control-type-change-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-type-change-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-control-type-change-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

# A key goes to each control in turn; the step after a key changes the type or leaves the control.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<input id="a"><input id="b"><input id="c" value="5" type="number"><input id="d">
<script>
for (const e of [a, b, c, d]) {
  e.addEventListener('change', () => console.log('CHK', e.id, 'change', e.value, e.type));
  e.addEventListener('blur', () => console.log('CHK', e.id, 'blur', e.matches(':user-valid')));
}
const steps = [
  () => { a.type = 'password'; b.focus(); },
  () => { b.type = 'TEXT'; c.focus(); },
  () => { c.type = 'text'; },
  () => { d.focus(); },
  () => { d.type = 'password'; d.type = 'text'; d.blur(); },
];
addEventListener('keyup', () => steps.shift()());
a.focus();
</script>
HTML
cat > "$work/want" <<'WANT'
CHK a blur true
CHK b change y text
CHK b blur true
CHK c change 875 text
CHK c blur true
CHK d blur true
WANT
timeout 60 "$browser" --run --settle-ms=300 --key=x,y,7,8,z "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep -o 'CHK .*' "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
