#!/bin/sh
# Checks when a blank iframe the parser put in tells its load: before the script after it runs, so that a listener that script adds
# hears only the load of what it navigates the iframe to; the iframe's own onload attribute hears the blank one's.
# Last line: browser-iframe-parsed-load-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-parsed-load-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-parsed-load-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-iframe-parsed.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<script>function say(text) { console.log('@ ' + text); }</script>
<iframe id="a" onload="say('a blank')"></iframe><iframe id="b" src="about:blank"></iframe><iframe id="c" srcdoc="c" onload="say('c')"></iframe>
<script>
say('script');
b.onload = function () { say('b ' + b.contentDocument.body.textContent); };
b.srcdoc = 'later';
</script>
<div id="d"></div>
<script>
// One a script puts in told its load at once already.
d.innerHTML = '<iframe onload="say(\'d blank\')"></iframe>';
say('end');
</script>
HTML
got=$(timeout 60 "$browser" --run --settle-ms=1000 "$work/page.html" 2>&1 | grep '^@ ' | sort)
order=$(timeout 60 "$browser" --run --settle-ms=1000 "$work/page.html" 2>&1 | grep '^@ [ase]' | tr '\n' ' ')
want='@ a blank
@ b later
@ c
@ d blank
@ end
@ script'
if [ "$got" = "$want" ] && [ "$order" = '@ a blank @ script @ end ' ]; then
	echo "$name: PASS"
	exit 0
fi
echo "--- got"; echo "$got"; echo "$order"; echo "--- want"; echo "$want"
echo "$name: FAIL"
exit 1
