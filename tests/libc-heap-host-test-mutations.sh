#!/bin/sh
# Mutation check of tests/libc-heap-host-test.c.
#
#   sh tests/libc-heap-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/heap.c; the test must
# FAIL for it (a failed check, or a signal).  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/bug723/mutations}
mkdir -p "$WORK"
survived=0
n=0
FLAGS="-std=c11 -O1 -g -D_GNU_SOURCE -I $ROOT -Dmalloc=zh_malloc -Dcalloc=zh_calloc -Drealloc=zh_realloc -Dfree=zh_free"

# mutate ID PERL-EXPRESSION: applies the expression to a copy of heap.c and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/src/libc/heap.c" "$WORK/$id/heap.c"
	perl -0pi -e "$expr" "$WORK/$id/heap.c"
	if cmp -s "$ROOT/src/libc/heap.c" "$WORK/$id/heap.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc $FLAGS "$ROOT/tests/libc-heap-host-test.c" "$WORK/$id/heap.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 300 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: a block at the end of the heap no longer grows the heap under it.
mutate M1 's/grown = extend_last_block\(heap, block, capacity\);/grown = 0;/'
# M2: a free block before the block is no longer used.
mutate M2 's/joined = take_previous_free\(heap, block, capacity, size\);/joined = NULL;/'
# M3: freeing a block of its own mapping does not unmap it.
mutate M3 's/error = ops->unmap\(ops->context, segment->map_begin, size\);/error = 0;/'
# M4: freeing a block of its own mapping leaves its entry in the table.
mutate M4 's/\tsegment_remove\(heap, index\);\n\}\n\n\/\*\n \* Resizes/}\n\n\/*\n * Resizes/'
# M5: a mapping that grew in place keeps its old end.
mutate M5 's/\tsegment->map_end \+= mapped;\n//'
# M6: the search of the table puts an address at a mapping's start before it.
mutate M6 's/if \(heap->segments\[middle\]\.map_begin <= address\)/if (heap->segments[middle].map_begin < address)/'
# M7: a block split off in a mapping becomes the last block of the grown memory.
mutate M7 's/\telse if \(block_in_brk\(heap, tail\)\)\n\t\theap->last = tail;/\telse\n\t\theap->last = tail;/'
# M8: a trim leaves the heap's end and its size where they were.
mutate M8 's/\t__atomic_store_n\(&heap->end, heap->end - amount, __ATOMIC_RELEASE\);\n\theap->original_size -= amount;\n//'
# M9: the heap never takes a mapping for small blocks.
mutate M9 's/return segment_create_shared\(heap, minimum\);/return 0;/'
# M13: no wholly free mapping of small blocks is kept as the spare.
mutate M13 's/\tspare_free = 0;\n\tif \(heap->spare != NULL/\tspare_free = 1;\n\tif (0 \&\& heap->spare != NULL/'
# M10: the size of a mapping is not checked for overflow.
mutate M10 's/\tif \(capacity > SIZE_MAX - header\)\n\t\treturn NULL;\n\tneed = header \+ capacity;/\tneed = header + capacity;/'
# M12: the table gets its room after the mapping was taken, which leaks the mapping when it fails.
mutate M12 's/\treserved = segment_reserve\(heap\);\n\tif \(!reserved\)\n\t\treturn NULL;\n/\treserved = 1;\n/; s/(\tif \(mapped < need\) \{\n\t\t\(void\)ops->unmap\(ops->context, mapped_start, mapped\);\n\t\treturn NULL;\n\t\}\n)/$1\treserved = segment_reserve(heap);\n\tif (!reserved)\n\t\treturn NULL;\n/'
# M14: a refill of the thread's cache gives a block with more room than its class back.
mutate M14 's/(\t\t\t\/\*\n\t\t\t \* The others wait in the class)/\t\t\tif (block->capacity != capacity) {\n\t\t\t\theap_allocator_free(heap, payload);\n\t\t\t\tcontinue;\n\t\t\t}\n$1/'
# M15: a refill stops at a block with more room than its class.
mutate M15 's/(\t\t\t\/\*\n\t\t\t \* The others wait in the class)/\t\t\tif (block->capacity != capacity) {\n\t\t\t\theap_allocator_free(heap, payload);\n\t\t\t\tbreak;\n\t\t\t}\n$1/'
# M16: a block that waits in the thread's cache looks like one in use.
mutate M16 's/block->used = HEAP_CACHED_USED;/block->used = 0;/g'

echo "mutations: $n, survived or not applied: $survived"
[ "$survived" -eq 0 ]
