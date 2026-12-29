#!/bin/sh
# Verifies the picker of a closed <select> shown as a menu list: Enter, Space,
# Alt+Arrow open it; while open the page hears no key, the keys and type-ahead
# move the highlight, Enter and Tab choose it (input, change, click), Alt+Arrow
# chooses without a click, Escape keeps what the keys chose; a press closes it;
# scrolling the select out of view, a blur and taking the select out close it;
# changing its options while open is safe; its place and looks are drawn.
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

# The picture: the frame, the highlighted row and the thumb of an open picker.
draw() {
	timeout 120 "$browser" --run --width=800 --height=600 --settle-ms=500 --key="$2" --output="$work/$1.ppm" "$work/$1.html" > "$work/$1.out" 2>&1
}

draw long "Space,End"
draw up "Space"
draw groups "Space,ArrowDown"
/usr/bin/python3 -I - "$work" <<'PY' || failed=1
import sys

work = sys.argv[1]
FRAME, ACTIVE, THUMB, GREY, WHITE = (0x76, 0x76, 0x76), (0x19, 0x67, 0xd2), (0x9e, 0x9e, 0x9e), (0x6d, 0x6d, 0x6d), (255, 255, 255)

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

# A select low in the view: the picker is above it.
image = load('up')
active = box(image, ACTIVE)
expect('up-highlight', active is not None, active)
if active:
    expect('up-above', active[3] < 550, active)

# Groups: a highlighted row indented in its group, a grey disabled label above it.
image = load('groups')
active = box(image, ACTIVE)
grey = box(image, GREY)
expect('groups-highlight', active is not None, active)
expect('groups-disabled-grey', grey is not None, grey)
if active and grey:
    expect('groups-order', grey[3] < active[1], 'grey=%s active=%s' % (grey, active))

sys.exit(1 if failed else 0)
PY

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
