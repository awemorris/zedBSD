#!/bin/sh
# Builds and runs src/drivers/gpu/xe/tests/host-xe-dpt-test.c (the xe
# driver's pte.c unchanged) under ASan and UBSan, from the top of the tree:
# the display page table of a Tile4 frame has a row of a power of two of
# entries (at least 8), as the display reads it, and every tile of the
# frame the plane shows is read from the frame's own page; and checks that
# the direct scanout of a Tile4 frame (native.c) binds the frame with that
# table.
# Last line: PASS or FAIL.
#   sh tests/xe-dpt-host-test.sh [BUILD_DIR]
# PTE_C and NATIVE_C name other copies of the sources (a mutation).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/xe-dpt}
mkdir -p "$out"
xe=src/drivers/gpu/xe
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I include -I src -I $xe -I $xe/display \
    $xe/tests/host-xe-dpt-test.c ${PTE_C:-$xe/pte.c} \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" 2>"$out/test.log"
status=$?
if [ $status -ne 0 ]; then
	cat "$out/test.log"
	echo "FAIL (model test, status $status)"
	exit 1
fi

# xe_direct_bind() in native.c: the table's size and fill are the Tile4 table's, and the
# fits check asks the table's row.
native=${NATIVE_C:-$xe/display/native.c}
bind=$(awk '
	/^xe_direct_bind\(/ { inside = 1 }
	inside && /drv_xe_dpt_tile4_bytes\(layout->width, layout->stride, layout->height\)/ { size = 1 }
	inside && /drv_xe_dpt_tile4_fill\(slot->dpt\.buffer\.address, bus_address, layout->width, layout->stride, layout->height, pat_index\)/ { fill = 1 }
	inside && /^}/ { inside = 0 }
	END { if (size && fill) print "ok" }
' "$native")
if [ "$bind" != "ok" ]; then
	echo "FAIL (xe_direct_bind does not bind a Tile4 frame with the display page table of its width)"
	exit 1
fi
fits=$(awk '
	/^drv_xe_native_tile4_fits\(/ { inside = 1 }
	inside && /drv_xe_dpt_tile4_pitch\(width, stride\) == 0U/ { pitch = 1 }
	inside && /^}/ { inside = 0 }
	END { if (pitch) print "ok" }
' "$native")
if [ "$fits" != "ok" ]; then
	echo "FAIL (the Tile4 fit does not ask for the table's row)"
	exit 1
fi
echo PASS
