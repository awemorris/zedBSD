#!/bin/sh
# Checks the rectangles an IntersectionObserver tells of elements inside
# transformed boxes (page/geometry.c, page_intersections) on the Linux host:
# the target's, the intersection's and the root's are where the transforms
# around them put them, and what a box clips is cut where it is painted.  The
# page's own document and a frame's are measured, with and without the style
# thread.
# Last line: browser-observer-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-observer-transform-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-observer-transform-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-observer-transform.XXXXXX") || exit 1
fi
failures=0
outer=0

# Runs a page in both modes, watched by the target's window or (outer 1) the page's: its name, the target's and the intersection's rectangles (and the root's, when the options name one), the options, the body.
check() {
	{
		cat <<'HTML'
<!doctype html><html><head><style>
body{margin:0}.a{position:absolute}.b{width:100px;height:80px}
</style></head><body>
HTML
		printf '%s\n<script>\n' "$4"
		cat <<'JS'
function text(r){return [r.x,r.y,r.width,r.height].map(function(v){return Math.round(v*10)/10;}).join(",");}
function watch(target,options,outer){new (outer?window:target.ownerDocument.defaultView).IntersectionObserver(function(list){var e=list[0];console.log("RESULT "+text(e.boundingClientRect)+" "+text(e.intersectionRect)+(options.root?" "+text(e.rootBounds):""));},options).observe(target);}
JS
		printf 'addEventListener("load",function(){watch(window.f?f.contentDocument.getElementById("t"):t,%s,%s);});\n</script></body></html>\n' "$3" "$outer"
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

half='left:40px;top:20px;width:200px;height:200px;transform:scale(.5)'
check none '40,20,300,300 40,20,100,300' '{}' '<div class=a style="left:40px;top:20px;width:100px;overflow-x:clip"><div class=b id=t style="width:300px;height:300px"></div></div>'
check own '70,35,40,50 70,35,40,50' '{}' '<div class="a b" id=t style="left:40px;top:20px;transform:scale(.5) rotate(90deg)"></div>'
check scale '100,80,50,40 100,80,50,40' '{}' "<div class=a style='$half'><div class=b id=t style='margin:20px'></div></div>"
check nested '113.8,90,25,20 113.8,90,25,20' '{}' "<div class=a style='$half'><div style='transform:scale(.5);width:150px'><div class=b id=t style='margin:20px'></div></div></div>"
check turned '138.4,76.7,126.6,119.3 138.4,76.7,126.6,119.3' '{}' '<div class=a style="left:140px;top:120px;width:200px;height:100px;transform:rotate(30deg)"><div class=b id=t></div></div>'
check clip '90,70,150,150 90,70,50,50' '{}' "<div class=a style='$half'><div style='width:100px;height:100px;overflow:hidden'><div class=b id=t style='width:300px;height:300px'></div></div></div>"
check axis '90,70,150,150 90,70,50,150' '{}' "<div class=a style='$half'><div style='width:100px;height:100px;overflow-x:clip'><div class=b id=t style='width:300px;height:300px'></div></div></div>"
check large34 '0,0,680,170 0,0,340,170' '{}' '<div class=a style="left:0;top:0;width:10px;height:10px;transform-origin:0 0;transform:scale(34)"><div style="width:10px;overflow-x:clip"><div id=t style="width:20px;height:5px"></div></div></div>'
check large40 '0,0,800,200 0,0,400,200' '{}' '<div class=a style="left:0;top:0;width:10px;height:10px;transform-origin:0 0;transform:scale(40)"><div style="width:10px;overflow-x:clip"><div id=t style="width:20px;height:5px"></div></div></div>'
check large40y '0,0,200,800 0,0,200,400' '{}' '<div class=a style="left:0;top:0;width:10px;height:10px;transform-origin:0 0;transform:scale(40)"><div style="height:10px;overflow-y:clip"><div id=t style="width:5px;height:20px"></div></div></div>'
check around '-10,-30,200,160 40,20,100,100' '{}' '<div class=a style="left:40px;top:20px;width:100px;height:100px;overflow:hidden"><div style="transform:scale(2);width:100px;height:100px"><div class=b id=t></div></div></div>'
check margin '-150,-110,300,300 20,20,130,170' '{rootMargin:"-20px"}' '<div class=a style="left:-100px;top:-60px;width:200px;height:200px;transform:scale(1.5)"><div id=t style="width:200px;height:200px"></div></div>'
check scrolled '90,55,50,40 90,70,50,25' '{}' "<div class=a style='$half'><div id=s style='width:150px;height:100px;overflow:hidden'><div style='height:60px'></div><div class=b id=t></div><div style='height:500px'></div></div></div><script>s.scrollTop=90</script>"
check root '77.5,75,50,40 77.5,75,50,20 77.5,45,75,50' '{root:r}' '<div id=r class=a style="left:40px;top:20px;width:150px;height:100px;overflow:hidden;transform:scale(.5)"><div style="height:60px"></div><div class=b id=t></div></div>'
check below '2.5,-30,150,120 50,30,102.5,60 50,30,130,80' '{root:r,rootMargin:"-10px"}' '<div id=r class=a style="left:40px;top:20px;width:150px;height:100px;overflow:hidden"><div style="transform:scale(1.5);width:150px;height:200px"><div class=b id=t></div></div></div>'
check frame '75,20,150,40 75,20,125,40' '{}' '<iframe id=f class=a style="border:0;left:-50px;top:20px;width:200px;height:200px" srcdoc="<body style=margin:0><div style=transform:scale(.5);width:300px><div id=t style=width:300px;height:80px></div></div>"></iframe>'

# An iframe that transforms turn, shrink or enlarge, itself or around it: what is seen is told where the frame's document has it.
inner='<body style=margin:0><div id=t style=width:300px;height:80px></div>'
frame='id=f class=a style="border:0;top:20px;width:200px;height:200px;left:'
check frame-shrunk '0,0,300,80 140,0,60,80' '{}' "<iframe ${frame}-120px;transform:scale(.5)\" srcdoc='$inner'></iframe>"
check frame-grown '0,0,300,80 75,40,125,40' '{}' "<iframe ${frame}-50px;transform:scale(2)\" srcdoc='$inner'></iframe>"
check frame-turned '0,0,300,80 0,0,200,50' '{}' "<iframe ${frame}-150px;transform:rotate(90deg)\" srcdoc='$inner'></iframe>"
check frame-margin '0,0,300,80 120,0,80,80' '{rootMargin:"10px"}' "<iframe ${frame}-120px;transform:scale(.5)\" srcdoc='$inner'></iframe>"
check frame-above '0,0,300,80 140,0,60,80' '{}' "<div class=a style='left:-120px;top:0;width:200px;height:220px;transform:scale(.5)'><iframe ${frame}0\" srcdoc='$inner'></iframe></div>"
check frame-clip '0,0,300,80 0,0,120,80' '{}' "<div class=a style='left:40px;top:0;width:200px;height:220px;transform:scale(.5)'><div style='width:120px;height:220px;overflow:hidden;position:relative'><iframe ${frame}0\" srcdoc='$inner'></iframe></div></div>"

# An element in a frame, looked at by an observer of the page, as by one of the frame.
outer=1
check outer '0,0,300,80 120,0,80,80' '{}' "<iframe ${frame}-120px\" srcdoc='$inner'></iframe>"
check outer-shrunk '0,0,300,80 140,0,60,80' '{}' "<iframe ${frame}-120px;transform:scale(.5)\" srcdoc='$inner'></iframe>"
check outer-margin '0,0,300,80 110,0,90,80' '{rootMargin:"10px"}' "<iframe ${frame}-120px\" srcdoc='$inner'></iframe>"

if [ "$failures" -eq 0 ]; then
	echo "browser-observer-transform-host-test: PASS"
	exit 0
fi
echo "browser-observer-transform-host-test: FAIL"
exit 1
