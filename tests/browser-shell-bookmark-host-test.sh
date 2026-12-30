#!/bin/sh
# Builds tests/browser-shell-bookmark-host-test.c with the browser shell's
# bookmark-add.c, prompt.c, unresponsive.c, about.c, touch.c, bookmark.c and
# history.c against libbrowser and libkeiland of the Linux build
# (apps/browser/linux/Makefile), and runs it, from the top of the tree.  The
# card's pictures (PPM, and PNG) are left in the work directory.
# Last line: browser-shell-bookmark-host-test: PASS or FAIL.
#   sh tests/browser-shell-bookmark-host-test.sh [WORK_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-shell-bookmark-host-test
work=${1:-build/tmp/browser-shell-bookmark}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libbrowser.so" ] && [ -f "$linux/lib/libkeiland.so" ] || { echo "$name: FAIL (build apps/browser/linux first)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
lib=$(cd "$linux/lib" && pwd)
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. -Iuserland/desktop/browser \
    tests/browser-shell-bookmark-host-test.c "$shell/bookmark-add.c" "$shell/prompt.c" "$shell/unresponsive.c" "$shell/about.c" \
    "$shell/touch.c" "$shell/bookmark.c" "$shell/history.c" -lpthread -L"$lib" -lbrowser -lkeiland -Wl,-rpath,"$lib" \
    -Wl,-rpath-link,"$lib" -lm -o "$work/test" || { echo "$name: FAIL (build)"; exit 1; }
timeout 120 "$work/test" "$work"
status=$?

# The pictures as PNG, for a person's eye.
/usr/bin/python3 -I - "$work" <<'PY'
import glob, struct, sys, zlib
for path in glob.glob(sys.argv[1] + '/*.ppm'):
	with open(path, 'rb') as source:
		source.readline()
		width, height = map(int, source.readline().split())
		source.readline()
		pixels = source.read()
	rows = b''.join(b'\0' + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height))
	def chunk(kind, data):
		return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
	with open(path[:-4] + '.png', 'wb') as out:
		out.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
		    chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
PY
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
