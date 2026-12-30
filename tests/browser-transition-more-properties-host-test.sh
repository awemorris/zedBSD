#!/bin/sh
# Checks CSS transitions of text-underline-offset, text-decoration-thickness,
# stroke-dashoffset, tab-size, font-stretch, aspect-ratio, the two axes of
# border-spacing, column-rule-width, vertical-align, caret-color, accent-color,
# -webkit-text-fill-color, -webkit-text-stroke-color and column-rule-color
# against the values Chromium 156 gives: the values at the middle of the time,
# the pairs of values that only change at once, what a child that inherits one
# does while its parent's moves, a zoom while one runs, and the events (also of
# the offset properties).
# Last line: browser-transition-more-properties-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-more-properties-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-transition-more-properties-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-transition-more.XXXXXX")}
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

cat > "$work/path.html" <<'HTML'
<!doctype html><meta charset=utf-8><body>
<div id=o style="offset-path:path('M0 0L100 0');offset-distance:0px;transition:all 1000s linear"></div>
<div id=e style="offset-distance:0px;position:relative">e</div>
<script>
getComputedStyle(o).offsetDistance;o.style.offsetDistance='100px';getComputedStyle(o).offsetDistance;
console.log('TT 0 same path ['+o.getAnimations().map(x=>x.transitionProperty).join()+']');
getComputedStyle(e).offsetDistance;e.style.transition='offset 100ms';getComputedStyle(e).offsetDistance;
let n=[];e.addEventListener('transitionrun',v=>n.push(v.propertyName));
e.style.offsetDistance='40px';e.style.offsetRotate='30deg';
setTimeout(()=>console.log('TT 1 event ['+n.sort().join()+']'),500);
</script><img src="slow.png?2" hidden>

HTML
cat > "$work/path.want" <<'WANT'
TT 0 same path [offset-distance]
TT 1 event [offset-distance]
WANT

# A child that inherits takes its own transitions to the values its parent goes to: at the change it shows what it showed,
# and near the end of the time it is near the parent's new values.
cat > "$work/inherit.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>
#p{transition:all 100s linear -50s;font-size:10px;caret-color:rgb(255,0,0);accent-color:rgb(255,0,0);border-spacing:0px;tab-size:0;text-underline-offset:0px;stroke-dashoffset:0px;font-stretch:50%;-webkit-text-fill-color:rgb(255,0,0);-webkit-text-stroke-color:rgb(255,0,0)}
#c{transition:all 100s linear}
</style><body><div id=p><div id=c>c</div></div><script>
var p=document.getElementById('p'),c=document.getElementById('c');
var N=['caret-color','accent-color','border-spacing','tab-size','text-underline-offset','stroke-dashoffset','font-stretch','-webkit-text-fill-color','-webkit-text-stroke-color'];
var B=['rgb(0,0,255)','rgb(0,0,255)','40px','8','40px','40px','150%','rgb(0,0,255)','rgb(0,0,255)'];
function row(i,n){console.log('TT '+i+' '+n+' '+getComputedStyle(c).getPropertyValue(n).replace(/\d+\.\d+/g,x=>Math.round(x)))}
getComputedStyle(c).caretColor;
N.forEach(function(n,i){p.style.setProperty(n,B[i])});
N.forEach(function(n,i){row(i,n)});
console.log('TT 9 child ['+c.getAnimations().map(x=>x.transitionProperty).join()+']');
c.getAnimations().forEach(a=>{a.currentTime=75000});
N.forEach(function(n,i){row(10+i,n)});
</script>
HTML
cat > "$work/inherit.want" <<'WANT'
TT 0 caret-color rgb(255, 0, 0)
TT 1 accent-color rgb(255, 0, 0)
TT 2 border-spacing 0px
TT 3 tab-size 0
TT 4 text-underline-offset 0px
TT 5 stroke-dashoffset 0px
TT 6 font-stretch 50%
TT 7 -webkit-text-fill-color rgb(255, 0, 0)
TT 8 -webkit-text-stroke-color rgb(255, 0, 0)
TT 9 child [-webkit-border-horizontal-spacing,-webkit-border-vertical-spacing,-webkit-text-fill-color,-webkit-text-stroke-color,accent-color,caret-color,font-stretch,stroke-dashoffset,tab-size,text-underline-offset]
TT 10 caret-color rgb(64, 0, 191)
TT 11 accent-color rgb(64, 0, 191)
TT 12 border-spacing 30px
TT 13 tab-size 6
TT 14 text-underline-offset 30px
TT 15 stroke-dashoffset 30px
TT 16 font-stretch 125%
TT 17 -webkit-text-fill-color rgb(64, 0, 191)
TT 18 -webkit-text-stroke-color rgb(64, 0, 191)
WANT

# A zoom of the element while a transition runs leaves the CSS value where it was.
cat > "$work/zoom.html" <<'HTML'
<!doctype html><meta charset=utf-8><body>
<div id=e style="transition:all 100s linear -50s;text-underline-offset:0px;tab-size:0px;border-spacing:0px;text-decoration-thickness:0px;vertical-align:0px;width:0px;letter-spacing:0px">e</div>
<script>
var e=document.getElementById('e'),N=['text-underline-offset','tab-size','border-spacing','text-decoration-thickness','vertical-align','width','letter-spacing'];
getComputedStyle(e).tabSize;
N.forEach(function(n){e.style.setProperty(n,'40px')});
function row(i,w){console.log('TT '+i+' '+w+' '+N.map(n=>getComputedStyle(e).getPropertyValue(n)).join(' '))}
row(0,'zoom1');e.style.zoom=2;row(1,'zoom2');
</script>
HTML
cat > "$work/zoom.want" <<'WANT'
TT 0 zoom1 20px 20px 20px 20px 20px 20px 20px
TT 1 zoom2 20px 20px 20px 20px 20px 20px 20px
WANT

# Each transition ends once.
cat > "$work/events.html" <<'HTML'
<!doctype html><meta charset=utf-8><body>
<div id=e style="transition:all 50ms linear;caret-color:rgb(255,0,0);offset-distance:0px">e</div>
<script>
var e=document.getElementById('e'),n=[];
e.addEventListener('transitionend',v=>n.push(v.propertyName));
getComputedStyle(e).caretColor;
e.style.caretColor='rgb(0,0,255)';e.style.offsetDistance='40px';
setTimeout(()=>console.log('TT 0 end ['+n.sort().join()+']'),600);
</script><img src="slow.png?2" hidden>
HTML
cat > "$work/events.want" <<'WANT'
TT 0 end [caret-color,offset-distance]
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

page motion 0-14 17-19 21-45 47-50
page motion2 17-19 21-35 44 46-49 59
page path 0 1
page inherit 0-18
page zoom 0 1
page events 0

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
