#!/bin/sh
# Mutation check of tests/amd64-space-table-bound-host-test.c.
#
#   sh tests/amd64-space-table-bound-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/space.c; the
# test must FAIL (or abort) for it.  Prints `Nn: KILLED` or `Nn: SURVIVED`;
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
		echo "$id: KILLED ($(grep -m1 -E '^(FAIL|HAL_FATAL|FAILED)|ERROR|runtime error' "$WORK/$id/run.log" | sed 's|[^ ]*/tests/||' | cut -c1-110))"
	fi
}

# N1: unmap does not look at the path of a leaf that emptied its table.
mutate N1 's/if \(table_count_get\(owner\) == 0\)\n(\t+detach_path\(space, address \+ offset)/if (0)\n$1/'
# N2: unmap detaches only for a range of one leaf table's span or more (the old rule).
mutate N2 's/if \(table_count_get\(owner\) == 0\)\n(\t+detach_path\(space, address \+ offset)/if (table_count_get(owner) == 0 \&\& size >= 512U * PAGE_SIZE)\n$1/'
# N3: the walk up the path stops after the first table.
mutate N3 's/(\t\tdetached_push\(space, list, paddr\);\n)(\t\}\n\})/$1\t\tbreak;\n$2/'
# N4: a detached table does not lower the count of the entry above it.
mutate N4 's/\t\tif \(depth > 0\)\n\t\t\ttable_count_adjust\(entry\[depth - 1\], -1\);\n//'
# N5: the parent entry of a detached table is left pointing at it.
mutate N5 's/\t\t\*entry\[depth\] = 0;\n//'
# N6: a failed map does not prune the path of the page that failed.
mutate N6 's/\*\/\n\t\t\tdetach_path\(space, address \+ offset, &detached\);\n/*\/\n/'
# N7: the rollback of a failed map does not detach the table a leaf emptied.
mutate N7 's/if \(table_count_get\(owner\) == 0\)\n(\t+detach_path\(space, address \+ rollback)/if (0)\n$1/'
# N8: the full shootdown is done before the tables are disconnected, not after.
mutate N8 's/\t\/\* Closes every cached translation of the space on every CPU\. \*\/\n\tshootdown\(space, NULL, 0\);\n\n/\t(void)space;\n\n/; s/(\tdetached\.count = 0;\n)(\tfor)/$1\tshootdown(space, NULL, 0);\n$2/'
# N9: the shootdown before the release covers one page, not the space.
mutate N9 's/\tshootdown\(space, NULL, 0\);\n\n(\t\/\* Returns the storage)/\tshootdown(space, (void *)PAGE_SIZE, PAGE_SIZE);\n\n$1/'
# N10: the storage is returned before the shootdown.
mutate N10 's/(\t\/\* Closes every cached translation of the space on every CPU\. \*\/\n\tshootdown\(space, NULL, 0\);\n\n)(\t\/\* Returns the storage after every CPU has acknowledged\. \*\/\n[^\n]*\n[^\n]*\n)(\tlist->count = 0;\n)/$2$1$3/'
# N11: a full list is not released, so the list overflows.
mutate N11 's/if \(list->count == AMD64_DETACH_BATCH\)/if (0)/'
# N12: unmap flushes only the range and returns the tables without a full shootdown.
mutate N12 's/\tif \(detached\.count != 0\) \{\n\t\tdetached_release\(space, &detached\);\n\t\} else \{\n\t\tshootdown\(space, pointer, size\);\n\t\}/\tshootdown(space, pointer, size);\n\twhile (detached.count != 0)\n\t\ttable_release(detached.table[--detached.count]);/'
# N13: destroy releases the level-3 table but not the tables below it.
mutate N13 's/table_release\(\(hal_physaddr_t\)\(entry3 & AMD64_PTE_ADDR_MASK\)\);/(void)entry3;/; s/table_release\(\(hal_physaddr_t\)\(entry2 & AMD64_PTE_ADDR_MASK\)\);/(void)entry2;/'
# N14: destroy releases what a leaf table maps instead of the leaf table.
mutate N14 's/table_release\(\(hal_physaddr_t\)\(entry3 & AMD64_PTE_ADDR_MASK\)\);/table_release((hal_physaddr_t)(table_at(entry3)[0] \& AMD64_PTE_ADDR_MASK));/'
# N15: destroy walks the whole top-level table, kernel half included.
mutate N15 's/for \(first = 0; first < 256U; first\+\+\)/for (first = 0; first < 512U; first++)/'
# N16: a new table is not cleared.
mutate N16 's/\thal_memset\(amd64_phys_to_direct\(\*paddr\), 0, PAGE_SIZE\);\n//'
# N17: unmap allocates kernel memory.
mutate N17 's/(\tdetached\.count = 0;\n)(\tfor)/$1\tkernel_free(kernel_alloc(8));\n$2/'
# N18: unmap that detaches no table does not flush the range it cleared.
mutate N18 's/\t\} else \{\n\t\tshootdown\(space, pointer, size\);\n\t\}/\t}/'
# N19: a failed map that detaches no table does not flush the leaves it rolled back.
mutate N19 's/\t\t\t\} else if \(offset != 0\) \{\n\t\t\t\tshootdown\(space, pointer, offset\);\n\t\t\t\}/\t\t\t}/'
# N20: destroy does not check the counts of the directories and of the level-3 tables.
mutate N20 's/if \(count2 != table_count_get\(&pdpt\[second\]\)\)/if (0)/; s/if \(count1 != table_count_get\(&space->pml4\[first\]\)\)/if (0)/'
# N21: destroy does not check the count of the directories.
mutate N21 's/if \(count2 != table_count_get\(&pdpt\[second\]\)\)/if (0)/'
# N22: destroy does not check the count of the level-3 tables.
mutate N22 's/if \(count1 != table_count_get\(&space->pml4\[first\]\)\)/if (0)/'
# N23: destroy counts the directories of a level-3 table wrongly (a leaf table also counts).
mutate N23 's/\t\t\t\tcount2\+\+;\n/\t\t\t\tcount2++;\n\t\t\t\tcount1++;\n/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
