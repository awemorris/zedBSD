#!/bin/sh
# Builds and runs tests/arm64-page-placement-host-test.c, then checks that
# it notices single changes of src/hal/arm64/page.c.
#
#   sh tests/arm64-page-placement-host-test.sh [WORKDIR]
#
# The unchanged page.c must PASS.  Each mutation then changes one thing in
# a copy of the file; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`; exits 1 if the unchanged source did not pass, or if a
# mutation survived, did not apply or did not build.
#
# Nothing is removed: the copies stay in WORKDIR (default build/tmp).
# The compiler is clang: the test counts page.c's bitmap reads with
# -fsanitize-coverage=func,trace-loads.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/arm64-page-placement}
CC=${CC:-clang}
SRC=$ROOT/src/hal/arm64/page.c
TEST=$ROOT/tests/arm64-page-placement-host-test.c
mkdir -p "$WORK"
survived=0

# The unchanged source runs under the sanitizers; the mutations, which are many, without.
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"

# build SOURCE OUTPUT FLAGS: compiles the test around one version of page.c.
build() {
	"$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-type-limits -fsanitize-coverage=func,trace-loads \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src/hal/arm64" \
	    -I"$ROOT/src/hal/arm64/bsp-rpi5" -I"$ROOT/src/hal/arm64/bsp-rpi-common" \
	    $3 -DPAGE_SOURCE="\"$1\"" "$TEST" -o "$2" >"$2.build.log" 2>&1
}

# The unchanged source must pass.
if ! build "$SRC" "$WORK/test" "$SANITIZE"; then
	echo "the test DID NOT BUILD (see $WORK/test.build.log)"
	exit 1
fi
if ! timeout 300 "$WORK/test"; then
	echo "the unchanged source FAILED"
	exit 1
fi

# mutate ID PERL-EXPRESSION: applies the expression to a copy and runs the test.
mutate() {
	perl -0pe "$2" "$SRC" >"$WORK/$1.c"
	if cmp -s "$SRC" "$WORK/$1.c"; then
		echo "$1: DID NOT APPLY"
		survived=1
		return
	fi
	if ! build "$WORK/$1.c" "$WORK/$1" ""; then
		echo "$1: DID NOT BUILD (see $WORK/$1.build.log)"
		survived=1
		return
	fi
	if timeout 300 "$WORK/$1" >"$WORK/$1.log" 2>&1; then
		echo "$1: SURVIVED"
		survived=1
	else
		echo "$1: KILLED"
	fi
}

# The first GiB is searched from its bottom, as before.
mutate M1 's/alloc_low_down\(req_size, alignment, block\);/alloc_ram(req_size, alignment, 0, UINT64_MAX, 0, block) == HAL_OK ? HAL_OK : alloc_low_down(req_size, alignment, block);/'
# The search down the first GiB starts before the final tables.
mutate M2 's/alloc_ram\(req_size, alignment, 0, UINT64_MAX, 0, block\);\n\t\}/alloc_low_down(req_size, alignment, block);\n\t}/'
# Freeing a page does not raise the end.
mutate M3 's/low_free_end = low_end;/(void)low_end;/'
# Freeing raises the end to the freed run's start only.
mutate M4 's/low_end = first \+ count;/low_end = first;/'
# A search does not lower the end to the highest free page first.
mutate M5 's/\tlow_free_end = free_end\(low_free_end\);\n//'
# A search lowers the end to the run it found.
mutate M6 's/(claim_run\(start, need\);\n\tallocated_pages \+= need;\n\t\*block)/low_free_end = start;\n\t$1/'
# The alignment is dropped.
mutate M7 's/start % align_pages/start % (align_pages \/ align_pages)/'
# The search down passes over a word whose only free page is its lowest.
mutate M8 's/(\nfree_end\(\n.*?)while \(word == UINT32_MAX\)/$1while ((word | 1U) == UINT32_MAX)/s'
# Pages at and above the end are taken as free ones below it.
mutate M9 's/ \| ~\(UINT32_MAX >> \(31U - \(\(end - 1U\) & 31U\)\)\)//'
# The pages are not accounted for.
mutate M10 's/(claim_run\(start, need\);\n)\tallocated_pages \+= need;\n(\t\*block)/$1$2/'
# A run across the end of the first GiB is not looked for.
mutate M11 's/if \(need <= 1U\)/if (need != 0U)/'
# The end is not set at boot.
mutate M12 's/\tlow_free_end = PMEM_HIGH_FIRST_PAGE;\n\thal_printf/\thal_printf/'
# The page below the one found occupied is passed over.
mutate M13 's/end = free_end\(occupied\);/end = free_end(occupied - 1U);/'
# Freeing a run that starts below the GiB's end leaves the search above it alone.
mutate M14 's/first \+ count > PMEM_HIGH_FIRST_PAGE\)/first >= PMEM_HIGH_FIRST_PAGE)/'
# The search down goes to the occupied page found without passing the occupied words below it.
mutate M15 's/end = free_end\(occupied\);/end = occupied;/'
# The last search looks at all of RAM again.
mutate M16 's/alloc_ram\(size, alignment, floor, last, 0, block\)/alloc_ram(size, alignment, floor * 0U, last | UINT64_MAX, 0, block)/'
# The window around the GiB's end starts one page late.
mutate M17 's/PMEM_HIGH_FIRST_PAGE - need \+ 1U/PMEM_HIGH_FIRST_PAGE - need + 2U/'
# The window around the GiB's end stops one page early.
mutate M18 's/PMEM_HIGH_FIRST_PAGE \+ need - 1U/PMEM_HIGH_FIRST_PAGE + need - 2U/'

exit $survived
