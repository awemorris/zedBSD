#!/bin/sh
# Verifies the picker of a closed <select> shown as a menu list: Enter, Space,
# Alt+Arrow and a press open it; a press and a drag, a release, a tap and the
# wheel choose and scroll in it, and take nothing to the page; a long list is
# also scrolled by the pixel by the program's scroll gesture of a finger (in a
# frame of another origin too); while open the page hears no key, the keys and type-ahead
# move the highlight, Enter and Tab choose it (input, change, click), Alt+Arrow
# chooses without a click, Escape keeps what the keys chose; a press closes it;
# scrolling the select out of view, a blur and taking the select out close it;
# changing its options while open is safe; its place and looks are drawn;
# showPicker() opens it, and throws in a frame of another origin; a frame of
# another origin, which runs in an agent of its own, has its picker too.
# Last line: browser-select-picker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-select-picker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-select-picker-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-select-picker.XXXXXX") || exit 1
fi

# The events a page logs, and the select's usual options.
cat > "$work/events.js" <<'JS'
var s = document.getElementById('s');
document.addEventListener('keydown', function (e) { console.log('keydown [' + e.key + ']'); });
['input', 'change'].forEach(function (type) {
	s.addEventListener(type, function () { console.log(type + ' idx=' + s.selectedIndex); });
});
s.addEventListener('click', function (e) {
	var r = s.getBoundingClientRect();
	var corner = e.clientX === Math.floor(r.left) && e.clientY === Math.floor(r.top);
	console.log('click b=' + e.button + ' corner=' + corner);
});
JS

cat > "$work/a.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<form id="f"><select id="s">
<option>Apple</option><option disabled>Banana</option>
<optgroup label="G"><option>Cherry</option><option>Date</option></optgroup>
<option hidden>Hidden</option><option>Elder</option>
</select></form>
<script src="events.js"></script>
<script>
document.getElementById('f').addEventListener('submit', function (e) { console.log('submit'); e.preventDefault(); });
s.focus();
</script>
HTML

cat > "$work/replace.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"><option>A</option><option>B</option><option>C</option></select>
<script src="events.js"></script>
<script>
var count = 0;
function again() {
	count++;
	var tail = count < 200 ? count : 'z';
	s.innerHTML = '<optgroup label="G"><option>A' + tail + '</option></optgroup><option>B' + tail + '</option><option>C' + tail + '</option>';
	if (count % 3 === 0) s.options[1].disabled = true;
	if (count < 200) { setTimeout(again, 1); return; }
	s.options[1].disabled = false;
	console.log('replaced ' + count);
}
document.addEventListener('keydown', function (e) { if (e.key === ' ') setTimeout(again, 1); });
s.focus();
</script>
HTML

cat > "$work/remove.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"><option>A</option><option>B</option><option>C</option></select>
<script src="events.js"></script>
<script>
document.addEventListener('keydown', function (e) {
	if (e.key === ' ') setTimeout(function () { s.remove(); console.log('removed'); }, 1);
});
s.focus();
</script>
HTML

cat > "$work/scroll.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; }</style>
<select id="s"><option>A</option><option>B</option><option>C</option></select>
<button id="b">b</button>
<script src="events.js"></script>
<script>
s.focus();
document.addEventListener('keydown', function (e) {
	if (e.key !== ' ') return;
	setTimeout(function () {
		if (location.hash === '#far') scrollTo(0, 500);
		else if (location.hash === '#blur') s.blur();
		else scrollTo(0, 20);
		console.log('moved ' + scrollY);
	}, 1);
});
</script>
HTML

cat > "$work/long.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"></select>
<script>
var s = document.getElementById('s');
for (var i = 1; i <= 30; i++) { var o = document.createElement('option'); o.textContent = 'Opt' + i; s.appendChild(o); }
s.focus();
</script>
HTML

cat > "$work/up.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<div style="height: 540px"></div>
<select id="s"><option>One</option><option>Two</option><option>Three</option><option>Four</option><option>Five</option><option>Six</option></select>
<script>document.getElementById('s').focus();</script>
HTML

cat > "$work/groups.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"><option>Apple</option><option disabled>Banana</option>
<optgroup label="Group"><option>Cherry</option><option>Date</option></optgroup></select>
<script>document.getElementById('s').focus();</script>
HTML

failed=0

# check MODE NAME FILE KEYS: the events the page logs are the lines on stdin.
check() {
	mode=$1
	label=$2
	file=$3
	keys=$4
	flag=""
	[ "$mode" = "threads" ] && flag="--threads"
	cat > "$work/$label.expected"
	timeout 120 "$browser" $flag --run --width=800 --height=600 --settle-ms=1500 --key="$keys" "$work/$file" > "$work/$mode-$label.out" 2>&1
	grep -E '^(keydown|input|change|click|submit|replaced|removed|moved)' "$work/$mode-$label.out" > "$work/$mode-$label.got"
	if cmp -s "$work/$label.expected" "$work/$mode-$label.got"; then
		echo "[$mode] PASS $label"
	else
		echo "[$mode] FAIL $label"
		diff "$work/$label.expected" "$work/$mode-$label.got" | head -n 20
		failed=1
	fi
}

for mode in single threads; do
	check "$mode" space-arrows-enter a.html "Space,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [ ]
input idx=3
change idx=3
click b=-1 corner=true
EOF
	check "$mode" escape-after-move a.html "Space,ArrowDown,Escape" <<'EOF'
keydown [ ]
input idx=2
change idx=2
EOF
	check "$mode" escape-unmoved a.html "Space,Escape,ArrowDown" <<'EOF'
keydown [ ]
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	check "$mode" enter-end-tab a.html "Enter,End,Tab,ArrowUp" <<'EOF'
keydown [Enter]
input idx=5
change idx=5
click b=-1 corner=true
keydown [ArrowUp]
input idx=3
change idx=3
EOF
	check "$mode" alt-arrows a.html "alt+ArrowDown,ArrowDown,alt+ArrowUp" <<'EOF'
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	check "$mode" type-ahead a.html "Space,d,Enter" <<'EOF'
keydown [ ]
input idx=3
change idx=3
click b=-1 corner=true
EOF
	check "$mode" page-keys a.html "Space,PageDown,PageUp,PageDown,Home,End,Enter" <<'EOF'
keydown [ ]
input idx=5
change idx=5
click b=-1 corner=true
EOF
	check "$mode" press-closes a.html "Space,ArrowDown,press@600:400,ArrowDown" <<'EOF'
keydown [ ]
input idx=2
change idx=2
keydown [ArrowDown]
input idx=3
change idx=3
EOF
	check "$mode" replace replace.html "Space,ArrowDown,ArrowDown,Enter" <<'EOF'
keydown [ ]
replaced 200
input idx=2
change idx=2
click b=-1 corner=true
EOF
	check "$mode" remove remove.html "Space,ArrowDown" <<'EOF'
keydown [ ]
removed
keydown [ArrowDown]
EOF
	# The picker follows the page when the page is painted (a view of its own threads draws between the keys).
	[ "$mode" = "single" ] && continue
	check "$mode" small-scroll scroll.html "Space,ArrowDown,Enter" <<'EOF'
keydown [ ]
moved 20
input idx=1
change idx=1
click b=-1 corner=true
EOF
	check "$mode" far-scroll "scroll.html#far" "Space,ArrowDown" <<'EOF'
keydown [ ]
moved 500
keydown [ArrowDown]
input idx=1
change idx=1
EOF
	check "$mode" blur "scroll.html#blur" "Space,ArrowDown" <<'EOF'
keydown [ ]
moved 0
keydown [ArrowDown]
EOF
done

# The pointer and the fingers: the events the page hears.  The rows of the
# picker of pointer.html are 17 px from y 29: Apple 37, Banana 54, G 71,
# Cherry 88, Date 105, Elder 122.
cat > "$work/pointer.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; }</style>
<select id="s">
<option>Apple</option><option disabled>Banana</option>
<optgroup label="G"><option>Cherry</option><option>Date</option></optgroup>
<option hidden>Hidden</option><option>Elder</option>
</select>
<script>
var s = document.getElementById('s');
var id = -1;
['pointerdown', 'mousedown', 'focus', 'pointerup', 'mouseup', 'contextmenu', 'lostpointercapture', 'input', 'change', 'keydown'].forEach(function (type) {
	s.addEventListener(type, function (e) {
		if (type === 'input' || type === 'change') console.log(type + ' idx=' + s.selectedIndex);
		else if (type === 'keydown') console.log('keydown [' + e.key + ']');
		else console.log(type);
	});
});
document.addEventListener('wheel', function () { console.log('wheel'); });
s.addEventListener('pointerdown', function (e) {
	id = e.pointerId;
	if (location.hash === '#cap') s.setPointerCapture(e.pointerId);
});
s.addEventListener('click', function (e) {
	var r = s.getBoundingClientRect();
	var corner = e.clientX === Math.floor(r.left) && e.clientY === Math.floor(r.top);
	var held = location.hash === '#cap' ? ' captured=' + s.hasPointerCapture(id) : '';
	console.log('click b=' + e.button + (e.button < 0 ? ' corner=' + corner : '') + held);
});
</script>
HTML

cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; } iframe { border: 0; width: 300px; height: 200px; }</style>
<iframe src="inner.html"></iframe>
HTML
cat > "$work/inner.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"><option>One</option><option>Two</option><option>Three</option></select>
<script>
var s = document.getElementById('s');
['input', 'change'].forEach(function (type) {
	s.addEventListener(type, function () { console.log('frame ' + type + ' idx=' + s.selectedIndex); });
});
s.addEventListener('click', function (e) { console.log('frame click b=' + e.button); });
</script>
HTML

# steps MODE NAME FILE STEPS: the events and answers are the lines on stdin.
steps() {
	mode=$1
	label=$2
	file=$3
	list=$4
	flag=""
	[ "$mode" = "threads" ] && flag="--threads"
	cat > "$work/$label.expected"
	timeout 120 "$browser" $flag --run --width=800 --height=600 --settle-ms=800 --steps="$list" "$work/$file" > "$work/$mode-$label.out" 2>&1
	grep -E '^(pointerdown|mousedown|focus|pointerup|mouseup|click|contextmenu|lostpointercapture|input|change|keydown|wheel|scrolled|frame|show|button|ZRUN)' "$work/$mode-$label.out" > "$work/$mode-$label.got"
	if cmp -s "$work/$label.expected" "$work/$mode-$label.got"; then
		echo "[$mode] PASS $label"
	else
		echo "[$mode] FAIL $label"
		diff "$work/$label.expected" "$work/$mode-$label.got" | head -n 20
		failed=1
	fi
}

# The events of a click that opens the picker.
opened='pointerdown
mousedown
focus
pointerup
mouseup
click b=0'

for mode in single threads; do
	steps "$mode" click-then-row pointer.html "click:30,20;click:30,105" <<EOF
$opened
input idx=3
change idx=3
pointerup
mouseup
click b=-1 corner=true
EOF
	steps "$mode" drag-to-row pointer.html "down:30,20;move:30,88;up:30,88" <<'EOF'
pointerdown
mousedown
focus
input idx=2
change idx=2
pointerup
mouseup
click b=-1 corner=true
EOF
	steps "$mode" drag-captured "pointer.html#cap" "down:30,20;move:30,88;up:30,88" <<'EOF'
pointerdown
mousedown
focus
input idx=2
change idx=2
pointerup
mouseup
lostpointercapture
click b=-1 corner=true captured=false
EOF
	steps "$mode" press-outside pointer.html "click:30,20;click:350,225;key:ArrowDown" <<EOF
$opened
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	steps "$mode" press-select-again pointer.html "click:30,20;click:30,20;key:ArrowDown" <<EOF
$opened
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	steps "$mode" release-outside pointer.html "click:30,20;down:30,88;up:350,225;key:Enter" <<EOF
$opened
input idx=2
change idx=2
click b=-1 corner=true
EOF
	steps "$mode" right-button-row pointer.html "click:30,20;down:30,105,r;up:30,105,r" <<EOF
$opened
input idx=3
change idx=3
pointerup
mouseup
click b=-1 corner=true
EOF
	steps "$mode" hover-escape pointer.html "click:30,20;move:30,122;key:Escape" <<EOF
$opened
EOF
	steps "$mode" hover-enter pointer.html "click:30,20;move:30,122;key:Enter" <<EOF
$opened
input idx=5
change idx=5
click b=-1 corner=true
EOF
	steps "$mode" wheel-outside pointer.html "click:30,20;wheel:350,225,40;key:ArrowDown" <<EOF
$opened
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	steps "$mode" gesture-held pointer.html "click:30,20;gesture:350,225,40" <<EOF
$opened
ZRUN scroll-target 2 kind=held
EOF
	steps "$mode" gesture-closed pointer.html "gesture:350,225,40" <<'EOF'
ZRUN scroll-target 1 kind=page
EOF
	steps "$mode" touch-row pointer.html "click:30,20;touch:1,30,105,down;touch:1,30,105,up;tap:1,30,105" <<EOF
$opened
ZRUN touch-action 1 actions=0x0
input idx=3
change idx=3
pointerup
mouseup
click b=-1 corner=true
EOF
	steps "$mode" touch-outside pointer.html "click:30,20;touch:2,350,225,down;touch:2,350,225,up;tap:2,350,225;key:ArrowDown" <<EOF
$opened
ZRUN touch-action 2 actions=0x0
keydown [ArrowDown]
input idx=2
change idx=2
EOF
	steps "$mode" frame-row frame.html "click:40,30;click:40,64" <<'EOF'
frame click b=0
frame input idx=1
frame change idx=1
frame click b=-1
EOF
done

# A list longer than it shows, scrolled by the program's gesture.  Its rows are
# 17 px from y 29 and 20 of its 60 show: the last row's middle is at 360, and
# 3.5 rows are 59.5 px.  The list is then between rows (the fourth row's lower
# half at the top), so a tap at 59, the second row's place, chooses the sixth
# option.
cat > "$work/finger.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; }</style>
<select id="s"></select>
<script>
var s = document.getElementById('s');
for (var i = 1; i <= 60; i++) { var o = document.createElement('option'); o.textContent = 'Opt' + i; s.appendChild(o); }
['input', 'change'].forEach(function (type) {
	s.addEventListener(type, function () { console.log(type + ' idx=' + s.selectedIndex); });
});
addEventListener('scroll', function () { console.log('scrolled ' + scrollY); });
</script>
HTML
cat > "$work/short.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; }</style>
<select id="s"><option>One</option><option>Two</option><option>Three</option><option>Four</option><option>Five</option></select>
HTML

# tap_at Y: a finger's tap on the list at that y.
tap_at() {
	printf 'touch:1,30,%s,down;touch:1,30,%s,up;tap:1,30,%s' "$1" "$1" "$1"
}

# finger MODE NAME ANSWERS INDEX STEPS: the gestures' answers, then a tap on the
# open list that chooses the row INDEX.
finger() {
	printf '%s\nZRUN touch-action 1 actions=0xc\ninput idx=%s\nchange idx=%s\n' "$3" "$4" "$4" > "$work/$2.answers"
	steps "$1" "$2" finger.html "$5" < "$work/$2.answers"
}

# The answers of a gesture that begins at the top, and of one at the end.
kept='ZRUN scroll-target 2 kind=inner
ZRUN scroll-place 2 kind=inner y=0 high=680'
again='ZRUN scroll-target 3 kind=inner
ZRUN scroll-place 3 kind=inner y=680 high=680'
for mode in single threads; do
	steps "$mode" finger-answer finger.html "click:30,20;touch:1,30,105,down" <<'LINES'
ZRUN touch-action 1 actions=0xc
LINES
	steps "$mode" finger-gesture finger.html "click:30,20;gesture:30,105,40" <<'LINES'
ZRUN scroll-target 2 kind=inner
LINES
	finger "$mode" finger-half-row "$kept" 5 "click:30,20;gesture:30,105,10,59.5;$(tap_at 59)"
	finger "$mode" finger-end "$kept" 59 "click:30,20;gesture:30,105,10,65000;$(tap_at 360)"
	finger "$mode" finger-past-end "$kept
$again" 59 "click:30,20;gesture:30,105,10,65000;gesture:30,105,10,50;$(tap_at 360)"
	finger "$mode" finger-back-to-top "$kept
$again" 1 "click:30,20;gesture:30,105,10,65000;gesture:30,105,-10,-65000;$(tap_at 54)"
	finger "$mode" finger-then-key "$kept" 1 "click:30,20;gesture:30,105,10,59.5;key:ArrowDown;$(tap_at 37)"
	finger "$mode" finger-then-wheel-down "$kept" 5 "click:30,20;gesture:30,105,10,59.5;wheel:30,105,17;$(tap_at 59)"
	finger "$mode" finger-then-wheel-up "$kept" 3 "click:30,20;gesture:30,105,10,59.5;wheel:30,105,-17;$(tap_at 37)"
	steps "$mode" finger-short short.html "click:30,20;touch:1,30,60,down;touch:1,30,60,up;gesture:30,60,40" <<'LINES'
ZRUN touch-action 1 actions=0x0
ZRUN scroll-target 4 kind=held
LINES
done

# A tap opens the picker and chooses nothing.
timeout 120 "$browser" --run --width=800 --height=600 --settle-ms=800 --steps="touch:3,30,20,down;touch:3,30,20,up;tap:3,30,20;key:Enter" "$work/pointer.html" > "$work/tap-opens.out" 2>&1
if grep -q '^input' "$work/tap-opens.out" || ! grep -q '^click b=-1 corner=true' "$work/tap-opens.out"; then
	echo "FAIL tap-opens"
	failed=1
else
	echo "PASS tap-opens"
fi

# showPicker() of the select the fragment names (no element has the fragment's
# name, so the page does not scroll), from a click of the button.
cat > "$work/show.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; }</style>
<div><button id="b">Open</button></div>
<select id="s"><option>A</option><option>B</option><option>C</option></select>
<select id="list" size="2"><option>A</option><option>B</option></select>
<select id="off" disabled><option>A</option></select>
<select id="gone" hidden><option>A</option></select>
<div style="position: absolute; left: 10px; top: 2000px;"><select id="far"><option>A</option><option>B</option></select></div>
<script>
var name = location.hash.slice('#pick-'.length) || 's';
var target = document.getElementById(name);
function show() {
	try { target.showPicker(); console.log('show ' + name + ' ok'); }
	catch (e) { console.log('show ' + name + ' ' + e.name); }
}
show();
document.getElementById('b').addEventListener('click', function () {
	console.log('button click');
	show();
	if (name === 's') show();
});
document.addEventListener('keydown', function (e) { console.log('keydown [' + e.key + ']'); });
['input', 'change', 'click'].forEach(function (type) {
	target.addEventListener(type, function (e) {
		console.log(type === 'click' ? 'click b=' + e.button : type + ' idx=' + target.selectedIndex);
	});
});
</script>
HTML

# A frame of the page's origin, and a sandboxed one (of another origin).
cat > "$work/shown.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<button id="b">Open</button>
<select id="s"><option>One</option><option>Two</option></select>
<script>
var s = document.getElementById('s');
document.getElementById('b').addEventListener('click', function () {
	try { s.showPicker(); console.log('frame show ok'); }
	catch (e) { console.log('frame show ' + e.name + ': ' + e.message); }
});
s.addEventListener('change', function () { console.log('frame change idx=' + s.selectedIndex); });
</script>
HTML
cat > "$work/show-same.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; } iframe { border: 0; width: 300px; height: 200px; }</style>
<iframe src="shown.html"></iframe>
HTML
cat > "$work/show-cross.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; } iframe { border: 0; width: 300px; height: 200px; }</style>
<iframe sandbox="allow-scripts" src="shown.html"></iframe>
HTML

for mode in single threads; do
	steps "$mode" show-menu show.html "click:20,20;key:ArrowDown;key:Enter" <<'EOF'
show s NotAllowedError
button click
show s ok
show s NotAllowedError
input idx=1
change idx=1
click b=-1
EOF
	for unopened in list far; do
		steps "$mode" "show-$unopened" "show.html#pick-$unopened" "click:20,20;key:ArrowDown" <<EOF
show $unopened NotAllowedError
button click
show $unopened ok
keydown [ArrowDown]
EOF
	done
	steps "$mode" show-disabled "show.html#pick-off" "click:20,20" <<'EOF'
show off InvalidStateError
button click
show off InvalidStateError
EOF
	steps "$mode" show-hidden "show.html#pick-gone" "click:20,20" <<'EOF'
show gone NotAllowedError
button click
show gone NotSupportedError
EOF
	steps "$mode" show-frame show-same.html "click:30,30;key:ArrowDown;key:Enter" <<'EOF'
frame show ok
frame change idx=1
EOF
	steps "$mode" show-cross-origin show-cross.html "click:30,30" <<'EOF'
frame show SecurityError: Failed to execute 'showPicker' on 'HTMLSelectElement': showPicker() called from cross-origin iframe.
EOF
done

# A frame of another origin (served by another port), which runs in an agent of
# its own: its picker takes the pointer, the finger and the keys that go to the
# frame, and a press outside the frame closes it.  Its rows are 17 px from y 19.
cat > "$work/away.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin: 0">
<select id="s"><option>Apricot</option><option>B</option><option>C</option></select>
<script>
var s = document.getElementById('s');
['input', 'change'].forEach(function (type) {
	s.addEventListener(type, function () { console.log('frame ' + type + ' idx=' + s.selectedIndex); });
});
s.addEventListener('click', function (e) { console.log('frame click b=' + e.button); });
document.addEventListener('keydown', function (e) { console.log('frame keydown [' + e.key + ']'); });
</script>
HTML
cat > "$work/away-long.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin: 0">
<select id="s"></select>
<script>
var s = document.getElementById('s');
for (var i = 1; i <= 60; i++) { var o = document.createElement('option'); o.textContent = 'Opt' + i; s.appendChild(o); }
['input', 'change'].forEach(function (type) {
	s.addEventListener(type, function () { console.log('frame ' + type + ' idx=' + s.selectedIndex); });
});
s.addEventListener('click', function (e) { console.log('frame click b=' + e.button); });
</script>
HTML
/usr/bin/python3 -I - "$browser" "$work" <<'PY' || failed=1
import http.server, subprocess, sys, threading

browser, work = sys.argv[1:3]

class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **named):
        super().__init__(*args, directory=work, **named)

    def log_message(self, *args):
        pass

servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)
with open(work + '/outer.html', 'w') as out:
    out.write('<!DOCTYPE html><body style="margin:0"><iframe src="http://127.0.0.1:%d/away.html" style="width:300px;height:200px;border:0"></iframe>' % frame)

def chosen(index, click=True):
    lines = ['frame input idx=%d' % index, 'frame change idx=%d' % index]
    return lines + (['frame click b=-1'] if click else [])

opened = ['frame click b=0']
cases = [
    ('away-row', 'click:30,10;click:30,61', opened + chosen(2)),
    ('away-drag', 'down:30,10;move:30,61;up:30,61', chosen(2)),
    ('away-keys', 'click:30,10;key:ArrowDown;key:Enter', opened + chosen(1)),
    ('away-inside', 'click:30,10;key:ArrowDown;click:250,180;key:ArrowDown',
        opened + chosen(1, False) + ['frame keydown [ArrowDown]'] + chosen(2, False)),
    ('away-outside', 'click:30,10;key:ArrowDown;click:600,400', opened + chosen(1, False)),
    ('away-wheel', 'click:30,10;key:ArrowDown;wheel:250,180,40', opened + chosen(1, False)),
    ('away-hover', 'click:30,10;move:30,61;key:Enter', opened + chosen(2)),
    ('away-touch', 'click:30,10;touch:1,30,61,down;touch:1,30,61,up;tap:1,30,61', opened + chosen(2)),
]
failed = False
for label, steps, want in cases:
    result = subprocess.run([browser, '--run', '--threads', '--width=800', '--height=600', '--settle-ms=800', '--steps=' + steps,
        'http://127.0.0.1:%d/outer.html' % page], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
    text = result.stdout.decode('utf-8', 'replace')
    got = [line[line.index('frame '):].strip() for line in text.splitlines() if 'frame ' in line]
    if got == want:
        print('PASS ' + label)
    else:
        failed = True
        print('FAIL ' + label)
        print(' got ', got)
        print(' want', want)
# A long list in the frame, which shows 10 of its 60 rows: the last row's middle is at 180.
with open(work + '/outer-long.html', 'w') as out:
    out.write('<!DOCTYPE html><body style="margin:0"><iframe src="http://127.0.0.1:%d/away-long.html" style="width:300px;height:200px;border:0"></iframe>' % frame)
result = subprocess.run([browser, '--run', '--threads', '--width=800', '--height=600', '--settle-ms=800',
    '--steps=click:30,10;gesture:30,61,10,65000;touch:1,30,180,down;touch:1,30,180,up;tap:1,30,180',
    'http://127.0.0.1:%d/outer-long.html' % page], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
text = result.stdout.decode('utf-8', 'replace')
got = [line[line.index('frame '):].strip() for line in text.splitlines() if 'frame ' in line]
want = opened + chosen(59)
if got == want:
    print('PASS away-long')
else:
    failed = True
    print('FAIL away-long')
    print(' got ', got)
    print(' want', want)

sys.exit(1 if failed else 0)
PY

# The picture: the frame, the highlighted row and the thumb of an open picker.
draw() {
	timeout 120 "$browser" --run --width=800 --height=600 --settle-ms=500 --key="$2" --output="$work/$1.ppm" "$work/$1.html" > "$work/$1.out" 2>&1
}
draw_steps() {
	timeout 120 "$browser" --run --width=800 --height=600 --settle-ms=500 --steps="$3" --output="$work/$2.ppm" "$work/$1.html" > "$work/$2.out" 2>&1
}

# A select in a fixed header, and one whose page scrolls a little under its open picker.
for kind in fixed moved; do
	position=""
	distance=5
	if [ "$kind" = "fixed" ]; then
		position="position: fixed; left: 10px; top: 10px;"
		distance=300
	fi
	cat > "$work/$kind.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; height: 3000px; } select { $position }</style>
<select id="s"><option>A</option><option>B</option><option>C</option></select>
<script>
var s = document.getElementById('s');
s.focus();
document.addEventListener('keydown', function (e) { if (e.key === ' ') setTimeout(function () { scrollTo(0, $distance); }, 1); });
</script>
HTML
done

draw long "Space,End"
draw up "Space"
draw groups "Space,ArrowDown"
nudges="wheel:30,200,1"
for turn in $(seq 2 20); do
	nudges="$nudges;wheel:30,200,1"
done
draw_steps long opened "click:30,20"
draw_steps long wheeled "click:30,20;wheel:30,200,120"
draw_steps long nudged "click:30,20;$nudges"
draw_steps long between "click:30,20;gesture:30,105,1,8.5"
draw fixed "Space"
draw moved "Space"
/usr/bin/python3 -I - "$work" <<'PY' || failed=1
import sys

work = sys.argv[1]
FRAME, ACTIVE, THUMB, GREY, WHITE = (0x76, 0x76, 0x76), (0x19, 0x67, 0xd2), (0x9e, 0x9e, 0x9e), (0x80, 0x80, 0x80), (255, 255, 255)

def load(name):
    with open(work + '/' + name + '.ppm', 'rb') as f:
        data = f.read()
    parts = data.split(b'\n', 3)
    assert parts[0] == b'P6'
    width, height = [int(v) for v in parts[1].split()]
    pixels = parts[3]
    return width, height, lambda x, y: tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])

def box(image, color):
    width, height, at = image
    found = [(x, y) for y in range(height) for x in range(width) if at(x, y) == color]
    if not found:
        return None
    xs = [p[0] for p in found]
    ys = [p[1] for p in found]
    return min(xs), min(ys), max(xs), max(ys), len(found)

failed = False

def expect(label, good, detail):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', label, detail))
    if not good:
        failed = True

# 30 options: 20 rows show, the last one is highlighted and the thumb is at the bottom.
image = load('long')
active = box(image, ACTIVE)
thumb = box(image, THUMB)
expect('long-highlight', active is not None, active)
expect('long-thumb', thumb is not None, thumb)
if active and thumb:
    row = active[3] - active[1] + 1
    expect('long-rows', row >= 12 and row <= 30, 'row=%d' % row)
    expect('long-thumb-at-end', thumb[3] >= active[3] - 1, 'thumb=%s active=%s' % (thumb, active))
    expect('long-thumb-length', (thumb[3] - thumb[1] + 1) >= row, thumb)
    expect('long-20-rows', abs((active[3] + 1 - 20 * row) - (thumb[1] - (thumb[3] - thumb[1] + 1) // 2)) < 20 * row, 'row=%d' % row)

# The wheel over the list moves it by rows; the highlighted first option leaves it.
image = load('opened')
expect('opened-highlight', box(image, ACTIVE) is not None, box(image, ACTIVE))
for name in ('wheeled', 'nudged'):
    image = load(name)
    expect(name + '-scrolled', box(image, ACTIVE) is None and box(image, THUMB) is not None, box(image, ACTIVE))

# Half a row up (8.5 px of a 17 px row): only the bottom of the highlighted first
# row shows, at the top of the list.
whole = box(load('opened'), ACTIVE)
half = box(load('between'), ACTIVE)
expect('between-clipped', whole is not None and half is not None and half[1] == whole[1] and
    0 < half[3] - half[1] < whole[3] - whole[1] - 4, 'whole=%s half=%s' % (whole, half))

# A fixed select's picker stays with it as the page scrolls; another moves with its select.
still = box(load('fixed'), ACTIVE)
moved = box(load('moved'), ACTIVE)
expect('fixed-stays', still is not None and 26 <= still[1] <= 34, still)
expect('moved-follows', moved is not None and still is not None and still[1] - moved[1] >= 3, moved)

# A select low in the view: the picker is above it.
image = load('up')
active = box(image, ACTIVE)
expect('up-highlight', active is not None, active)
if active:
    expect('up-above', active[3] < 550, active)

# Groups: a highlighted row indented in its group, a grey disabled label above it:
# two rows above, with the group's label between.  The exact grey is looked for in
# that row only, since a smoothed edge of black letters elsewhere can be the same.
image = load('groups')
active = box(image, ACTIVE)
grey = box(image, GREY)
expect('groups-highlight', active is not None, active)
expect('groups-disabled-grey', grey is not None, grey)
if active:
    width, height, at = image
    row = active[3] - active[1] + 1
    band = [(x, y) for y in range(active[1] - 2 * row, active[1] - row) for x in range(width)
        if at(x, y) == GREY]
    expect('groups-order', len(band) > 0, 'grey-in-row=%d active=%s' % (len(band), active))

sys.exit(1 if failed else 0)
PY

# A key in a long list does not compute every option's style: in 5,000 options a
# key costs no more than three times what it costs in 100.
for count in 100 5000; do
	cat > "$work/many$count.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; }</style>
<select id="s"></select>
<script>
var s = document.getElementById('s');
var all = document.createDocumentFragment();
for (var i = 0; i < $count; i++) { var o = document.createElement('option'); o.textContent = 'Opt' + i; all.appendChild(o); }
s.appendChild(all);
s.focus();
</script>
HTML
done
downs=$(printf 'ArrowDown,%.0s' $(seq 1 50))
took() {
	begin=$(date +%s%N)
	timeout 300 "$browser" --run --width=800 --height=600 --settle-ms=500 --key="$2" "$work/$1" > /dev/null 2>&1
	end=$(date +%s%N)
	echo $(( (end - begin) / 1000000 ))
}
small_open=$(took many100.html Space)
small=$(took many100.html "Space,${downs%,}")
large_open=$(took many5000.html Space)
large=$(took many5000.html "Space,${downs%,}")
small_key=$(( (small - small_open) / 50 ))
large_key=$(( (large - large_open) / 50 ))
[ "$small_key" -lt 5 ] && small_key=5
if [ "$large_key" -le $(( small_key * 3 )) ]; then
	echo "PASS key-time 100: ${small_key} ms, 5000: ${large_key} ms (open ${small_open}, ${large_open} ms)"
else
	echo "FAIL key-time 100: ${small_key} ms, 5000: ${large_key} ms"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
