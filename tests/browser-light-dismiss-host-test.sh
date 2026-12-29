#!/bin/sh
# Checks light dismiss: a press and a release outside an auto popover or a dialog closedby any close it, a press inside or a drag
# from inside to outside does not, the button that opened a popover closes it rather than opening it again, a modal dialog's
# backdrop is outside it, a press in a shadow tree is inside the popover around its host, and a finger taken away closes nothing.
# Last line: browser-light-dismiss-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-light-dismiss-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-light-dismiss-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-light-dismiss.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

cat > "$work/style.css" <<'CSS'
body{margin:0}
button{position:absolute;width:80px;height:30px;margin:0;padding:0}
[popover]{position:fixed;inset:auto;margin:0;padding:0;border:0;width:150px;height:80px}
dialog{position:fixed;left:100px;top:100px;margin:0;padding:0;border:0;width:200px;height:100px}
CSS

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
	printf '<!DOCTYPE html><meta charset="utf-8"><link rel="stylesheet" href="style.css"><body>\n' > "$work/$1.html"
	cat >> "$work/$1.html"
}

page popover <<'HTML'
<button id="b1" popovertarget="p1" style="left:10px;top:10px">1</button>
<div id="p1" popover style="left:100px;top:100px">one<div id="host" style="position:absolute;left:0;top:40px;width:60px;height:30px"></div></div>
<script>
host.attachShadow({ mode: 'closed' }).innerHTML = '<div style="width:60px;height:30px">s</div>';
function state() { setTimeout(function () { console.log('@ ' + (p1.matches(':popover-open') ? 1 : 0)); }, 0); }
addEventListener('pointerup', state, true);
addEventListener('pointercancel', state, true);
</script>
HTML
# Open, press inside, press in the shadow tree, drag from inside to outside, press the button again (closes), open, press outside.
run popover 'click:30,20;click:110,110;click:110,155;down:110,110;up:350,280;click:30,20;click:30,20;click:350,280' \
	'@ 1' '@ 1' '@ 1' '@ 1' '@ 0' '@ 1' '@ 0'

page touch <<'HTML'
<button id="b1" popovertarget="p1" style="left:10px;top:10px">1</button>
<div id="p1" popover style="left:100px;top:100px">one</div>
<script>
function state() { setTimeout(function () { console.log('@ ' + (p1.matches(':popover-open') ? 1 : 0)); }, 0); }
addEventListener('pointerup', state, true);
addEventListener('pointercancel', state, true);
</script>
HTML
# A finger taken away closes nothing; one lifted outside closes it.
run touch 'click:30,20;touch:2,350,280,down;touch:2,350,280,cancel;touch:3,350,280,down;touch:3,350,280,up' '@ 1' '@ 1' '@ 0'

page dialog <<'HTML'
<dialog id="d" closedby="any">d</dialog>
<button id="go" style="left:10px;top:10px">open</button>
<script>
var log = [];
go.onclick = function () { d.showModal(); };
d.addEventListener('cancel', function (e) { log.push('cancel' + e.cancelable); });
function state() { setTimeout(function () { console.log('@ ' + (d.open ? 1 : 0) + ' ' + log.join()); log = []; }, 0); }
addEventListener('pointerup', state, true);
</script>
HTML
# Open, press inside, drag from inside to the backdrop, press the backdrop.
run dialog 'click:30,20;click:150,150;down:150,150;up:350,280;click:350,280' '@ 1 ' '@ 1 ' '@ 1 ' '@ 0 canceltrue'

page closedby <<'HTML'
<dialog id="d" closedby="closerequest">d</dialog>
<button id="go" style="left:10px;top:10px">open</button>
<script>
go.onclick = function () { d.showModal(); };
function state() { setTimeout(function () { console.log('@ ' + (d.open ? 1 : 0)); d.closedBy = 'none'; }, 0); }
addEventListener('pointerup', state, true);
</script>
HTML
run closedby 'click:30,20;click:350,280;click:350,280' '@ 1' '@ 1' '@ 1'

if [ $failed = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
