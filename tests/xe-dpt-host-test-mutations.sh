#!/bin/sh
# Mutation check of tests/xe-dpt-host-test.sh.
#
#   sh tests/xe-dpt-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of pte.c or native.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did
# not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/xe-dpt-mut}
xe=src/drivers/gpu/xe
bad=0
n=0

# mutate ID pte|native PERL-EXPRESSION
mutate() {
	id=$1
	which=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	if [ "$which" = native ]; then
		src=$ROOT/$xe/display/native.c
		dst=$dir/native.c
	else
		src=$ROOT/$xe/pte.c
		dst=$dir/pte.c
	fi
	cp "$src" "$dst"
	perl -0pi -e "$expr" "$dst"
	if cmp -s "$src" "$dst"; then
		echo "$id: NOT APPLIED"
		bad=$((bad + 1))
		return
	fi
	if [ "$which" = native ]; then
		(cd "$ROOT" && NATIVE_C=$dst sh tests/xe-dpt-host-test.sh "$dir/out") >"$dir/run.log" 2>&1
	else
		(cd "$ROOT" && PTE_C=$dst sh tests/xe-dpt-host-test.sh "$dir/out") >"$dir/run.log" 2>&1
	fi
	if grep -q 'FAIL (build)' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		bad=$((bad + 1))
	elif [ "$(tail -n 1 "$dir/run.log")" = PASS ]; then
		echo "$id: SURVIVED"
		bad=$((bad + 1))
	else
		echo "$id: KILLED"
	fi
}

# The first, unmutated, run passes.
(cd "$ROOT" && sh tests/xe-dpt-host-test.sh "$WORK/base") >"$WORK.base.log" 2>&1
if [ "$(tail -n 1 "$WORK.base.log")" != PASS ]; then
	echo "the unmutated test does not pass"
	exit 1
fi

# M1: the row is not rounded up to a power of two (the packed order).
mutate M1 pte 's/while \(pitch < width_tiles\)\n\t\tpitch <<= 1;//'
# M2: the fill packs the tiles by the width (the old order).
mutate M2 pte 's/table\[row \* pitch \+ column\] = entry;/table[row * width_tiles + column] = entry;/'
# M3: the padding is left as it was.
mutate M3 pte 's/table\[row \* pitch \+ column\] = 0U;\n\t\t\t\tcontinue;/continue;/'
# M4: the least row is 1, not 8.
mutate M4 pte 's/pitch = XE_DPT_ROW_MIN;/pitch = 1U;/'
# M5: a row of tiles is the width's tiles in the pages, not the stride's.
mutate M5 pte 's/\(row \* src_tiles \+ column\) \* XE_PAGE_BYTES/(row * width_tiles + column + 0U * src_tiles) * XE_PAGE_BYTES/'
# M6: the table is a row short.
mutate M6 pte 's/rows = \(\(uint64_t\)height \+ XE_DPT_TILE_ROWS - 1U\) \/ XE_DPT_TILE_ROWS;\n\n\t\/\* Succeeded: the entries/rows = ((uint64_t)height) \/ XE_DPT_TILE_ROWS;\n\n\t\/* Succeeded: the entries/'
# M7: the row rounds down to a power of two.
mutate M7 pte 's/while \(pitch < width_tiles\)\n\t\tpitch <<= 1;/while ((pitch << 1) <= width_tiles)\n\t\tpitch <<= 1;/'
# M8: a stride that rounds higher is served.
mutate M8 pte 's/if \(src_tiles > pitch\)\n\t\treturn 0U;//'
# M9: a padding entry is written too (the width's tiles are counted by the stride).
mutate M9 pte 's/if \(column >= width_tiles\) \{/if (column >= src_tiles + 0U * width_tiles) {/'
# M10: the direct bind packs again with the old table.
mutate M10 native 's/drv_xe_dpt_tile4_fill\(slot->dpt\.buffer\.address, bus_address, layout->width, layout->stride, layout->height, pat_index\)/drv_xe_native_dpt_fill(slot->dpt.buffer.address, bus_address, bytes, pat_index)/'
# M11: the fit does not ask the table's row.
mutate M11 native 's/\tif \(drv_xe_dpt_tile4_pitch\(width, stride\) == 0U\)\n\t\treturn 0;\n//'

echo "$n mutations, $bad not killed"
[ "$bad" -eq 0 ]
