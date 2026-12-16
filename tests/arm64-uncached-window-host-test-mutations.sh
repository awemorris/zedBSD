#!/bin/sh
# Mutation check of tests/arm64-uncached-window-host-test.c, built twice:
# with the small arena, and with an arena of more than a gigabyte.
#
#   sh tests/arm64-uncached-window-host-test-mutations.sh [WORKDIR]
#
# The test must PASS on the unchanged src/hal/arm64 first.  Each mutation
# then changes one thing in a copy of the directory; the test must FAIL (or
# abort) for it.  Prints `Un: KILLED` or `Un: SURVIVED`; exits 1 if the
# unchanged source did not pass or any mutation survived, did not apply or
# did not build.  Nothing is removed: the copies stay in WORKDIR (default
# build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/arm64-uncached-window-mut}
SRC=src/hal/arm64/space.c
TEST=tests/arm64-uncached-window-host-test.c
mkdir -p "$WORK"
survived=0

# prepare ID: makes a copy of the directory and the test under WORK/ID.
prepare() {
	id=$1
	mkdir -p "$WORK/$id/src/hal" "$WORK/$id/tests"
	cp -r "$ROOT/src/hal/arm64" "$WORK/$id/src/hal/"
	cp "$ROOT"/src/hal/*.h "$WORK/$id/src/hal/"
	cp "$ROOT/$TEST" "$WORK/$id/tests/"
}

# build ID: compiles both builds of the test of the copy; returns nonzero if one does not build.
build() {
	id=$1
	: >"$WORK/$id/build.log"
	build_one "$id" test "" || return 1
	build_one "$id" test-big '-DARM64_UNCACHED_ARENA_SIZE=(1088ULL<<21)' || return 1
}

# build_one ID NAME DEFINE: compiles the test of the copy into WORK/ID/NAME.
build_one() {
	id=$1
	name=$2
	define=$3
	cc $define -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits \
	    -Wno-unused-but-set-variable -Wno-unused-function -Wno-unused-variable \
	    -I"$ROOT" -I"$ROOT/include" \
	    -I"$WORK/$id/src/hal/arm64" -I"$WORK/$id/src/hal/arm64/bsp-rpi5" \
	    -I"$WORK/$id/src/hal/arm64/bsp-rpi-common" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/$TEST" -o "$WORK/$id/$name" >>"$WORK/$id/build.log" 2>&1
}

# run ID: runs both builds in parallel; returns nonzero if either failed.
run() {
	id=$1
	timeout 300 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1 &
	small=$!
	timeout 300 "$WORK/$id/test-big" >"$WORK/$id/run-big.log" 2>&1
	big=$?
	wait $small
	small=$?
	[ "$small" -eq 0 ] && [ "$big" -eq 0 ]
}

# Runs the unchanged source first: it must pass.
prepare U0
if ! build U0; then
	echo "U0: DID NOT BUILD (see $WORK/U0/build.log)"
	exit 1
fi
if ! run U0; then
	echo "U0: the unchanged source FAILED (see $WORK/U0/run.log and run-big.log)"
	exit 1
fi
echo "U0: PASS (unchanged source)"

# mutate ID PERL-EXPRESSION: applies the expression to a copy and runs the test.
mutate() {
	id=$1
	expr=$2
	prepare "$id"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build "$id"; then
		echo "$id: DID NOT BUILD (see $WORK/$id/build.log)"
		survived=$((survived + 1))
		return
	fi
	if run "$id"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(cat "$WORK/$id/run.log" "$WORK/$id/run-big.log" | grep -m1 -E '^(FAIL|HAL_FATAL|FAILED)|ERROR|runtime error' | sed 's|[^ ]*/tests/||' | cut -c1-110))"
	fi
}

# U1: a view always goes to the top, as the old window did (nothing is reused).
mutate U1 's/for \(chunk = 0; chunk < uncached_top; chunk\+\+\)/for (chunk = uncached_top; chunk < uncached_top; chunk++)/g'
# U2: the pages are freed before the TLB flush of an unmap.
mutate U2 's/(\tarm64_flush_tlb\(\);\n\n)(\t\/\* Frees the pages for a later view[^\n]*\n\tuncached_rooms_refresh\([^\n]*\n[^\n]*\);\n)/$2\n$1/'
# U2b: an unmap does not flush the TLB at all.
mutate U2b 's/\tarm64_flush_tlb\(\);\n\n(\t\/\* Frees the pages for a later view)/\n$1/'
# U3: the search for a run of free entries is off by one.
mutate U3 's/if \(length == pages\)\n(\t+return first;)/if (length == pages + 1)\n$1/'
# U4: an unmap does not work out the room again.
mutate U4 's/\tuncached_rooms_refresh\(\(start - ARM64_UNCACHED_BASE\)[^\n]*\n[^\n]*\);\n//'
# U5: a map does not work out the room again.
mutate U5 's/\tuncached_rooms_refresh\(first_chunk, last_chunk\);\n//'
# U6: a map does not raise the top.
mutate U6 's/\twhile \(uncached_top <= last_chunk\) \{\n[^\n]*\n[^\n]*\n\t\}\n//'
# U7: a map links each chunk's tables as it takes them, so a shortage comes after some are linked.
mutate U7 's/error = uncached_spare_fill\(missing, &spare\);/error = uncached_spare_fill(0, \&spare);/; s/(\tfor \(chunk = first_chunk; chunk <= last_chunk; chunk\+\+\))\n(\t\tuncached_chunk_table_make\(chunk, &spare\);)/$1 {\n\t\terror = uncached_spare_fill(uncached_tables_missing(chunk, chunk), \&spare);\n\t\tif (error != HAL_OK) {\n\t\t\tarm64_spin_unlock(&kernel_table_lock, enabled);\n\t\t\treturn error;\n\t\t}\n$2\n\t}/'
# U8: a shortage while taking the tables does not give back the pages already taken.
mutate U8 's/\t\t\tuncached_spare_release\(spare\);\n\n\t\t\t\/\* Reports why the page could not be taken. \*\/\n(\t\t\treturn error;)/$1/'
# U9: a view larger than a chunk does not start at a chunk's start.
mutate U9 's/(if \(run_first \+ need > ARM64_UNCACHED_CHUNKS\)\n\t\treturn HAL_ERR_NOMEM;\n\t\*first_chunk = run_first;\n\t\*first_page = )0;/${1}1;/'
# U10: an unmap does not refuse a range with a free page in it.
mutate U10 's/if \(error != HAL_OK \|\| \(\*leaf & PTE_VALID\) == 0\) \{/if (error != HAL_OK) {/'
# U11: an unmap works out the room of the first chunk only.
mutate U11 's/\(start - ARM64_UNCACHED_BASE \+ \(uint64_t\)size - 1U\) \/ ARM64_UNCACHED_CHUNK_SIZE\);/(start - ARM64_UNCACHED_BASE) \/ ARM64_UNCACHED_CHUNK_SIZE);/'
# U12: a large view takes any series of chunks that have some room, not wholly free ones.
mutate U12 's/if \(uncached_room\[chunk\] != ARM64_UNCACHED_CHUNK_PAGES\) \{\n\t\t\trun_length = 0;/if (uncached_room[chunk] == 0) {\n\t\t\trun_length = 0;/'
# X1: a map does not flush after it has written the entries of its view.
mutate X1 's/(\t\/\* Publishes the entries to the walker. \*\/\n)\tarm64_flush_tlb\(\);\n/$1/'
# X2: the count of missing tables never sees a new gigabyte (needs the big arena).
mutate X2 's/if \(!new_gigabyte && gigabyte != /if (0 \&\& gigabyte != /'
# U13: an unmap takes an address outside the arena, and the entry lookup does not refuse it
# either (each check alone is covered by the other, so both go).
mutate U13 's/\tif \(start < ARM64_UNCACHED_BASE \|\| start - ARM64_UNCACHED_BASE >= ARM64_UNCACHED_ARENA_SIZE\)\n\t\treturn HAL_ERR_INVALID;\n\tif \(\(uint64_t\)size > ARM64_UNCACHED_ARENA_SIZE - \(start - ARM64_UNCACHED_BASE\)\)\n/\tif (start < ARM64_UNCACHED_BASE)\n/; s/\tif \(address < ARM64_UNCACHED_BASE \|\| chunk >= ARM64_UNCACHED_CHUNKS\)\n\t\treturn HAL_ERR_INVALID;\n//'
if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) survived or did not apply"
	exit 1
fi
echo "all mutations killed"
exit 0
