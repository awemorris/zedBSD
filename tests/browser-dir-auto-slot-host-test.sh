#!/bin/sh
# Checks dir=auto in a shadow tree: a slot with dir=auto reads the nodes it is
# given, and a container with dir=auto takes the direction of the host where
# it meets a slot, whatever the slot is given.
# Last line: browser-dir-auto-slot-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-dir-auto-slot-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-dir-auto-slot-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-dir-auto-slot.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<div id="a"><template shadowrootmode="open"><p dir="auto"><slot></slot></p></template><span>אבג</span></div>
<div id="b" dir="rtl"><template shadowrootmode="open"><p dir="auto"><slot></slot></p></template><span>abc</span></div>
<div id="c" dir="rtl"><template shadowrootmode="open"><p><slot></slot></p></template><span>abc</span></div>
<div id="d"><template shadowrootmode="open"><slot dir="auto"></slot></template><span>אבג</span></div>
<script>
function say(id, inner) {
	var host = document.getElementById(id), box = host.shadowRoot.querySelector(inner);
	console.log('@ ' + id + ' ' + getComputedStyle(box).direction + ' ' + (box.matches(':dir(rtl)') ? 'rtl' : 'ltr') + ' ' + getComputedStyle(host.querySelector('span')).direction);
}
say('a', 'p'); say('b', 'p'); say('c', 'p'); say('d', 'slot');
document.querySelector('#d span').textContent = 'abc';
say('d', 'slot');
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" 2>&1 | grep '^@ ' > "$work/got"
cat > "$work/want" <<'TEXT'
@ a ltr ltr ltr
@ b rtl rtl rtl
@ c rtl rtl rtl
@ d rtl rtl rtl
@ d ltr ltr ltr
TEXT
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
