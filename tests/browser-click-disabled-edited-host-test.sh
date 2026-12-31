#!/bin/sh
# Checks where a click of the user stops: an element in a disabled button hears the press, the release and the click, which end
# below the button and activate nothing, the button itself hears none of them; a link in what the user edits is not followed.
# Also: the names and values of a form's entries have no lone surrogates, and a hidden or a file input has no themed look.
# Last line: browser-click-disabled-edited-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-click-disabled-edited-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-click-disabled-edited-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-click-disabled.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

# run NAME STEPS WANT...: the page $work/NAME.html is driven by STEPS, and the lines "@ ..." it writes are WANT in order.
run() {
	name_of=$1
	steps=$2
	shift 2
	want=$(printf '%s\n' "$@")
	got=$(timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 --steps="$steps" "$work/$name_of.html" 2>&1 | grep '^@ ')
	if [ "$got" = "$want" ]; then
		echo "PASS $name_of"
	else
		echo "FAIL $name_of"
		echo "--- got"; echo "$got"; echo "--- want"; echo "$want"
		failed=1
	fi
}

page() {
	printf '<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}button,a,div.box{position:absolute;margin:0;padding:0;border:0}</style><body>\n' > "$work/$1.html"
	cat >> "$work/$1.html"
}

page disabled <<'HTML'
<div id="around"><button id="b" disabled style="left:10px;top:10px;width:200px;height:40px"><span id="s" style="position:absolute;left:0;top:0;width:60px;height:40px">in</span></button></div>
<script>
['mousedown', 'mouseup', 'click'].forEach(function (type) {
  [s, b, around, window].forEach(function (to) {
    to.addEventListener(type, function (e) { console.log('@ ' + type + ' ' + (to.id || 'window') + ' ' + e.composedPath().map(function (n) { return n.id; }).join()); }, true);
  });
});
around.addEventListener('pointerdown', function (e) { console.log('@ pointerdown ' + e.target.id); });
</script>
HTML
# In the span, then in the button outside it.
run disabled 'click:30,30;click:150,30' \
	'@ pointerdown s' '@ mousedown s s' '@ mouseup s s' '@ click s s' '@ pointerdown b'

page edited <<'HTML'
<a id="a" href="javascript:console.log('@ a')" style="left:10px;top:10px;width:100px;height:30px">one</a>
<a id="c" contenteditable href="javascript:console.log('@ c')" style="left:10px;top:60px;width:100px;height:30px">two</a>
<div contenteditable class="box" style="left:10px;top:110px"><a id="d" href="javascript:console.log('@ d')" style="width:100px;height:30px">three</a></div>
<div contenteditable class="box" style="left:10px;top:160px"><a id="e" contenteditable="false" href="javascript:console.log('@ e')" style="width:100px;height:30px">four</a></div>
HTML
run edited 'click:20,20;click:20,70;click:20,120;click:20,170' '@ a' '@ e'

page entries <<'HTML'
<form id="f"><input id="i"></form><input id="h" type="hidden"><input id="u" type="file"><input id="t">
<script>
i.name = 'n\ud800'; i.value = 'v\udc00';
var d = new FormData(f), e = Array.from(d)[0];
console.log('@ ' + (e[0] === 'n\ufffd') + ' ' + (e[1] === 'v\ufffd') + ' ' + d.has('n\ud800'));
d.append('a\ud800', 'b\ud800');
console.log('@ ' + (d.get('a\ufffd') === 'b\ufffd'));
console.log('@ ' + [h, u, t].map(function (x) { return getComputedStyle(x).appearance; }).join());
</script>
HTML
run entries 'click:390,290' '@ true true true' '@ true' '@ none,none,auto'

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
