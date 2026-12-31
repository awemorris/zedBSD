#!/bin/sh
# Checks a PDF page's links and text through the reader's process: the
# messages and their entries written and read, the client with the real reader
# on a document made here, and the client with readers that fail.
# Last line: browser-pdf-details-host-test: PASS or FAIL.
#   sh tests/browser-pdf-details-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-pdf-details
name=browser-pdf-details-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j3 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c tests/browser-pdf-details-host-test.c -o "$work/test.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgl-none.c -o "$work/webgl-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 \
    -I. -Iapps/keiland/include -I"$build/include" -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia \
    -c $library/bind/webgpu-none.c -o "$work/webgpu-none.o" || { echo "$name: FAIL (compile)"; exit 1; }
clang -o "$work/host-pdf-details" "$work/test.o" "$work/webgl-none.o" "$work/webgpu-none.o" $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }
for how in die rect uri overlap text; do
	ln -sfn "$work/host-pdf-details" "$work/fake-$how" || exit 1
done

/usr/bin/python3 -I - "$work" <<'PY' || { echo "$name: FAIL (document)"; exit 1; }
import sys

content = b"BT /F1 12 Tf 100 700 Td (Hello) Tj 0 -20 Td (World) Tj ET"
objects = {
    1: b"<< /Type /Catalog /Pages 2 0 R >>",
    2: b"<< /Type /Pages /Count 2 /Kids [ 3 0 R 4 0 R ] >>",
    3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >>"
       b" /Contents 5 0 R /Annots [ 7 0 R 8 0 R ] >>",
    4: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>",
    5: b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content),
    6: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    7: b"<< /Type /Annot /Subtype /Link /Rect [100 700 200 720] /A << /S /URI /URI (http://example.com/x) >> >>",
    8: b"<< /Type /Annot /Subtype /Link /Rect [100 600 200 620] /Dest [4 0 R /XYZ 0 600 0] >>",
}
out = bytearray(b"%PDF-1.7\n")
offsets = {}
for number, body in sorted(objects.items()):
    offsets[number] = len(out)
    out += b"%d 0 obj\n" % number + body + b"\nendobj\n"
xref = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
for number in range(1, len(objects) + 1):
    out += b"%010d 00000 n \n" % offsets[number]
out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
with open(sys.argv[1] + "/details.pdf", "wb") as file:
    file.write(out)
PY

status=0
for mode in protocol real fake; do
	case $mode in
	protocol) arguments="protocol" ;;
	real) arguments="real $root/$build/libexec/keiland-pdf $work/details.pdf" ;;
	fake) arguments="fake $work $work/details.pdf" ;;
	esac
	if timeout 300 "$work/host-pdf-details" $arguments > "$work/$mode.log" 2>&1; then
		tail -n 1 "$work/$mode.log"
	else
		tail -n 30 "$work/$mode.log"
		status=1
	fi
done
if [ "$status" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
