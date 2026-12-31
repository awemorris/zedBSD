#!/bin/sh
# The ex, ch, cap and ic units of a media query are measured by the initial font at its initial size, as the boxes of
# font-size 16px and font-family initial measure them (Media Queries 4, 1.3):
#   matchMedia agrees with a box of 100 units, 0.3 of a unit either side of the window's width;
#   an @media rule of a sheet does too;
#   the root's font-size and font-family change neither;
#   matchMedia in an iframe measures the same units;
#   a page whose queries have no font unit opens no more glyphs than before.
# Last line: browser-media-font-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-media-font-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-media-font-units}
name=browser-media-font-units-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=$(cd "$work" && pwd)

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failed = 0
UNITS = ('ch', 'ex', 'cap', 'ic')

SCRIPT = """
function unit(name) {
	const box = document.createElement('div');
	box.style.cssText = 'position:absolute;font-size:16px;font-family:initial;width:100' + name;
	document.body.append(box);
	const width = box.getBoundingClientRect().width / 100;
	box.remove();
	return width;
}
for (const name of %s) {
	const count = innerWidth / unit(name);
	const below = '(min-width: ' + (count - 0.3) + name + ')', above = '(min-width: ' + (count + 0.3) + name + ')';
	console.log('CHK', 'match', name, matchMedia(below).matches, matchMedia(above).matches);
	const sheet = document.createElement('style');
	sheet.textContent = '@media ' + below + ' { #below-' + name + ' { --hit: 1 } } @media ' + above + ' { #above-' + name + ' { --hit: 1 } }';
	document.head.append(sheet);
	const low = document.createElement('div'), high = document.createElement('div');
	low.id = 'below-' + name;
	high.id = 'above-' + name;
	document.body.append(low, high);
	console.log('CHK', 'rule', name, getComputedStyle(low).getPropertyValue('--hit') === '1', getComputedStyle(high).getPropertyValue('--hit') === '1');
}
""" % list(UNITS)

FRAME = """
const frame = document.querySelector('iframe');
frame.addEventListener('load', () => {
	const inner = frame.contentWindow;
	for (const name of %s) {
		const count = inner.innerWidth / unit(name);
		console.log('CHK', 'frame', name, inner.matchMedia('(min-width: ' + (count - 0.3) + name + ')').matches,
		    inner.matchMedia('(min-width: ' + (count + 0.3) + name + ')').matches);
	}
});
frame.srcdoc = '<!doctype html><body>';
""" % list(UNITS)

def run(label, page, extra=()):
    path = '%s/%s.html' % (work, label)
    with open(path, 'w') as out:
        out.write(page)
    done = subprocess.run([browser, '--run', '--settle-ms=500', '--width=500', '--height=300'] + list(extra) + [path],
                          timeout=60, capture_output=True, text=True, check=True)
    return done.stdout + done.stderr

def check(label, good, detail=''):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', label, detail))
    failed += not good

def answers(label, out, kind):
    got = {}
    for line in out.splitlines():
        words = line.split()
        if 'CHK' in words and words[words.index('CHK') + 1] == kind:
            got[words[words.index('CHK') + 2]] = words[words.index('CHK') + 3:]
    for name in UNITS:
        check('%s %s %s' % (label, kind, name), got.get(name) == ['true', 'false'], str(got.get(name)))

head = '<!doctype html><head></head><body style="margin:0">'
out = run('plain', head + '<script>' + SCRIPT + '</script>')
answers('plain', out, 'match')
answers('plain', out, 'rule')

out = run('root-font', '<!doctype html><head><style>:root { font-size: 40px; font-family: monospace }</style></head>'
          '<body style="margin:0"><script>' + SCRIPT + '</script>')
answers('root-font', out, 'match')
answers('root-font', out, 'rule')

out = run('iframe', head + '<iframe style="width:300px;height:100px;border:0"></iframe><script>' + SCRIPT.split('for (const name')[0] + FRAME + '</script>')
answers('iframe', out, 'frame')

out = run('em-only', '<!doctype html><style>@media (min-width: 30em){body{color:red}}</style><body>abc'
          '<script>console.log("CHK", "em", matchMedia("(min-width: 30em)").matches)</script>', ('--stats',))
glyphs = re.search(r'font\.glyphs\.count=(\d+)', out)
check('em-only glyphs', 'CHK em true' in out and glyphs is not None and glyphs.group(1) == '3', glyphs.group(0) if glyphs else 'none')

sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
