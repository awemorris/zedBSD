#!/bin/sh
# Checks the transition events of an element that has @keyframes animations
# too (page/page.c, the report of the transitions) on the Linux host: the
# frames of an animation, its end and a change of the value under it start
# no transition; a change of the value after the animation ended does, from
# the first task or frame after the animationend event on, but not one its
# listener makes; a change made together with the removal of the animation
# does not.  Each page counts its transitionrun events by property, with and
# without the style thread (the listener's only without it: with it a frame
# may come between the end and its event).
# Last line: browser-transition-keyframes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-keyframes-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-transition-keyframes}
[ -x "$browser" ] || { echo "browser-transition-keyframes-host-test: FAIL (build)"; exit 1; }
rm -rf "$work"
mkdir -p "$work" || exit 1
# The page and the whole output of what fails, in a directory of its own for each run: a later run does not take it away.
kept=$work-failed/$(date +%Y%m%d-%H%M%S)-$$
failures=0

# Writes a page: its style, then the script that calls act() (when the page has one) at the fourth tick and counts the events.
page() {
	{
		printf '<!doctype html><html><head><style>body{margin:0}\n%s\n</style></head><body><div id=e>x</div><script>\n' "$2"
		printf '%s\n' "$3"
		cat <<'JS'
var counts={};
document.addEventListener("transitionrun",function(ev){counts[ev.propertyName]=(counts[ev.propertyName]||0)+1;});
addEventListener("load",function(){var k=0;var h=setInterval(function(){document.body.getBoundingClientRect();if(k==4&&window.act)act();if(++k>=12){clearInterval(h);var d=document.createElement("pre");d.textContent="RESULT "+JSON.stringify(counts);document.body.appendChild(d);console.log(d.textContent);}},200);});
</script></body></html>
JS
	} > "$work/$1.html"
}

# Runs a page in both modes (or the ones given) and compares its counts with the ones expected.
check() {
	for mode in "" ${3---threads}; do
		timeout 60 "$browser" --run $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/$1.html" > "$work/out.log" 2>&1
		status=$?
		got=$(sed -n 's/.*RESULT \({.*}\).*/\1/p' "$work/out.log" | head -n 1)
		if [ "$got" != "$2" ]; then
			echo "FAIL: $1 ${mode:-(one thread)}: $got, not $2 (exit $status, kept in $kept)"
			mkdir -p "$kept"
			cp "$work/$1.html" "$kept/"
			{ echo "exit $status, wanted $2, got $got, load $(cat /proc/loadavg 2>/dev/null)"; cat "$work/out.log"; } > "$kept/$1${mode:---one-thread}.log"
			failures=$((failures + 1))
		fi
	done
}

page pulse '#e{width:100px;height:50px;transition:all 1s linear;animation:p 0.6s infinite alternate linear}
@keyframes p{from{width:150px;box-shadow:0 0 2px red}to{width:200px;box-shadow:0 0 12px red}}' ''
page under '#e{width:100px;height:50px;transition:all 1s linear;animation:p 0.6s infinite alternate linear}
#e.on{width:300px;height:80px}
@keyframes p{from{width:150px}to{width:200px}}' 'function act(){document.getElementById("e").className="on";}'
page ended '#e{width:100px;height:50px;transition:width 1s linear;animation:p 0.3s 1 linear}
@keyframes p{from{width:50px}to{width:300px}}' ''
page after '#e{width:100px;height:50px;transition:width 1s linear}
#e.a{animation:p 0.3s 1 linear}
@keyframes p{from{width:50px}to{width:300px}}' 'function act(){var e=document.getElementById("e");e.addEventListener("animationend",function(){setTimeout(function(){e.style.width="150px";},0);});e.className="a";}'
page frame '#e{width:100px;height:50px;transition:width 1s linear}
#e.a{animation:p 0.3s 1 linear}
@keyframes p{from{width:50px}to{width:300px}}' 'function act(){var e=document.getElementById("e");e.addEventListener("animationend",function(){requestAnimationFrame(function(){e.style.width="150px";});});e.className="a";}'
page gone '#e{width:100px;height:50px;transition:width 1s linear}
#e.a{animation:p 0.3s 1 linear}
@keyframes p{from{width:50px}to{width:300px}}' 'function act(){var e=document.getElementById("e");e.addEventListener("animationend",function(){setTimeout(function(){e.className="";e.style.width="150px";},0);});e.className="a";}'
page listener '#e{width:100px;height:50px;transition:width 1s linear}
#e.a{animation:p 0.3s 1 linear}
@keyframes p{from{width:50px}to{width:300px}}' 'function act(){var e=document.getElementById("e");e.addEventListener("animationend",function(){e.style.width="150px";});e.className="a";}'
page removed '#e{width:100px;height:50px;transition:all 1s linear;animation:p 0.6s infinite alternate linear}
#e.on{animation:none;width:300px}
@keyframes p{from{width:150px}to{width:200px}}' 'function act(){document.getElementById("e").className="on";}'

check pulse '{}'
check under '{"height":1}'
check ended '{}'
check after '{"width":1}'
check frame '{"width":1}'
check gone '{"width":1}'
check listener '{}' ''
check removed '{}'

if [ "$failures" -eq 0 ]; then
	echo "browser-transition-keyframes-host-test: PASS"
	exit 0
fi
echo "browser-transition-keyframes-host-test: FAIL"
exit 1
