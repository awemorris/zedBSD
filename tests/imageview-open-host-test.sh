#!/bin/sh
# Checks that Image Viewer opens, reads ahead and goes through images without
# waiting (view.c and load.c): what is shown while a file is read, that an
# opening that does not answer can be given up or closed at once, that one
# helper runs at a time, that no tick takes long, and that going on faster than
# the images are read comes to the one asked for last.
#   sh tests/imageview-open-host-test.sh [BUILD_DIR]
# The pictures are made with the host's PIL (/usr/bin/python3).
# Last line: imageview-open-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
. tests/preview-view-helper.sh
name=imageview-open-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
P=userland/desktop/preview
I=userland/desktop/imageview
mkdir -p "$out/objects" "$out/pictures/a" "$out/pictures/b" "$out/pictures/seven" "$out/pictures/silent" \
    "$out/pictures/refused" "$out/pictures/seq" "$out/pictures/stuck" "$out/pictures/trash" "$out/pictures/trash2" \
    "$out/pictures/show" "$out/pictures/grow" "$out/pictures/gone" "$out/fake" "$out/runtime" || exit 1
# The temporary files of the callers' side go under the build directory.
XDG_RUNTIME_DIR="$out/runtime"
export XDG_RUNTIME_DIR

fail()
{
	echo "$name: FAIL ($*)"
	exit 1
}

# The real helper, and the one that stands before it (a file that says "sleep" is never answered,
# a name that ends in -N.png is answered after N ms, and each start is counted).
preview_view_helper "$out" "$out/keiland-preview" . || { head -5 "$out/build.log"; fail "build of the helper"; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -DOPEN_FAKE -DOPEN_REAL="\"$out/keiland-preview\"" -DOPEN_STARTS="\"$out/starts\"" -O1 -g -Wall -Wextra -Werror -I. \
    tests/$name.c -o "$out/fake/keiland-preview" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the fake helper"; }

# The viewer's side: view.c is given names of its own for the clock and the log, which the test has.
# (-O2 drops what the test does not use of the sources linked.)
CFLAGS="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined
    -fno-sanitize-recover=all -ffunction-sections -fdata-sections -I. -Iapps/keiland/include"
${CC:-cc} $CFLAGS -Div_clock=view_clock_unused -Div_log=view_log -c $I/view.c -o "$out/objects/view.o" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of view.c"; }
${CC:-cc} $CFLAGS -DKEILAND_LIBEXECDIR="\"$out/fake\"" -DOPEN_STARTS="\"$out/starts\"" -Wl,--gc-sections tests/$name.c "$out/objects/view.o" \
    $I/load.c $I/image.c $I/folder.c $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c -lm \
    -o "$out/test" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; fail "build of the test"; }

# The pictures: small ones in two folders, seven large ones, one that is never answered, refused ones,
# and folders of small ones for going through: slow to read, with one never answered, to be taken away,
# and to be added to.  Folders a run takes files from or adds to are made afresh.
/usr/bin/python3 -I - "$out/pictures" <<'P' || fail "pictures"
import os
import shutil
import struct
import sys
import zlib
from PIL import Image

out = sys.argv[1]

def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

def gradient(width, height):
    picture = Image.new("RGB", (width, height))
    picture.putdata([((x * 255) // width, (y * 255) // height, (x ^ y) & 255) for y in range(height) for x in range(width)])
    return picture

gradient(60, 40).save(out + "/a/a1.png")
gradient(40, 60).save(out + "/b/b1.png")
gradient(4032, 3024).save(out + "/seven/s1.jpg", quality=90)
for i in range(2, 8):
    shutil.copyfile(out + "/seven/s1.jpg", out + "/seven/s%d.jpg" % i)
open(out + "/silent/s1.png", "wb").write(b"\x89PNG\r\n\x1a\nsleep\n")
open(out + "/refused/damaged.png", "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 64, 64, 8, 6, 0, 0, 0)) + b"\0" * 32)
open(out + "/refused/words.png", "wb").write(b"not a picture\n")
for i in range(1, 13):
    gradient(60, 40).save(out + "/seq/f%02d-100.png" % i)
gradient(60, 40).save(out + "/stuck/q1.png")
open(out + "/stuck/q2.png", "wb").write(b"\x89PNG\r\n\x1a\nsleep\n")
gradient(60, 40).save(out + "/stuck/q3.png")
for i in range(1, 5):
    gradient(60, 40).save(out + "/trash/t%d.png" % i)
for i in range(1, 4):
    gradient(60, 40).save(out + "/trash2/u%d.png" % i)
for i in range(1, 4):
    gradient(60, 40).save(out + "/show/m%d-500.png" % i)
gradient(60, 40).save(out + "/grow/g1.png")
gradient(60, 40).save(out + "/grow/g2-300.png")
gradient(60, 40).save(out + "/grow/g3.png")
for name in ("/grow/a0.png", "/trash2/u4.png"):
    if os.path.exists(out + name):
        os.replace(out + name, out + "/gone/" + name.rsplit("/", 1)[1])
P

timeout 150 "$out/test" "$out/pictures" || fail "see NG above"
echo "$name: PASS"
