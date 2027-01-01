#!/bin/sh
# Verifies the suggestions of an input's datalist: typing opens the list with
# the options whose value or label holds what was typed; the arrows, Enter,
# Escape and Tab work it while the page hears none of them but the last; a row
# is chosen with the pointer; options a script adds after the typing show; a
# listener that takes the field or the list away is safe; an email list keeps
# its earlier addresses; values the input would not take are left out; a date
# and a color input show their options.
# Last line: browser-datalist-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-datalist-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-datalist-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-datalist.XXXXXX") || exit 1
fi

cat > "$work/events.js" <<'JS'
var i = document.getElementById('i');
document.addEventListener('keydown', function (e) { console.log('keydown [' + e.key + ']'); });
['input', 'change'].forEach(function (type) {
	i.addEventListener(type, function (e) { console.log(type + ' [' + i.value + ']' + (e.inputType ? ' typed' : '')); });
});
var f = document.getElementById('f');
if (f) f.addEventListener('submit', function (e) { console.log('submit'); e.preventDefault(); });
JS

cat > "$work/a.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; } input { font: 16px sans-serif; width: 200px; }</style>
<form id="f"><input id="i" list="d"><button id="b" type="button">b</button></form>
<datalist id="d"><option value="Apple"><option value="Apricot" label="fruit A"><option value="Banana" label="yellow">
<option value="Cherry" disabled><option value=""><option value="Date"><option value="grape apple"></datalist>
<script src="events.js"></script>
<script>
i.focus();
b.addEventListener('focus', function () { console.log('focus b'); });
</script>
HTML

cat > "$work/late.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" list="d"><datalist id="d"></datalist>
<script src="events.js"></script>
<script>
i.focus();
i.addEventListener('input', function (e) {
	if (!e.inputType) return;
	setTimeout(function () {
		for (var n = 0; n < 20; n++) {
			var o = document.createElement('option');
			o.value = 'x' + n;
			document.getElementById('d').appendChild(o);
		}
		console.log('added');
	}, 300);
});
</script>
HTML

cat > "$work/gone.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" list="d"><datalist id="d"><option value="xa"><option value="xb"></datalist>
<script src="events.js"></script>
<script>
i.focus();
i.addEventListener('input', function () {
	var what = location.hash;
	if (i.value !== 'x') return;
	setTimeout(function () {
		if (what === '#list') document.getElementById('d').remove();
		else if (what === '#type') i.type = 'password';
		else i.remove();
		console.log('gone');
	}, 100);
});
</script>
HTML

cat > "$work/email.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" type="email" multiple list="d">
<datalist id="d"><option value="bee@y.org"><option value="cow@y.org"><option value="not an address"></datalist>
<script src="events.js"></script>
<script>i.focus();</script>
HTML

cat > "$work/number.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" type="number" max="100" list="d">
<datalist id="d"><option value="150"><option value="abc"><option value="1e2"><option value="12"></datalist>
<script src="events.js"></script>
<script>i.focus();</script>
HTML

cat > "$work/date.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" type="date" min="2026-01-10" list="d">
<datalist id="d"><option value="2026-01-01"><option value="2026-02-01" label="February"><option value="2026-03-15"></datalist>
<script src="events.js"></script>
<script>i.focus();</script>
HTML

cat > "$work/color.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" type="color" list="d">
<datalist id="d"><option value="#ff0000" label="Red"><option value="#00FF00"><option value="red"></datalist>
<script src="events.js"></script>
<script>i.focus();</script>
HTML

cat > "$work/range.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; } input { width: 200px; margin: 0; }</style>
<input id="i" type="range" min="0" max="100" value="100" list="d">
<datalist id="d"><option value="0"><option value="25"><option value="50"><option value="200"></datalist>
<script src="events.js"></script>
<script>console.log('focus height=' + i.getBoundingClientRect().height);</script>
HTML

cat > "$work/picker.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<input id="i" list="d"><datalist id="d"><option value="one"><option value="two"></datalist>
<script src="events.js"></script>
<script>
i.focus();
document.addEventListener('keydown', function (e) { if (e.key === 'Meta') i.showPicker(); });
</script>
HTML

failed=0

# check NAME FILE KEYS [STEPS]: the events the page logs are the lines on stdin.
check() {
	label=$1
	file=$2
	keys=$3
	steps=${4:-}
	cat > "$work/$label.expected"
	set -- --run --width=800 --height=600 --settle-ms=1500
	[ -n "$keys" ] && set -- "$@" --key="$keys"
	[ -n "$steps" ] && set -- "$@" --steps="$steps"
	timeout 120 "$browser" "$@" "$work/$file" > "$work/$label.out" 2>&1
	status=$?
	grep -E '^(keydown|input|change|submit|focus|added|gone)' "$work/$label.out" > "$work/$label.got"
	if [ "$status" -eq 0 ] && cmp -s "$work/$label.expected" "$work/$label.got"; then
		echo "PASS $label"
	else
		echo "FAIL $label (status $status)"
		diff "$work/$label.expected" "$work/$label.got" | head -n 20
		failed=1
	fi
}

check second-row a.html "a,p,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [a]
input [a] typed
keydown [p]
input [ap] typed
input [Apricot]
change [Apricot]
EOF
check upper a.html "A,P,ArrowDown,Enter" <<'EOF'
keydown [A]
input [A] typed
keydown [P]
input [AP] typed
input [Apple]
change [Apple]
EOF
check wraps a.html "a,ArrowDown,ArrowDown,ArrowDown,ArrowDown,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [a]
input [a] typed
input [Apple]
change [Apple]
EOF
check up-is-last a.html "a,ArrowUp,Enter" <<'EOF'
keydown [a]
input [a] typed
input [grape apple]
change [grape apple]
EOF
check by-label a.html "y,e,l,ArrowDown,Enter" <<'EOF'
keydown [y]
input [y] typed
keydown [e]
input [ye] typed
keydown [l]
input [yel] typed
input [Banana]
change [Banana]
EOF
check no-row a.html "z,ArrowDown,Enter" <<'EOF'
keydown [z]
input [z] typed
keydown [ArrowDown]
keydown [Enter]
change [z]
submit
EOF
check enter-unhighlighted a.html "a,p,Enter" <<'EOF'
keydown [a]
input [a] typed
keydown [p]
input [ap] typed
keydown [Enter]
change [ap]
submit
EOF
check escape a.html "a,Escape,Escape" <<'EOF'
keydown [a]
input [a] typed
keydown [Escape]
EOF
check tab a.html "a,p,ArrowDown,Tab" <<'EOF'
keydown [a]
input [a] typed
keydown [p]
input [ap] typed
input [Apple]
change [Apple]
keydown [Tab]
focus b
EOF
check arrow-opens a.html "ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [ArrowDown]
input [Apple]
change [Apple]
EOF
check press-outside a.html "a,press@600:400,ArrowDown" <<'EOF'
keydown [a]
input [a] typed
change [a]
keydown [ArrowDown]
EOF
check row-press a.html "a,p" "click:60,66" <<'EOF'
keydown [a]
input [a] typed
keydown [p]
input [ap] typed
input [Apricot]
change [Apricot]
EOF
check late late.html "x,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [x]
input [x] typed
added
input [x1]
change [x1]
EOF
check gone-field gone.html "x,ArrowDown,Enter" <<'EOF'
keydown [x]
input [x] typed
change [x]
gone
keydown [ArrowDown]
keydown [Enter]
EOF
check email email.html "b,ArrowDown,Enter" <<'EOF'
keydown [b]
input [b] typed
input [bee@y.org]
change [bee@y.org]
EOF
check number number.html "1,ArrowDown,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [1]
input [1] typed
input [1e2]
change [1e2]
EOF
check date date.html "Space,ArrowDown,Enter" <<'EOF'
keydown [ ]
input [2026-02-01]
change [2026-02-01]
EOF
check color color.html "Space,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [ ]
input [#00ff00]
change [#00ff00]
EOF

# The thumb's middle of v is at x=18+1.84v: a press within 5 pixels of 25 (x=64) takes 25; x=100 is 45.
check range-ticks range.html "" "click:59,18;click:100,18;click:69,18;click:100,18;click:58,18;click:70,18" <<'EOF'
focus height=22
input [25]
change [25]
input [45]
change [45]
input [25]
change [25]
input [45]
change [45]
input [22]
change [22]
input [28]
change [28]
EOF

check show-picker picker.html "Meta,ArrowDown,Enter" <<'EOF'
keydown [Meta]
input [one]
change [one]
EOF

# The indicator at the field's right: its press opens the list, and the next closes it (the key then goes to the page).
check indicator picker.html "press@135:20,press@135:20,ArrowDown,Escape" <<'EOF'
keydown [ArrowDown]
EOF

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
