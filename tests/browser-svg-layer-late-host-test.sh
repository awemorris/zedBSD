#!/bin/sh
# Checks on the Linux host that the layers of nested SVG viewports are not all held at once: an svg with 60 viewports
# inside each other, each cut to its box, is drawn whole in little more address space than an svg with one.
# Last line: browser-svg-layer-late-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-layer-late-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-layer-late}
[ -x "$browser" ] || { echo "browser-svg-layer-late-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
if /usr/bin/python3 -I - "$browser" "$work" <<'PY'
import resource
import subprocess
import sys
import time

browser, work = sys.argv[1:3]
MIB = 1024 * 1024


def page(name, levels):
    text = '<!doctype html><body style="margin:0;background:#fff"><svg width="512" height="512">'
    text += '<svg x="1" y="1" width="510" height="510">' * levels
    text += '<rect width="600" height="600" fill="#0000ff"/>'
    text += '</svg>' * levels + '</svg></body>'
    path = f'{work}/{name}.html'
    with open(path, 'w', encoding='utf-8') as file:
        file.write(text)
    return path


def render(name, path, limit):
    """Renders the page, in an address space of limit bytes when it is not 0; returns the pixels and the most space used."""
    def confine():
        if limit:
            resource.setrlimit(resource.RLIMIT_AS, (limit, limit))
    out = f'{work}/{name}.ppm'
    program = subprocess.Popen([browser, '--render', f'--output={out}', '--width=512', '--height=512', path],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, preexec_fn=confine)
    peak = 0
    while program.poll() is None:
        try:
            with open(f'/proc/{program.pid}/status', encoding='ascii') as file:
                for line in file:
                    if line.startswith('VmPeak:'):
                        peak = max(peak, int(line.split()[1]) * 1024)
        except OSError:
            pass
        time.sleep(0.001)
    with open(out, 'rb') as file:
        data = file.read()
    return data[-512 * 512 * 3:], peak


def pixel(pixels, x, y):
    start = (y * 512 + x) * 3
    return tuple(pixels[start:start + 3])


failures = 0


def check(name, good, detail):
    global failures
    if not good:
        failures += 1
        print(f'FAIL {name}: {detail}')
    else:
        print(f'ok {name}')


one, peak = render('one', page('one', 1), 0)
check('one level', pixel(one, 256, 256) == (0, 0, 255) and pixel(one, 0, 0) == (255, 255, 255), pixel(one, 256, 256))

# A layer of this size is 4 MiB: 60 of them and their masks do not fit in the space left over.
deep, used = render('deep', page('deep', 60), peak + 64 * MIB)
check('60 levels in 64 MiB more', pixel(deep, 256, 256) == (0, 0, 255), pixel(deep, 256, 256))
check('60 levels cut to the innermost', pixel(deep, 30, 30) == (255, 255, 255) and pixel(deep, 61, 61) == (0, 0, 255),
      (pixel(deep, 30, 30), pixel(deep, 61, 61)))
print(f'one level {peak // MIB} MiB, 60 levels {used // MIB} MiB')
sys.exit(1 if failures else 0)
PY
then
	echo "browser-svg-layer-late-host-test: PASS"
	exit 0
fi
echo "browser-svg-layer-late-host-test: FAIL"
exit 1
