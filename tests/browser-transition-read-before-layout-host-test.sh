#!/bin/sh
# Checks the transitions that start from a style a script read before any
# layout was made of it (page/page.c, the engines kept for what the styles
# change from; css/cascade.c, the style before) on the Linux host: a value
# read in the load event and changed after it moves, whether or not a script
# of the body read a style first, a sheet came after the read or the change
# is what gives the element its transition, and what was not displayed, or
# was taken out of the document and put back, jumps.  Each page is run with
# and without the style thread and tells whether the value is on its way, and
# how many transitions ran.
# Last line: browser-transition-read-before-layout-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-read-before-layout-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-transition-read-before-layout-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-transition-read.XXXXXX") || exit 1
fi
failures=0

# Runs a page in both modes: its name, what is expected, its body, and what the load event does (e is the element that changes).
check() {
	{
		cat <<'HTML'
<!doctype html><html><head><style>
.t{transition:opacity 4s linear}.t,.u{opacity:.1}.x{opacity:.2}.n{display:none}
</style></head><body>
HTML
		printf '%s\n<script>\n' "$3"
		cat <<'JS'
var runs=0;
function read(x){return getComputedStyle(x).opacity;}
document.addEventListener("transitionrun",function(){runs++;});
function tell(){var v=parseFloat(read(e));console.log("RESULT "+(v<=0.1?"start":v>=0.2?"end":"moves")+" "+runs);}
JS
		printf 'addEventListener("load",function(){%s\nsetTimeout(tell,800);});\n</script></body></html>\n' "$4"
	} > "$work/$1.html"
	for mode in "" --threads; do
		timeout 60 "$browser" --run $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/$1.html" > "$work/$1$mode.log" 2>&1
		status=$?
		got=$(sed -n 's/.*RESULT \(.*\)/\1/p' "$work/$1$mode.log" | head -n 1)
		if [ "$got" != "$2" ]; then
			echo "FAIL: $1 ${mode:-(one thread)}: $got, not $2 (exit $status, $work/$1$mode.log)"
			failures=$((failures + 1))
		fi
	done
}

check read 'moves 1' '<div id=e class=t>x</div>' 'read(e);e.className="t x";'
check body 'moves 1' '<div id=e class=t>x</div><script>getComputedStyle(document.body).opacity;</script>' 'read(e);e.className="t x";'
check sheet 'moves 1' '<div id=e class=t>x</div>' 'read(e);var s=document.createElement("style");s.textContent="@property --q{syntax:\"*\";inherits:false}.t{opacity:.2}";document.head.appendChild(s);'
check inserted 'moves 1' '<div id=p></div>' 'p.innerHTML="<div id=e class=t>x</div>";read(e);e.className="t x";'
check shown 'moves 1' '<div id=e class="t n">x</div>' 'read(e);e.className="t";read(e);e.className="t x";'
check late 'moves 1' '<div id=e class=u>x</div>' 'read(e);e.className="t x";'
check insertedlate 'moves 1' '<div id=p></div>' 'p.innerHTML="<div id=e class=u>x</div>";read(e);e.className="t x";'
check hidden 'end 0' '<div id=e class="t n">x</div>' 'read(e);e.className="t x";'
check hiddenabove 'end 0' '<div id=p class=n><div id=e class=u>x</div></div>' 'read(e);p.className="";e.className="t x";'
check moved 'end 0' '<div id=q></div><div id=e class=t>x</div>' 'read(e);q.appendChild(e);e.className="t x";'

if [ "$failures" -eq 0 ]; then
	echo "browser-transition-read-before-layout-host-test: PASS"
	exit 0
fi
echo "browser-transition-read-before-layout-host-test: FAIL"
exit 1
