#!/bin/sh
# Checks that a WOFF 1.0 web font unpacks and loads cleanly via @font-face
# and that a corrupted WOFF 1.0 file fails cleanly without crashing.
# Last line: browser-woff1-unpack-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-woff1-unpack-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-woff1-unpack.XXXXXX") || exit 1
fi
name=browser-woff1-unpack-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

font=/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf
[ -r "$font" ] || { echo "$name: FAIL (missing font $font)"; exit 1; }

/usr/bin/python3 - "$font" "$work/test.woff" "$work/bad.woff" <<'PY'
import struct, sys, zlib

ttf = open(sys.argv[1], 'rb').read()
flavor, num_tables = struct.unpack('>IH', ttf[:6])
records = []
total_sfnt = 12 + num_tables * 16
for i in range(num_tables):
    off = 12 + i * 16
    tag, checksum, tbl_off, tbl_len = struct.unpack('>4sIII', ttf[off:off+16])
    raw = ttf[tbl_off:tbl_off+tbl_len]
    comp = zlib.compress(raw)
    stored = comp if len(comp) < len(raw) else raw
    records.append((tag, checksum, raw, stored))
    total_sfnt += (tbl_len + 3) & ~3

woff_off = 44 + num_tables * 20
entries = []
body = bytearray()
for tag, checksum, raw, stored in records:
    entries.append(struct.pack('>4sIIII', tag, woff_off + len(body), len(stored), len(raw), checksum))
    body.extend(stored)
    while len(body) % 4:
        body.append(0)

total_woff = woff_off + len(body)
header = struct.pack('>IIIHHIHHIIIII',
    0x774F4646, flavor, total_woff, num_tables, 0, total_sfnt,
    1, 0, 0, 0, 0, 0, 0)
open(sys.argv[2], 'wb').write(header + b''.join(entries) + bytes(body))
open(sys.argv[3], 'wb').write(b'wOFF' + b'\x00' * 40)
PY

cat > "$work/page.html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>
@font-face { font-family: TTF; src: url($font); }
@font-face { font-family: W1; src: url(test.woff); }
@font-face { font-family: BAD; src: url(bad.woff); }
</style>
<canvas id="c" width="200" height="50"></canvas>
<script>
window.onload = function() {
  Promise.all([
    document.fonts.load('24px TTF'),
    document.fonts.load('24px W1'),
    document.fonts.load('24px BAD').then(function() { return 'ok'; }, function() { return 'bad-err'; })
  ]).then(function(res) {
    var x = document.getElementById('c').getContext('2d');
    x.font = '24px TTF'; var w1 = x.measureText('Hill').width;
    x.font = '24px W1'; var w2 = x.measureText('Hill').width;
    x.font = '24px sans-serif'; var w3 = x.measureText('Hill').width;
    var ok = (res[2] === 'bad-err' && Math.abs(w1 - w2) < 0.01 && Math.abs(w1 - w3) > 0.5 && w1 > 20);
    console.log('RES ok=' + (ok ? 1 : 0) + ' w1=' + w1 + ' w2=' + w2 + ' w3=' + w3 + ' bad=' + res[2]);
  });
};
</script>
HTML

out=$("$browser" --run --settle-ms=1000 "$work/page.html" 2>&1)
if echo "$out" | grep -q "RES ok=1 "; then
	echo "$name: PASS"
	exit 0
else
	printf '%s\n' "$out"
	echo "$name: FAIL"
	exit 1
fi
