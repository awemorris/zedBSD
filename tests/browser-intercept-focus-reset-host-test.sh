#!/bin/sh
# When an intercepted navigation has finished and reset the focus, the next Tab
# starts at the body again: at the page's first button, not after the one that
# had the focus.
# Last line: browser-intercept-focus-reset-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-intercept-focus-reset-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-intercept-focus-reset-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-intercept-focus-reset}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!doctype html>
<button id="one">1</button><button id="two">2</button><button id="three">3</button>
<script>
document.addEventListener('focusin', function (e) { console.log('CHK focus ' + e.target.id); });
two.focus();
navigation.addEventListener('navigate', function (e) {
  e.intercept({ focusReset: 'after-transition', handler: function () { return Promise.resolve(); } });
});
navigation.navigate('#there').finished.then(function () {
  console.log('CHK active ' + (document.activeElement.id || document.activeElement.localName));
});
</script>
HTML
cat > "$work/want" <<'WANT'
CHK focus two
CHK active body
CHK focus one
WANT
timeout 60 "$browser" --run --settle-ms=300 --key=Tab --width=800 --height=600 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep -o 'CHK .*' "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
