#!/bin/sh
# Checks that keiland-preview opens no file while it draws a PDF whose fonts are
# not in it: its sandbox ends it at the first open.  The program is built from
# its package's sources and flags, with fopen and open made to abort.
#   sh tests/preview-no-files-host-test.sh [BUILD_DIR]
# KEILAND_LINUX_BUILD is a built Linux version of Keiland (default build/keiland-linux),
# whose headers and picture libraries are used.
# Last line: preview-no-files-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=preview-no-files-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
root="${KEILAND_LINUX_BUILD:-build/keiland-linux}"
mkdir -p "$out" || exit 1
P=userland/desktop/preview
printf '#include <stdlib.h>\n#include <stdio.h>\nFILE *__wrap_fopen(const char *p, const char *m);\nFILE *__wrap_fopen(const char *p, const char *m)\n{\n\t(void)m;\n\tfprintf(stderr, "opened %%s\\n", p);\n\tabort();\n}\nint __wrap_open(const char *p, int f, ...);\nint __wrap_open(const char *p, int f, ...)\n{\n\t(void)f;\n\tfprintf(stderr, "opened %%s\\n", p);\n\tabort();\n}\n' > "$out/wrap.c"

# The package's own flags, and its sources (all but the PDF's and the fonts' libraries are the build's).
flags=$(sed -n 's/^STANDALONE_PROGRAM_CFLAGS += //p' $P/Makefile)
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g $flags -DKEILAND_DATADIR='"/usr/share"' \
    -Wl,--wrap=fopen -Wl,--wrap=open \
    -I. -Iapps/keiland/include -I"$root/include" "$out/wrap.c" \
    $P/main.c $P/make.c $P/view.c $P/view-make.c $P/view-gif.c $P/decode.c $P/scale.c $P/fonts.c $P/info.c $P/zedbsd/confine.c \
    userland/desktop/picture/picture.c userland/desktop/photos/exif.c \
    userland/desktop/libpdf/*.c userland/desktop/libtruetype/*.c \
    -L"$root/lib" -Wl,-rpath,"$(cd "$root/lib" && pwd -P)" "$root/lib/libkeiland-compat.a" -l:libpng.so -l:libjpeg.so -l:libgif.so -l:libz.so -lm -o "$out/preview" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; echo "$name: FAIL (build)"; exit 1; }

# A page of each font that a file could stand for.
bad=0
for font in Helvetica Helvetica-Oblique Times-Italic Courier-BoldOblique Ryumin-Light; do
	/usr/bin/python3 -I - "$font" > "$out/$font.pdf" <<'P'
import sys
font = sys.argv[1].encode()
text = b"BT /F 40 Tf 20 100 Td (Page) Tj ET"
face = b"<</Type/Font/Subtype/Type1/BaseFont/" + font + b">>"
if font == b"Ryumin-Light":
    text = b"BT /F 40 Tf 20 100 Td <93fa967b> Tj ET"
    face = (b"<</Type/Font/Subtype/Type0/BaseFont/Ryumin-Light-90ms-RKSJ-H/Encoding/90ms-RKSJ-H/DescendantFonts[<</Type/Font"
            b"/Subtype/CIDFontType0/BaseFont/Ryumin-Light/CIDSystemInfo<</Registry(Adobe)/Ordering(Japan1)/Supplement 2>>>>]>>")
objects = [b"<</Type/Catalog/Pages 2 0 R>>", b"<</Type/Pages/Kids[3 0 R]/Count 1>>",
           b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]/Contents 4 0 R/Resources<</Font<</F 5 0 R>>>>>>",
           b"<</Length %d>>stream\n" % len(text) + text + b"\nendstream", face]
data = b"%PDF-1.4\n"
places = []
for number, body in enumerate(objects, 1):
    places.append(len(data))
    data += b"%d 0 obj\n" % number + body + b"\nendobj\n"
start = len(data)
data += b"xref\n0 6\n0000000000 65535 f \n" + b"".join(b"%010d 00000 n \n" % place for place in places)
data += b"trailer<</Size 6/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % start
sys.stdout.buffer.write(data)
P
	if timeout 30 "$out/preview" --width=128 --height=128 < "$out/$font.pdf" > "$out/$font.out" 2> "$out/$font.err"; then
		echo "$font: ok"
	else
		echo "$font: NG $(head -1 "$out/$font.err")"
		bad=1
	fi
done
if [ "$bad" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
