#!/bin/sh
# Verifies the colors a color input offers when its page gives none: a click or
# Space opens the list with the input's own color highlighted; the keys and the
# pointer choose one, with input and change; the color it has already tells the
# page nothing; Escape and a press outside close the list; readonly does not
# apply, and a disabled input opens nothing; a datalist's own colors come first.
# A label, click() and showPicker() open it too, without the focus; click()
# without the person's action, or of an input that is not shown, does not.
# Last line: browser-color-picker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-picker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-color-picker-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-color-picker.XXXXXX") || exit 1
fi
failed=0

# page NAME BODY: a page whose element i logs input and change, and whose document logs the keys.
page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
$2
<script>
var i = document.getElementById('i');
document.addEventListener('keydown', function (e) { console.log('TT keydown [' + e.key + ']'); });
['input', 'change'].forEach(function (type) {
	i.addEventListener(type, function () { console.log('TT ' + type + ' [' + i.value + ']'); });
});
</script>
HTML
}

# check LABEL PAGE STEPS: what the page logs is the lines on stdin.
check() {
	cat > "$work/$1.expected"
	timeout 120 "$browser" --run --width=800 --height=600 --settle-ms=1200 --steps="$3" "$work/$2.html" > "$work/$1.out" 2>&1
	status=$?
	grep '^TT ' "$work/$1.out" > "$work/$1.got"
	if [ "$status" -eq 0 ] && cmp -s "$work/$1.expected" "$work/$1.got"; then
		echo "PASS $1"
	else
		echo "FAIL $1 (status $status)"
		diff "$work/$1.expected" "$work/$1.got" | head -n 20
		failed=1
	fi
}

page plain '<input id="i" type="color">'
page red '<input id="i" type="color" value="#FF0000">'
page readonly '<input id="i" type="color" readonly>'
page disabled '<input id="i" type="color" disabled>'
page empty '<input id="i" type="color" list="d"><datalist id="d"><option value="red"></datalist>'
page list '<input id="i" type="color" list="d"><datalist id="d"><option value="#123456"></datalist>'
page label '<input id="i" type="color"><label for="i" style="position:absolute;left:100px;top:10px">label</label>'
page click '<input id="i" type="color"><button style="position:absolute;left:100px;top:10px" onclick="i.click()">click</button>'
page show '<input id="i" type="color"><button style="position:absolute;left:100px;top:10px" onclick="i.showPicker()">show</button>'
page used '<input id="i" type="color"><button style="position:absolute;left:100px;top:10px" onclick="i.click(); console.log(&quot;TT active &quot; + navigator.userActivation.isActive);">click</button>'
page moved '<input id="i" type="color"><button id="b" style="position:absolute;left:100px;top:10px" onclick="i.click(); setTimeout(function () { c.focus(); }, 0);">click</button><button id="c">c</button>'
page hidden '<input id="i" type="color" style="display:none"><button style="position:absolute;left:100px;top:10px" onclick="i.click()">click</button>'
page alone '<input id="i" type="color"><script>setTimeout(function () { document.getElementById("i").click(); }, 50);</script>'

# The list starts at the input's color: black is the first row, #ff0000 the eighth.
check keys plain "click:30,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check space plain "key:Tab;key:Space;key:ArrowUp;key:Enter" <<'EOF'
TT keydown [Tab]
TT keydown [ ]
TT input [#99004d]
TT change [#99004d]
EOF
check own-color red "click:30,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#990000]
TT change [#990000]
EOF
check row-press plain "click:30,20;click:60,60" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check same-color plain "click:30,20;key:Enter;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check escape plain "click:30,20;key:Escape;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check press-outside plain "click:30,20;click:600,500;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check readonly readonly "click:30,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check disabled disabled "click:30,20;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check unusable-list empty "click:30,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check own-list list "click:30,20;key:ArrowDown;key:ArrowDown;key:Enter" <<'EOF'
TT input [#123456]
TT change [#123456]
EOF
check label label "click:115,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check click click "click:115,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check show show "click:115,20;key:ArrowDown;key:Enter" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check click-row click "click:115,20;click:60,60" <<'EOF'
TT input [#333333]
TT change [#333333]
EOF
check click-escape click "click:115,20;key:Escape;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check click-outside click "click:115,20;click:600,500;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check action-used used "click:115,20" <<'EOF'
TT active false
EOF
check focus-moved moved "click:115,20;move:400,400;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check hidden hidden "click:115,20;key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF
check no-action alone "key:ArrowDown" <<'EOF'
TT keydown [ArrowDown]
EOF

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
