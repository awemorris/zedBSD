#!/bin/sh
# Checks CSS transitions of rotate, clip-path, shape-outside and
# backdrop-filter against the values Chromium 156 gives: the values at the
# middle of the time and the pairs that only change at once, clip-path's url()
# and offset-path's shapes in transitions that allow the discrete values, a clip-path
# circle half way on the screen (software and Vulkan), the shared values a
# long clip-path transition of many boxes leaves behind, and the events.
# Last line: browser-transition-shapes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-shapes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-transition-shapes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-transition-shapes.XXXXXX")}
mkdir -p "$work" || exit 1
server=
failed=0

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

cat > "$work/motion.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>div{transition:all 100s linear;transition-delay:-50s;border:0 solid;font-size:10px}</style><body><script>
const P=[['font-size','10px','50px'],['line-height','10px','50px'],['line-height','1','5'],['text-indent','0px','40px'],['letter-spacing','0px','40px'],['word-spacing','0px','40px'],['row-gap','0px','40px'],['column-gap','0px','40px'],['z-index','0','40'],['font-weight','100','900'],['text-decoration-color','rgb(255,0,0)','rgb(0,0,255)'],['box-shadow','rgb(255,0,0) 0px 0px 0px 0px','rgb(0,0,255) 40px 0px 0px 0px'],['text-shadow','rgb(255,0,0) 0px 0px 0px','rgb(0,0,255) 40px 0px 0px'],['filter','blur(0px)','blur(40px)'],['filter','none','blur(40px)'],['backdrop-filter','blur(0px)','blur(40px)'],['rotate','0deg','40deg'],['border-top-left-radius','0px','40px'],['color','rgb(255,0,0)','rgb(0,0,255)'],['background-color','rgb(255,0,0)','rgb(0,0,255)'],['clip-path','inset(0px)','inset(40px)'],['background-position-x','0px','40px'],['background-size','10px','50px'],['object-position','0px 0px','40px 40px'],['transform-origin','0px 0px','40px 40px'],['perspective','10px','50px'],['offset-path','path("M 0 0 L 10 0")','path("M 0 0 L 50 0")'],['offset-distance','0px','40px'],['offset-rotate','0deg','40deg'],['offset-anchor','0px 0px','40px 40px'],['fill','rgb(255,0,0)','rgb(0,0,255)'],['stroke-width','0px','40px'],['stroke-dashoffset','0px','40px'],['text-underline-offset','0px','40px'],['text-decoration-thickness','0px','40px'],['font-stretch','50%','150%'],['aspect-ratio','1 / 1','4 / 1'],['tab-size','0','8'],['caret-color','rgb(255,0,0)','rgb(0,0,255)'],['accent-color','rgb(255,0,0)','rgb(0,0,255)'],['scroll-margin-top','0px','40px'],['border-spacing','0px 0px','40px 40px'],['outline-offset','0px','40px'],['mask-position','0px 0px','40px 40px'],['shape-margin','0px','40px'],['grid-template-columns','10px','50px'],['font-variation-settings','"wght" 100','"wght" 900'],['inset-inline-start','0px','40px'],['visibility','hidden','visible'],['content-visibility','hidden','visible'],['display','none','block']];
const E=P.map(([p,a])=>{const e=document.createElement('div');e.style.cssText='position:relative;'+p+':'+a;document.body.append(e);getComputedStyle(e).getPropertyValue(p);return e});
P.forEach(([p,a,b],i)=>{E[i].style.setProperty(p,b)});
P.forEach(([p,a,b],i)=>{const v=getComputedStyle(E[i]).getPropertyValue(p);console.log('TT '+i+' '+p+' '+v.replace(/\d+\.\d+/g,x=>Math.round(x))+' ['+E[i].getAnimations().map(x=>x.transitionProperty).join()+']')});
</script>
HTML
cat > "$work/motion.want" <<'WANT'
TT 0 font-size 30px [font-size]
TT 1 line-height 30px [line-height]
TT 2 line-height 30px [line-height]
TT 3 text-indent 20px [text-indent]
TT 4 letter-spacing 20px [letter-spacing]
TT 5 word-spacing 20px [word-spacing]
TT 6 row-gap 20px [row-gap]
TT 7 column-gap 20px [column-gap]
TT 8 z-index 20 [z-index]
TT 9 font-weight 500 [font-weight]
TT 10 text-decoration-color rgb(128, 0, 128) [text-decoration-color]
TT 11 box-shadow rgb(128, 0, 128) 20px 0px 0px 0px [box-shadow]
TT 12 text-shadow rgb(128, 0, 128) 20px 0px 0px [text-shadow]
TT 13 filter blur(20px) [filter]
TT 14 filter blur(20px) [filter]
TT 15 backdrop-filter blur(20px) [backdrop-filter]
TT 16 rotate 20deg [rotate]
TT 17 border-top-left-radius 20px [border-top-left-radius]
TT 18 color rgb(128, 0, 128) [color]
TT 19 background-color rgb(128, 0, 128) [background-color]
TT 20 clip-path inset(20px) [clip-path]
TT 21 background-position-x 20px [background-position-x]
TT 22 background-size 30px auto [background-size]
TT 23 object-position 20px 20px [object-position]
TT 24 transform-origin 20px 20px [transform-origin]
TT 25 perspective 30px [perspective]
TT 26 offset-path path("M 0 0 L 30 0") [offset-path]
TT 27 offset-distance 20px [offset-distance]
TT 28 offset-rotate 20deg [offset-rotate]
TT 29 offset-anchor 20px 20px [offset-anchor]
TT 30 fill rgb(128, 0, 128) [fill]
TT 31 stroke-width 20px [stroke-width]
TT 32 stroke-dashoffset 20px [stroke-dashoffset]
TT 33 text-underline-offset 20px [text-underline-offset]
TT 34 text-decoration-thickness 20px [text-decoration-thickness]
TT 35 font-stretch 100% [font-stretch]
TT 36 aspect-ratio 2 / 1 [aspect-ratio]
TT 37 tab-size 4 [tab-size]
TT 38 caret-color rgb(128, 0, 128) [caret-color]
TT 39 accent-color rgb(128, 0, 128) [accent-color]
TT 40 scroll-margin-top 40px []
TT 41 border-spacing 20px [-webkit-border-horizontal-spacing,-webkit-border-vertical-spacing]
TT 42 outline-offset 20px [outline-offset]
TT 43 mask-position 20px 20px [-webkit-mask-position-x,-webkit-mask-position-y]
TT 44 shape-margin 20px [shape-margin]
TT 45 grid-template-columns 30px [grid-template-columns]
TT 46 font-variation-settings "wght" 500 [font-variation-settings]
TT 47 inset-inline-start 20px [left]
TT 48 visibility visible [visibility]
TT 49 content-visibility visible []
TT 50 display block []
WANT

cat > "$work/motion2.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>div{transition:all 100s linear;transition-delay:-50s;border:0 solid;font-size:10px}</style><body><script>
const P=[["rotate", "none", "40deg"], ["rotate", "x 0deg", "x 40deg"], ["rotate", "x 40deg", "y 40deg"], ["rotate", "40deg", "none"], ["rotate", "0deg", "720deg"], ["clip-path", "none", "inset(40px)"], ["clip-path", "circle(10px at 0px 0px)", "circle(50px at 40px 40px)"], ["clip-path", "circle(10px)", "inset(10px)"], ["clip-path", "inset(10%)", "inset(50px round 20px)"], ["clip-path", "polygon(0px 0px, 10px 0px, 10px 10px)", "polygon(0px 0px, 50px 0px, 50px 50px)"], ["clip-path", "polygon(0px 0px, 10px 0px, 10px 10px)", "polygon(0px 0px, 50px 0px, 50px 50px, 0px 50px)"], ["clip-path", "ellipse(10px 20px at 0px 0px)", "ellipse(50px 60px at 0px 0px)"], ["clip-path", "path(\"M 0 0 L 10 0 L 10 10 Z\")", "path(\"M 0 0 L 50 0 L 50 50 Z\")"], ["clip-path", "url(\"#a\")", "url(\"#b\")"], ["clip-path", "border-box", "content-box"], ["backdrop-filter", "none", "blur(40px)"], ["backdrop-filter", "blur(40px)", "grayscale(1)"], ["text-underline-offset", "auto", "40px"], ["text-underline-offset", "0%", "100%"], ["text-decoration-thickness", "auto", "40px"], ["text-decoration-thickness", "from-font", "40px"], ["text-decoration-thickness", "0%", "100%"], ["stroke-dashoffset", "0%", "100%"], ["stroke-dashoffset", "-40px", "40px"], ["font-stretch", "condensed", "expanded"], ["aspect-ratio", "auto", "2 / 1"], ["aspect-ratio", "auto 1 / 1", "auto 4 / 1"], ["aspect-ratio", "1 / 1", "auto 4 / 1"], ["aspect-ratio", "0 / 1", "1 / 1"], ["tab-size", "8", "40px"], ["tab-size", "0px", "40px"], ["caret-color", "auto", "rgb(0,0,255)"], ["caret-color", "currentcolor", "rgb(0,0,255)"], ["accent-color", "auto", "rgb(0,0,255)"], ["caret-color", "rgba(255,0,0,0)", "rgb(0,0,255)"], ["border-spacing", "0px 0px", "0px 40px"], ["-webkit-border-horizontal-spacing", "0px", "40px"], ["font-variation-settings", "normal", "\"wght\" 900"], ["font-variation-settings", "\"wght\" 100", "\"wdth\" 900"], ["font-variation-settings", "\"wght\" 100, \"wdth\" 50", "\"wght\" 900, \"wdth\" 100"], ["stroke-dasharray", "0px, 0px", "40px, 20px"], ["d", "path(\"M 0 0 L 10 0\")", "path(\"M 0 0 L 50 0\")"], ["shape-outside", "inset(0px)", "inset(40px)"], ["scale", "1", "3"], ["text-decoration-color", "currentcolor", "rgb(0,0,255)"], ["-webkit-text-stroke-width", "0px", "40px"], ["-webkit-text-stroke-color", "rgb(255,0,0)", "rgb(0,0,255)"], ["-webkit-text-fill-color", "rgb(255,0,0)", "rgb(0,0,255)"], ["column-rule-width", "0px", "40px"], ["column-rule-color", "rgb(255,0,0)", "rgb(0,0,255)"], ["scroll-padding-top", "0px", "40px"], ["zoom", "1", "3"], ["border-image-width", "1px", "41px"], ["border-image-outset", "1px", "41px"], ["border-image-slice", "1", "41"], ["font-size-adjust", "0", "1"], ["hyphenate-limit-chars", "5", "9"], ["initial-letter", "1", "3"], ["baseline-shift", "0px", "40px"], ["vertical-align", "0px", "40px"], ["interpolate-size", "numeric-only", "allow-keywords"], ["contain-intrinsic-width", "0px", "40px"], ["object-view-box", "inset(0px)", "inset(40px)"], ["text-size-adjust", "50%", "150%"], ["container-name", "a", "b"]];
const E=P.map(([p,a])=>{const e=document.createElement('div');e.style.cssText='position:relative;'+p+':'+a;document.body.append(e);getComputedStyle(e).getPropertyValue(p);return e});
P.forEach(([p,a,b],i)=>{E[i].style.setProperty(p,b)});
P.forEach(([p,a,b],i)=>{const v=getComputedStyle(E[i]).getPropertyValue(p);console.log('TT '+i+' '+p+' '+v.replace(/\d+\.\d+/g,x=>Math.round(x))+' ['+E[i].getAnimations().map(x=>x.transitionProperty).join()+']')});
</script><img src="slow.png?2" hidden>
HTML
cat > "$work/motion2.want" <<'WANT'
TT 0 rotate 20deg [rotate]
TT 1 rotate x 20deg [rotate]
TT 2 rotate 1 1 0 29deg [rotate]
TT 3 rotate 20deg [rotate]
TT 4 rotate 360deg [rotate]
TT 5 clip-path inset(40px) []
TT 6 clip-path circle(30px at 20px 20px) [clip-path]
TT 7 clip-path inset(10px) []
TT 8 clip-path inset(calc(5% + 25px) round 10px) [clip-path]
TT 9 clip-path polygon(0px 0px, 30px 0px, 30px 30px) [clip-path]
TT 10 clip-path polygon(0px 0px, 50px 0px, 50px 50px, 0px 50px) []
TT 11 clip-path ellipse(30px 40px at 0px 0px) [clip-path]
TT 12 clip-path path("M 0 0 L 30 0 L 30 30 Z") [clip-path]
TT 13 clip-path url("#b") []
TT 14 clip-path content-box []
TT 15 backdrop-filter blur(20px) [backdrop-filter]
TT 16 backdrop-filter grayscale(1) []
TT 17 text-underline-offset 40px []
TT 18 text-underline-offset 50% [text-underline-offset]
TT 19 text-decoration-thickness 40px []
TT 20 text-decoration-thickness 40px []
TT 21 text-decoration-thickness 50% [text-decoration-thickness]
TT 22 stroke-dashoffset 50% [stroke-dashoffset]
TT 23 stroke-dashoffset 0px [stroke-dashoffset]
TT 24 font-stretch 100% [font-stretch]
TT 25 aspect-ratio 2 / 1 []
TT 26 aspect-ratio auto 2 / 1 [aspect-ratio]
TT 27 aspect-ratio auto 4 / 1 []
TT 28 aspect-ratio 1 / 1 []
TT 29 tab-size 40px []
TT 30 tab-size 20px [tab-size]
TT 31 caret-color rgb(0, 0, 255) []
TT 32 caret-color rgb(0, 0, 128) [caret-color]
TT 33 accent-color rgb(0, 0, 255) []
TT 34 caret-color rgba(0, 0, 255, 1) [caret-color]
TT 35 border-spacing 0px 20px [-webkit-border-vertical-spacing]
TT 36 -webkit-border-horizontal-spacing 20px [-webkit-border-horizontal-spacing]
TT 37 font-variation-settings "wght" 900 []
TT 38 font-variation-settings "wdth" 900 []
TT 39 font-variation-settings "wdth" 75, "wght" 500 [font-variation-settings]
TT 40 stroke-dasharray 20px, 10px [stroke-dasharray]
TT 41 d path("M 0 0 L 30 0") [d]
TT 42 shape-outside inset(20px) [shape-outside]
TT 43 scale 2 [scale]
TT 44 text-decoration-color rgb(0, 0, 128) [text-decoration-color]
TT 45 -webkit-text-stroke-width 40px []
TT 46 -webkit-text-stroke-color rgb(128, 0, 128) [-webkit-text-stroke-color]
TT 47 -webkit-text-fill-color rgb(128, 0, 128) [-webkit-text-fill-color]
TT 48 column-rule-width 20px [column-rule-width]
TT 49 column-rule-color rgb(128, 0, 128) [column-rule-color]
TT 50 scroll-padding-top 40px []
TT 51 zoom 2 [zoom]
TT 52 border-image-width 21px [border-image-width]
TT 53 border-image-outset 21px [border-image-outset]
TT 54 border-image-slice 21 [border-image-slice]
TT 55 font-size-adjust 1 [font-size-adjust]
TT 56 hyphenate-limit-chars 9 []
TT 57 initial-letter 3 []
TT 58 baseline-shift 20px [baseline-shift]
TT 59 vertical-align 20px [vertical-align]
TT 60 interpolate-size allow-keywords []
TT 61 contain-intrinsic-width 20px [contain-intrinsic-width]
TT 62 object-view-box inset(20px) [object-view-box]
TT 63 text-size-adjust 100% [text-size-adjust]
TT 64 container-name b []
WANT

# clip-path between a url() and a shape, and offset-path between shapes that do
# not pair: at 40% and 60% of a transition that allows the discrete values the
# first and the second, at once in one that does not; two circles mix.
cat > "$work/discrete.html" <<'HTML'
<!doctype html><meta charset=utf-8><body><script>
const R=[['clip-path','url("#a")','ellipse(10px 20px at 0px 0px)',40,'allow-discrete'],['clip-path','url("#a")','ellipse(10px 20px at 0px 0px)',60,'allow-discrete'],['clip-path','url("#a")','ellipse(10px 20px at 0px 0px)',40,'normal'],['offset-path','circle(10px)','inset(20px)',40,'allow-discrete'],['offset-path','circle(10px)','inset(20px)',60,'allow-discrete'],['offset-path','circle(10px)','inset(20px)',40,'normal'],['offset-path','circle(10px)','none',40,'allow-discrete'],['offset-path','circle(10px)','circle(20px)',25,'normal']];
R.forEach(([p,a,b,t,behavior],i)=>{const e=document.createElement('div');e.style.cssText='transition:'+p+' 100s linear -'+t+'s '+behavior;e.style.setProperty(p,a);document.body.append(e);getComputedStyle(e).getPropertyValue(p);e.style.setProperty(p,b);
console.log('TT '+i+' '+p+' '+getComputedStyle(e).getPropertyValue(p).replace(/url\("[^"]*#/g,'url("#')+' ['+e.getAnimations().map(x=>x.transitionProperty).join()+']')});
</script><img src="slow.png?2" hidden>
HTML
cat > "$work/discrete.want" <<'WANT'
TT 0 clip-path url("#a") [clip-path]
TT 1 clip-path ellipse(10px 20px at 0px 0px) [clip-path]
TT 2 clip-path ellipse(10px 20px at 0px 0px) []
TT 3 offset-path circle(10px) [offset-path]
TT 4 offset-path inset(20px) [offset-path]
TT 5 offset-path inset(20px) []
TT 6 offset-path circle(10px) [offset-path]
TT 7 offset-path circle(12.5px) [offset-path]
WANT

# A circle of clip-path half way between nothing and 100px is a circle of 50px.
cat > "$work/circle.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>body{margin:0;background:#fff}#a{width:200px;height:200px;background:#f00;clip-path:circle(0px at 100px 100px)}</style><div id=a></div>
<script>var a=document.getElementById('a');getComputedStyle(a).clipPath;a.style.transition='clip-path 100s linear -50s';a.style.clipPath='circle(100px at 100px 100px)';</script>
HTML

# Many boxes whose clip-path moves for some hundred frames: the values of the frames gone by are swept from the shared table.
cat > "$work/frames.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>body{margin:0}div{width:20px;height:20px;background:red;display:inline-block;clip-path:circle(0px)}</style><body><script>
var E=[];for(var i=0;i<50;i++){var d=document.createElement('div');document.body.append(d);E.push(d)}
getComputedStyle(E[0]).clipPath;E.forEach(function(d,i){d.style.transition='clip-path 4s linear';d.style.clipPath='circle('+(10+i)+'px)'});
var n=0;function step(){n++;if(performance.now()<4500)requestAnimationFrame(step);else console.log('TT 0 frames '+(n>=200?'many':n)+' '+getComputedStyle(E[0]).clipPath)}requestAnimationFrame(step);
</script>
HTML
cat > "$work/frames.want" <<'WANT'
TT 0 frames many circle(10px)
WANT

# Each of the four moves once: one transitionrun and one transitionend.
cat > "$work/events.html" <<'HTML'
<!doctype html><meta charset=utf-8><body>
<div id=a style="transition:all 50ms linear;backdrop-filter:blur(0px)">a</div>
<div id=b style="transition:clip-path 50ms linear;clip-path:circle(0px)">b</div>
<div id=c style="transition:shape-outside 50ms linear;shape-outside:inset(0px);float:left">c</div>
<div id=d style="transition:rotate 50ms linear">d</div>
<script>
var names=['a','b','c','d'],N=names.map(function(){return{run:0,end:0}});
names.forEach(function(id,i){var e=document.getElementById(id);e.addEventListener('transitionrun',function(){N[i].run++});e.addEventListener('transitionend',function(){N[i].end++});getComputedStyle(e).color});
document.getElementById('a').style.backdropFilter='blur(10px)';
document.getElementById('b').style.clipPath='circle(30px)';
document.getElementById('c').style.shapeOutside='inset(10px)';
document.getElementById('d').style.rotate='40deg';
setTimeout(function(){N.forEach(function(v,i){console.log('TT '+i+' '+names[i]+' run '+v.run+' end '+v.end)})},600);
</script><img src="slow.png?2" hidden>
HTML
cat > "$work/events.want" <<'WANT'
TT 0 a run 1 end 1
TT 1 b run 1 end 1
TT 2 c run 1 end 1
TT 3 d run 1 end 1
WANT

# The server: the pages, and a picture that answers late, which keeps a page open that long.
: > "$work/port"
/usr/bin/python3 -I - "$work" "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import os
import sys
import time

ROOT, PORT_FILE = sys.argv[1], sys.argv[2]


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition('?')
        name = path.lstrip('/')
        if name == 'slow.png':
            time.sleep(float(query or 2))
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        with open(os.path.join(ROOT, os.path.basename(name)), 'rb') as handle:
            body = handle.read()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(PORT_FILE, 'w') as handle:
    handle.write(str(server.server_address[1]))
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# Runs a page and compares the rows named (a row may be a range) with what is wanted of them.
page() {
	label=$1
	shift
	timeout 60 "$browser" --run --settle-ms=600 "http://127.0.0.1:$port/$label.html" 2>&1 |
		sed -n 's/.*\(TT [0-9].*\)/\1/p' > "$work/$label.got"
	if ! /usr/bin/python3 -I - "$work/$label.want" "$work/$label.got" "$@" <<'PY'
import sys


def lines(path):
    out = {}
    with open(path, encoding='utf-8', errors='replace') as handle:
        for line in handle:
            part = line.rstrip('\n').split(' ', 2)
            if len(part) == 3 and part[0] == 'TT':
                out[part[1]] = part[2]
    return out


want, got = lines(sys.argv[1]), lines(sys.argv[2])
bad = total = 0
for word in sys.argv[3:]:
    low, _, high = word.partition('-')
    for row in range(int(low), int(high or low) + 1):
        total += 1
        if str(row) not in want or want[str(row)] != got.get(str(row)):
            bad += 1
            print('row %d\n  want %s\n  got  %s' % (row, want.get(str(row)), got.get(str(row))))
print('%d of %d rows differ' % (bad, total))
sys.exit(1 if bad or not total else 0)
PY
	then
		echo "FAIL $label"
		failed=1
	else
		echo "PASS $label"
	fi
}

page motion 15 16 20
page motion2 0-16 42

page events 0-3
page discrete 0-7

# The circle at its edge, one pixel inside and outside, drawn in software and by Vulkan.
circle() {
	label=$1
	option=$2
	if ! timeout 60 "$browser" "$option" --settle-ms=0 --output="$work/$label.ppm" --width=200 --height=200 "$work/circle.html" > "$work/$label.log" 2>&1; then
		echo "FAIL $label (render)"
		failed=1
		return
	fi
	if /usr/bin/python3 -I - "$work/$label.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
pixels = data[3]


def red(x, y):
    at = (y * width + x) * 3
    return pixels[at] > 200 and pixels[at + 1] < 60 and pixels[at + 2] < 60


def white(x, y):
    at = (y * width + x) * 3
    return pixels[at] > 200 and pixels[at + 1] > 200 and pixels[at + 2] > 200


bad = [p for p in [(148, 100), (51, 100), (100, 148), (100, 51), (100, 100)] if not red(*p)]
bad += [p for p in [(151, 100), (48, 100), (100, 151), (100, 48)] if not white(*p)]
if bad:
    print('wrong pixels', bad)
sys.exit(1 if bad else 0)
PY
	then
		echo "PASS $label"
	else
		echo "FAIL $label"
		failed=1
	fi
}
circle software --render
circle vulkan --render-gpu

# The shared values are few at the end: without the sweep every frame of every box would still be there.
timeout 60 "$browser" --run --stats --settle-ms=5000 "$work/frames.html" > "$work/stats.log" 2>&1
sed -n 's/.*\(TT [0-9].*\)/\1/p' "$work/stats.log" > "$work/frames.got"
if cmp -s "$work/frames.want" "$work/frames.got"; then
	echo "PASS frames"
else
	echo "FAIL frames: $(cat "$work/frames.got")"
	failed=1
fi
entries=$(tr ' ' '\n' < "$work/stats.log" | sed -n 's/^intern\.entries\.count=//p')
if [ -n "$entries" ] && [ "$entries" -lt 4000 ]; then
	echo "PASS shared values ($entries)"
else
	echo "FAIL shared values (${entries:-none})"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
