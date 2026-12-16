#!/bin/sh
# Mutation check of tests/amd64-space-table-bound-host-test.c.
#
#   sh tests/amd64-space-table-bound-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/space.c; the
# test must FAIL (or abort) for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`;
# exits 1 if any mutation survived, did not apply or did not build.
# Nothing is removed: the copies stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-space-table-bound-mut}
SRC=src/hal/x86_64/space.c
mkdir -p "$WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy and runs the test.
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id/src/hal" "$WORK/$id/tests"
	cp -r "$ROOT/src/hal/x86_64" "$WORK/$id/src/hal/"
	cp "$ROOT/tests/amd64-space-table-bound-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits \
	    -Wno-unused-but-set-variable -Wno-unused-function -Wno-unused-variable \
	    -I"$ROOT" -I"$ROOT/include" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/amd64-space-table-bound-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD (see $WORK/$id/build.log)"
		survived=$((survived + 1))
		return
	fi
	if timeout 300 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^(FAIL|HAL_FATAL|FAILED)|ERROR' "$WORK/$id/run.log" | cut -c1-100))"
	fi
}

# M1: unmap never releases an emptied table.
mutate M1 's/if \(emptied\)\n\t\tdetached = detach_range_tables/if (0)\n\t\tdetached = detach_range_tables/'
# M2: unmap releases only for a range of one leaf table'"'"'s span or more (the old rule).
mutate M2 's/if \(emptied\)\n\t\tdetached = detach_range_tables/if (emptied \&\& size >= 512U * PAGE_SIZE)\n\t\tdetached = detach_range_tables/'
# (A parent emptied by a detached child is looked at again by a second pass.
# The table list holds a child before its parent, since a child is made after
# the parent it hangs from, so one pass already finds both and that second
# pass is only a safeguard: its removal cannot be told by a test.)
# M4: a failed map keeps the tables it made.
mutate M4 's/detached = detach_range_tables\(space, address, size\);\n\n\t\t\t\/\* Flushes the broadest/detached = NULL;\n\n\t\t\t\/* Flushes the broadest/'
# M5: a table is detached without looking at its count.
mutate M5 's/\|\|\n\t\t\t    !table_is_empty\(page\)\)/)/'
# M6: the range filter skips tables that start after the range'"'"'s first address.
mutate M6 's/page->base >= end \|\|/page->base >= address + PAGE_SIZE ||/'
# M7: the parent'"'"'s count is not lowered by a detached child.
mutate M7 's/table_count_adjust\(upper, -1\);\n\t\t\t\tif/if/'
# M8: a failed map looks only at the first page of its range.
mutate M8 's/detach_range_tables\(space, address, size\);\n\n\t\t\t\/\* Flushes the broadest/detach_range_tables(space, address, PAGE_SIZE);\n\n\t\t\t\/* Flushes the broadest/'
# M9: the record of a released table is not freed.
mutate M9 's/\(void\)hal_pmem_free\(&page->paddr, PAGE_SIZE\);\n\t\tkernel_free\(page\);\n\t\ttable_count_drop\(\);\n\t\tpage = next;/(void)hal_pmem_free(&page->paddr, PAGE_SIZE);\n\t\ttable_count_drop();\n\t\tpage = next;/'
# M10: the parent entry of a detached table is left pointing at it.
mutate M10 's/\/\* Disconnects the empty table from its parent. \*\/\n\t\t\tpage->parent\[page->parent_index\] = 0;//'
# M11: an unmap frees the tables before any shootdown.
mutate M11 's/\/\* Flushes the full space when parent entries were disconnected. \*\/\n\tif \(detached != NULL\) \{\n\t\tshootdown\(space, NULL, 0\);\n\t\} else \{\n\t\tshootdown\(space, pointer, size\);\n\t\}//'
# M12: a table is created with the wrong span, so its range test misses it.
mutate M12 's/address & ~\(\(\(uintptr_t\)1 << shifts\[level\]\) - 1U\),/address,/'
# M13: the last page of a leaf table is not counted when it is unmapped.
mutate M13 's/\*leaf = 0;\n\t\t\ttable_count_adjust\(owner, -1\);\n\t\t\tif \(table_count_get/*leaf = 0;\n\t\t\tif (table_count_get/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
