#!/bin/sh
# Checks that an <object> or <embed> that shows an SVG document is sized by
# the size the document's root gives, as an <img> of it is: at its load, after
# a script of the document changes the root's width, after the element is given
# other data or hidden, and that the document's window has that size.  Also
# that embed.getSVGDocument gives the document, and that such an element shows
# the document, not the picture an <img> of the same URL made.
# The expected sizes are Chromium's.
# Last line: browser-svg-frame-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-frame-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-svg-frame-size-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi

cat > "$work/table.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}.c{width:500px}</style><body><script>
// Each row: the file, the style, the attributes, the box and the inner window (null: not read).
var rows = [
	['x', '', {}, '80x50', '80x50'],
	['x', 'width:200px', {}, '200x125', '200x125'],
	['x', 'height:100px', {}, '160x100', '160x100'],
	['x', 'max-width:40px', {}, '40x25', '40x25'],
	['x', '', {width: '160'}, '160x100', '160x100'],
	['x', 'zoom:2', {}, '160x100', null],
	['x', 'aspect-ratio:1;width:60px', {}, '60x60', '60x60'],
	['v', '', {}, '500x250', '500x250'],
	['v', 'display:block', {}, '500x250', '500x250'],
	['v', 'width:200px', {}, '200x100', '200x100'],
	['v', 'height:60px', {}, '120x60', '120x60'],
	['v', 'max-height:60px', {}, '120x60', '120x60'],
	['v', 'float:left', {}, '500x250', '500x250'],
	['w', '', {}, '80x150', '80x150'],
	['h', '', {}, '300x50', '300x50'],
	['wv', '', {}, '80x40', '80x40'],
	['hv', '', {}, '100x50', '100x50'],
	['n', '', {}, '300x150', '300x150'],
	['pc', '', {}, '500x250', '500x250'],
	['em', '', {}, '80x76', '80x76'],
	['z', '', {}, '0x50', '0x50'],
	['st', '', {}, '300x150', '300x150'],
	['stv', '', {}, '80x50', '80x50']
];
function size(e) {
	var r = e.getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height);
}
function inner(e) {
	var d = e.tagName === 'OBJECT' ? e.contentDocument : e.getSVGDocument();
	var w = d && d.defaultView;
	return w ? w.innerWidth + 'x' + w.innerHeight : 'none';
}
var made = [];
['object', 'embed'].forEach(function(tag) {
	rows.forEach(function(row, index) {
		var box = document.createElement('div');
		box.className = 'c';
		var e = document.createElement(tag);
		if (row[1])
			e.style.cssText = row[1];
		for (var k in row[2])
			e.setAttribute(k, row[2][k]);
		e.setAttribute(tag === 'object' ? 'data' : 'src', row[0] + '.svg');
		box.appendChild(e);
		document.body.appendChild(box);
		var label = tag + '-' + index;
		e.addEventListener('load', function() {
			console.log('SIZE load ' + label + ' ' + size(e) + ' ' + inner(e));
		});
		made.push([label, e, row]);
	});
});
[['flex', '<div style="display:flex;width:500px"><object class="t" id="flex" data="v.svg"></object></div>'],
    ['max', '<div style="width:max-content"><object class="t" id="max" data="v.svg"></object></div>'],
    ['cell', '<table><td><object class="t" id="cell" data="v.svg"></object></table>']].forEach(function(p) {
	document.body.insertAdjacentHTML('beforeend', p[1]);
});
document.body.insertAdjacentHTML('beforeend', '<iframe id="frame" src="x.svg"></iframe>' +
    '<div class="c"><object id="html" data="h.html"></object></div>' +
    '<div class="c"><embed id="eh" src="h.html"></div><div class="c"><embed id="ep" src="p.png"></div>' +
    '<div class="c"><embed id="ec" src="OTHER/x.svg"></div>');
addEventListener('load', function() {
	setTimeout(function() {
		made.forEach(function(m) {
			console.log('SIZE later ' + m[0] + ' ' + size(m[1]) + ' ' + inner(m[1]));
		});
		['flex', 'max', 'cell'].forEach(function(id) {
			console.log('SIZE later ' + id + ' ' + size(document.getElementById(id)) + ' -');
		});
		console.log('SIZE later iframe ' + size(document.getElementById('frame')) + ' -');
		console.log('SIZE later html ' + size(document.getElementById('html')) + ' -');
		var eh = document.getElementById('eh');
		console.log('SVGDOC html ' + eh.getSVGDocument() + ' png ' + document.getElementById('ep').getSVGDocument() +
		    ' cross ' + document.getElementById('ec').getSVGDocument() +
		    ' svg ' + (made[rows.length][1].getSVGDocument().documentElement.localName) +
		    ' own ' + ('contentDocument' in eh));
		change(made[0][1], 'object');
		change(made[rows.length][1], 'embed');
	}, 300);
});
// The document's own root made wider: the box follows, at once.
function change(e, tag) {
	var d = tag === 'object' ? e.contentDocument : e.getSVGDocument();
	d.documentElement.setAttribute('width', '120');
	console.log('SIZE changed ' + tag + ' ' + size(e) + ' ' + inner(e));
}
</script>
HTML

# The element given other data, hidden and shown again, and put back.
cat > "$work/swap.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0"><div style="width:500px" id="c">
<object id="o" data="x.svg"></object></div><div style="width:500px"><embed id="e" src="x.svg"></div><script>
var o = document.getElementById('o'), e = document.getElementById('e'), c = document.getElementById('c');
function size(x) {
	var r = x.getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height);
}
var steps = [
	function() { o.data = 'h.html'; e.src = 'h.html'; },
	function() { o.data = 'v.svg'; e.src = 'v.svg'; },
	function() { o.style.display = 'none'; e.style.display = 'none'; console.log('STEP hidden ' + size(o) + ' ' + size(e));
	    o.style.display = ''; e.style.display = ''; },
	function() { o.data = 'x.svg'; e.src = 'x.svg'; },
	function() { c.removeChild(o); c.appendChild(o); }
];
var step = 0;
function next() {
	console.log('STEP ' + step + ' ' + size(o) + ' ' + size(e));
	if (step === steps.length)
		return;
	steps[step++]();
	setTimeout(next, 300);
}
addEventListener('load', function() { setTimeout(next, 300); });
</script>
HTML

# An object beside an <img> of the same URL shows the document, whose script turns the red square green.
cat > "$work/shown.html" <<'HTML'
<!DOCTYPE html><body style="margin:0"><object data="m.svg?i" id="c" style="vertical-align:top"></object><img src="m.svg?i" style="vertical-align:top"><script>
onload = function() {
	setTimeout(function() {
		var r = document.getElementById('c').getBoundingClientRect(), f = 'none';
		try { f = document.getElementById('c').contentDocument.getElementById('r').getAttribute('fill'); } catch (x) {}
		console.log('SHOWN ' + r.left + ' ' + r.width + 'x' + r.height + ' ' + f);
	}, 300);
};
</script>
HTML

svg() {
	printf '<svg xmlns="http://www.w3.org/2000/svg" %s><rect width="9" height="9" fill="red"/></svg>\n' "$2" > "$work/$1.svg"
}
svg x 'width="80" height="50"'
svg v 'viewBox="0 0 20 10"'
svg w 'width="80"'
svg h 'height="50"'
svg wv 'width="80" viewBox="0 0 20 10"'
svg hv 'height="50" viewBox="0 0 20 10"'
svg n ''
svg pc 'width="50%" height="50%" viewBox="0 0 20 10"'
svg em 'width="5em" height="2cm"'
svg z 'width="0" height="50"'
svg st 'style="width:70px;height:30px"'
svg stv 'width="80" height="50" style="width:70px"'
cat > "$work/m.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="80" height="50"><rect id="r" width="80" height="50" fill="red"/><script>document.getElementById("r").setAttribute("fill","green");</script></svg>
SVG
printf '<!DOCTYPE html><body>html\n' > "$work/h.html"
/usr/bin/python3 -I -c '
import struct, sys, zlib
def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(b"".join(b"\0" + b"\x00\x00\xff" * 4 for row in range(4)))) + chunk(b"IEND", b"")
open(sys.argv[1], "wb").write(png)
' "$work/p.png" || exit 1

/usr/bin/python3 -I - "$browser" "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import functools
import http.server
import subprocess
import sys
import threading

browser, work = sys.argv[1:3]
rows = ['80x50 80x50', '200x125 200x125', '160x100 160x100', '40x25 40x25', '160x100 160x100', '160x100 -', '60x60 60x60',
        '500x250 500x250', '500x250 500x250', '200x100 200x100', '120x60 120x60', '120x60 120x60', '500x250 500x250',
        '80x150 80x150', '300x50 300x50', '80x40 80x40', '100x50 100x50', '300x150 300x150', '500x250 500x250',
        '80x76 80x76', '0x50 0x50', '300x150 300x150', '80x50 80x50']
expected = {}
for tag in ('object', 'embed'):
    for index, size in enumerate(rows):
        for when in ('load', 'later'):
            expected[(when, f'{tag}-{index}')] = size
    expected[('changed', tag)] = '120x50 120x50'
for name, size in (('flex', '500x250'), ('max', '0x0'), ('cell', '0x0'), ('iframe', '304x154'), ('html', '300x150')):
    expected[('later', name)] = size + ' -'
steps = {'0': '80x50 80x50', '1': '300x150 300x150', '2': '500x250 500x250', 'hidden': '0x0 0x0', '3': '500x250 500x250',
         '4': '80x50 80x50', '5': '80x50 80x50'}


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def serve():
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=work))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def run(options, where):
    command = [browser, *options, '--threads', '--settle-ms=2500', '--width=800', '--height=600', where]
    return subprocess.run(command, capture_output=True, text=True, timeout=120)


def said(result, word):
    return [line.split() for line in (result.stdout + result.stderr).splitlines() if line.startswith(word + ' ')]


def pixels(path):
    with open(path, 'rb') as file:
        assert file.readline().strip() == b'P6'
        width, height = map(int, file.readline().split())
        file.readline()
        data = file.read()
    return lambda x, y: tuple(data[(y * width + x) * 3:(y * width + x) * 3 + 3])


failed = []
server = serve()
other = serve()
with open(f'{work}/table.html', encoding='utf-8') as file:
    table = file.read()
for scheme, base in (('http', f'http://127.0.0.1:{server.server_port}'), ('file', work)):
    with open(f'{work}/table-{scheme}.html', 'w', encoding='utf-8') as file:
        file.write(table.replace('OTHER', f'http://127.0.0.1:{other.server_port}'))
    result = run(['--run'], f'{base}/table-{scheme}.html')
    sizes = {(line[1], line[2]): ' '.join(line[3:]) for line in said(result, 'SIZE')}
    for key, size in expected.items():
        got = sizes.get(key, 'nothing')
        # A box under a zoom is told in the page's pixels, its window in its own.
        if size.endswith(' -'):
            got = got.split()[0] + ' -'
        if got != size:
            failed.append(f'{scheme} {key[0]} {key[1]}: {got}, not {size}')
    words = said(result, 'SVGDOC')
    if not words or ' '.join(words[0][1:]) != 'html null png null cross null svg svg own false':
        failed.append(f'{scheme} getSVGDocument: {words}')

    result = run(['--run'], f'{base}/swap.html')
    seen = {line[1]: ' '.join(line[2:]) for line in said(result, 'STEP')}
    for step, size in steps.items():
        if seen.get(step) != size:
            failed.append(f'{scheme} swap {step}: {seen.get(step)}, not {size}')

    result = run(['--run'], f'{base}/shown.html')
    words = said(result, 'SHOWN')
    if not words or ' '.join(words[0][1:]) != '0 80x50 green':
        failed.append(f'{scheme} shown: {words}')
    picture = f'{work}/{scheme}.ppm'
    run(['--render', '--async', f'--output={picture}'], f'{base}/shown.html')
    colour = pixels(picture)(40, 25)
    if colour != (0, 128, 0):
        failed.append(f'{scheme} shown pixel: {colour}, not green')
server.shutdown()
other.shutdown()
print('\n'.join(failed) or 'all sizes, documents and pictures are as expected')
sys.exit(1 if failed else 0)
PY
echo "$name: PASS"
