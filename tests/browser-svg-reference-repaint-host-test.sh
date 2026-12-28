#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile), writes
# pages whose inline svgs name definitions elsewhere in the document, and runs
# tests/browser-svg-reference-repaint-host-test.c against them, from the top of
# the tree.  Last line: PASS or FAIL.
#   sh tests/browser-svg-reference-repaint-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-svg-reference-repaint}
mkdir -p "$out"
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-svg-reference-repaint-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

# The pages and the list of what to check of each (the colours are what a browser draws, but that a
# definition in a display:none svg is painted).
/usr/bin/python3 -I - "$out" <<'PY' || { echo "FAIL (pages)"; exit 1; }
import sys

out = sys.argv[1]
cases = []


def page(name, html, check):
    with open('%s/%s.html' % (out, name), 'w', encoding='utf-8') as file:
        file.write(html)
    cases.append(check)


head = ('<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff}svg{display:block}'
        '.k{fill:#00f;stop-color:#00f;flood-color:#00f}.o .k{fill:#f00;stop-color:#f00;flood-color:#f00}%s</style>')
definitions = {
    'fill': ('<linearGradient id=p><stop id=c class=k %s /></linearGradient>', 'fill'),
    'pattern': ('<pattern id=p width=9 height=9 patternUnits=userSpaceOnUse>'
                '<rect id=c width=9 height=9 class=k %s /></pattern>', 'fill'),
    'filter': ('<filter id=p x=0 y=0 width=1 height=1><feFlood id=c class=k %s /></filter>', 'filter'),
    'mask': ('<mask id=p maskUnits=userSpaceOnUse x=0 y=0 width=80 height=80>'
             '<rect id=c width=80 height=80 %s /></mask>', 'mask'),
    'clip': ('<clipPath id=p><rect id=c width=80 height=80 %s /></clipPath>', 'clip-path'),
    'marker': ('<marker id=p markerUnits=userSpaceOnUse markerWidth=80 markerHeight=80 refX=40 refY=40>'
               '<rect id=c width=80 height=80 class=k %s /></marker>', 'marker-end'),
    'use': ('<symbol id=p><rect id=c width=80 height=80 class=k %s /></symbol>', 'use'),
}

# The svg names a definition of another svg (by an attribute or a style sheet), which a script then changes.
for kind, (definition, prop) in definitions.items():
    masking = kind in ('mask', 'clip')
    for how in ('attr', 'sheet'):
        if kind == 'use' and how == 'sheet':
            continue
        for change in ('setattr', 'class', 'child'):
            css = '.u{%s:url(#p)}' % prop if how == 'sheet' else ''
            reference = ' class=u' if how == 'sheet' else ' %s="url(#p)"' % prop
            if masking:
                css += '#c{fill:#fff}.o #c{fill:#000;%s}' % ('display:none' if kind == 'clip' else '')
            if kind == 'use':
                body = '<use href=#p />'
            elif kind == 'marker':
                body = '<path d="M0,40L40,40" fill=none stroke=none%s />' % reference
            else:
                body = '<rect width=80 height=80%s%s />' % (reference, ' fill=#00f' if kind not in ('fill', 'pattern') else '')
            if change == 'class':
                script = 'document.getElementById("w").className="o"'
            elif change == 'setattr':
                script = ('document.getElementById("c").setAttribute("style","fill:%s;stop-color:#f00;flood-color:#f00%s")'
                          % ('#000' if kind == 'mask' else '#f00', ';display:none' if kind == 'clip' else ''))
            else:
                script = 'document.getElementById("p").replaceChildren()'
            if change == 'child' or masking:
                colour = 'ffffff'
            elif kind == 'use' and change == 'class':
                colour = '0000ff'
            else:
                colour = 'ff0000'
            name = '%s-%s-%s' % (kind, how, change)
            page(name, (head % css) + '<svg width=80 height=80>%s</svg><div id=w><svg width=0 height=0>%s</svg></div>'
                 '<script>setTimeout(function(){%s},800)</script>' % (body, definition % '', script),
                 'color %s %s' % (name, colour))

# A box's own mask, a definition in a display:none svg, one taking its stops from another, one that names
# itself through another, and one that comes later.
redden = '<script>setTimeout(function(){document.getElementById("w").className="o"},800)</script>'
page('html-mask-class', (head % '#c{fill:#fff}.o #c{fill:#000}') +
     '<div style="width:80px;height:80px;background:#00f;mask:url(#p)"></div><div id=w><svg width=0 height=0>%s</svg></div>'
     % (definitions['mask'][0] % '') + redden, 'color html-mask-class ffffff')
page('hidden-sheet', (head % '.u{fill:url(#p)}') + '<svg width=80 height=80><rect class=u width=80 height=80 /></svg>'
     '<div id=w><svg style="display:none">%s</svg></div>' % (definitions['fill'][0] % '') + redden,
     'color hidden-sheet ff0000')
page('template', (head % '') + '<svg width=80 height=80><rect fill="url(#p)" width=80 height=80 /></svg>'
     '<svg width=0 height=0><linearGradient id=p href="#q" /></svg>'
     '<div id=w><svg width=0 height=0><linearGradient id=q><stop class=k /></linearGradient></svg></div>' + redden,
     'color template ff0000')
page('cycle', (head % '') + '<svg width=80 height=80><rect fill="url(#a)" width=80 height=80 /></svg>'
     '<div id=w><svg width=0 height=0>'
     '<pattern id=a width=9 height=9 patternUnits=userSpaceOnUse><rect width=9 height=9 fill="url(#b)" /></pattern>'
     '<pattern id=b width=9 height=9 patternUnits=userSpaceOnUse><rect width=9 height=9 fill="url(#a)" />'
     '<rect width=9 height=9 class=k /></pattern></svg></div>' + redden, 'color cycle ff0000')
page('later', (head % '.u{fill:url(#p)}') + '<svg width=80 height=80><rect class=u width=80 height=80 /></svg><div id=w></div>'
     '<script>setTimeout(function(){document.getElementById("w").innerHTML='
     '"<svg width=0 height=0><linearGradient id=p><stop stop-color=#f00 /></linearGradient></svg>"},800)</script>',
     'color later ff0000')

# Ids of another svg's definitions that the style's short ASCII form does not hold: a long one, and one not of ASCII.
long = 'p' * 70
page('long-id-filter', (head % '') + '<svg width=80 height=80><rect width=80 height=80 fill=#00f filter="url(#%s)" /></svg>' % long +
     '<div id=w><svg width=0 height=0><filter id=%s x=0 y=0 width=1 height=1><feFlood class=k /></filter></svg></div>' % long + redden,
     'color long-id-filter ff0000')
page('wide-id-clip', (head % '#c{fill:#fff}.o #c{display:none}') +
     '<svg width=80 height=80><rect width=80 height=80 fill=#00f clip-path="url(#\u5207)" /></svg>'
     '<div id=w><svg width=0 height=0><clipPath id=\u5207><rect id=c width=80 height=80 /></clipPath></svg></div>' + redden,
     'color wide-id-clip ffffff')

# An HTML element has the id first, and so nothing is named until it goes or takes another id.
blue = '<svg width=0 height=0><linearGradient id=p><stop stop-color=#00f /></linearGradient></svg>'
filled = '<svg width=80 height=80><rect width=80 height=80 fill="url(#p)" /></svg>'
later = '<script>setTimeout(function(){%s},800)</script>'
page('html-id-removed', (head % '') + '<div id=p></div>' + filled + blue +
     later % 'document.getElementById("p").remove()', 'color html-id-removed 0000ff')
page('html-id-renamed', (head % '') + '<div id=p></div>' + filled + blue +
     later % 'document.getElementById("p").id="q"', 'color html-id-renamed 0000ff')
page('html-id-use', (head % '') + '<div id=p></div><svg width=80 height=80><use href="#p" /></svg>'
     '<svg width=0 height=0><linearGradient id=g><stop /></linearGradient><rect id=p width=80 height=80 fill=#00f /></svg>' +
     later % 'document.getElementById("p").remove()', 'color html-id-use 0000ff')

# The target of a use in another svg goes away.
page('use-target-gone', (head % '') + '<svg width=80 height=80><use href="#p" /></svg>'
     '<div id=w><svg width=0 height=0><rect id=p width=80 height=80 fill=#00f /></svg></div>' +
     later % 'document.getElementById("w").remove()', 'color use-target-gone ffffff')

# A picture that names its own definition takes another of the same id that comes before it in the document.
own = ('<svg width=80 height=80><linearGradient id=p><stop stop-color=#00f /></linearGradient>'
       '<rect width=80 height=80 fill="url(#p)" /></svg>')
red = '<svg width=0 height=0><linearGradient id=%s><stop stop-color=#f00 /></linearGradient></svg>'
page('earlier-inserted', (head % '') + '<div id=w></div>' + own +
     later % ('document.getElementById("w").innerHTML=\'%s\'' % (red % 'p')), 'color earlier-inserted ff0000')
page('earlier-renamed', (head % '') + red % 'q' + own +
     later % 'document.getElementById("q").id="p"', 'color earlier-renamed ff0000')

# A change of one circle of a small svg redraws no other picture.
plain = '<!DOCTYPE html><meta charset=utf-8><style>body{margin:0}</style>'
ticking = ('<svg width=20 height=20 id=z><circle id=d r=5 cx=5 cy=5 /></svg><script>var n=0;setInterval(function(){n++;'
           'document.getElementById("d").setAttribute("cx",5+n%9)},100)</script>')
big = ('<svg width=1000 height=1000><defs><linearGradient id=g><stop stop-color=red /><stop offset=1 stop-color=blue />'
       '</linearGradient><filter id=f><feGaussianBlur stdDeviation=5 /></filter></defs>'
       + ''.join('<rect x=%d y=%d width=90 height=90 fill="url(#g)" filter="url(#f)"/>' % (x * 200, y * 200)
                 for x in range(5) for y in range(5)) + '</svg>')
icons = ('<svg width=0 height=0>'
         + ''.join('<symbol id=s%d viewBox="0 0 24 24"><path d="M2 2L20 %dL4 20z"/><path d="M8 8H14V14H8z" fill=red />'
                   '</symbol>' % (i, i % 20) for i in range(50))
         + '</svg>' + ''.join('<svg width=24 height=24><use href="#s%d"/></svg>' % (i % 50) for i in range(500)))
own = ''.join('<svg width=24 height=24><defs><linearGradient id=q%d><stop stop-color=red /><stop offset=1 />'
              '</linearGradient></defs><rect width=24 height=24 fill="url(#q%d)"/></svg>' % (i, i) for i in range(500))
for name, body in (('big', big), ('icons', icons), ('own', own)):
    page('few-' + name, plain + '<div style="height:22px">' + ticking + '</div>' + body, 'few few-%s 400' % name)

# Two svgs name the definition that changes and two name nothing of it.
named = '<svg width=80 height=80><rect fill="url(#p)" width=80 height=80 /></svg>'
apart = '<svg width=80 height=80><rect fill="#0f0" width=80 height=80 /></svg>'
page('half', (head % 'body>svg{float:left}') + named + apart + named + apart +
     '<div id=w><svg width=0 height=0>%s</svg></div>' % (definitions['fill'][0] % '') + redden, 'half half')

# A box's mask taking its paint from outside it, and from a gradient the box itself holds.
white = '<linearGradient id=g><stop class=s /></linearGradient>'
shown = ('<mask id=m maskUnits=userSpaceOnUse x=0 y=0 width=80 height=80>'
         '<rect width=80 height=80 fill="url(#g)" /></mask>')
stops = '.s{stop-color:#fff}.o .s{stop-color:#000}'
box = 'width:80px;height:80px;background:#00f;mask:url(#m)'
page('mask-gradient-outside', (head % stops) + '<div style="%s"></div><svg width=0 height=0>%s</svg>' % (box, shown) +
     '<div id=w><svg width=0 height=0>%s</svg></div>' % white + redden, 'color mask-gradient-outside ffffff')
page('mask-gradient-inside', (head % stops) + '<div id=w style="%s"><svg width=0 height=0>%s%s</svg></div>' % (box, shown, white)
     + redden, 'color mask-gradient-inside ffffff')

# Two boxes with a mask each: a change of one mask draws that one again.
each = ''.join('<div style="float:left;width:80px;height:80px;background:#00f;mask:url(#m%d)"></div>' % i for i in (1, 2))
masks = ''.join('<mask id=m%d maskUnits=userSpaceOnUse x=0 y=0 width=80 height=80>'
                '<rect id=r%d width=80 height=80 fill=#fff /></mask>' % (i, i) for i in (1, 2))
page('mask-half', (head % '') + each + '<svg width=0 height=0>%s</svg>' % masks +
     '<script>setTimeout(function(){document.getElementById("r1").setAttribute("fill","#888")},800)</script>',
     'half mask-half')

# A box's mask that draws a picture, which comes after the box was drawn.
page('late-mask', (head % '') + '<div style="width:80px;height:80px;background:#00f;mask:url(#m)"></div><svg width=0 height=0>'
     '<mask id=m maskUnits=userSpaceOnUse x=0 y=0 width=80 height=80><image href="late.svg" width=80 height=80 /></mask></svg>',
     'late late-mask 0000ff')
with open(out + '/late.svg', 'w') as file:
    file.write('<svg xmlns="http://www.w3.org/2000/svg" width="80" height="80"><rect width="80" height="80" fill="#fff"/></svg>')

with open(out + '/cases.txt', 'w') as file:
    file.write('\n'.join(cases) + '\n')
PY

# The web server of the late picture, which it sends once the file the test makes is there.
gate=gate.$$
port=$out/port.$$
: >"$port"
/usr/bin/python3 -I - "$out" "$gate" >"$port" 2>"$out/server.log" <<'PY' &
import http.server
import os
import sys
import time

os.chdir(sys.argv[1])


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/late.svg':
            for _ in range(3000):
                if os.path.exists(sys.argv[2]):
                    break
                time.sleep(0.01)
        super().do_GET()


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
print(server.server_address[1], flush=True)
server.serve_forever()
PY
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
[ -s "$port" ] || { echo "FAIL (server, see $out/server.log)"; exit 1; }
timeout 300 "$out/test" "$out" "http://127.0.0.1:$(cat "$port")" "$out/$gate"
