#!/bin/sh
# Mutation check of tests/exec-stack-host-test.c (BUG-816).
#
#   sh tests/exec-stack-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/kern/exec-stack.h or
# src/kern/exec/exec-stack.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/exec-stack-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE (h or c) and runs the test.
mutate() {
	id=$1
	which=$2
	expr=$3
	n=$((n + 1))
	mkdir -p "$WORK/$id/kern"
	cp "$ROOT/include/kern/exec-stack.h" "$WORK/$id/kern/exec-stack.h"
	cp "$ROOT/src/kern/exec/exec-stack.c" "$WORK/$id/exec-stack.c"
	if [ "$which" = h ]; then
		target="$WORK/$id/kern/exec-stack.h"
	else
		target="$WORK/$id/exec-stack.c"
	fi
	perl -0pi -e "$expr" "$target"
	if { [ "$which" = h ] && cmp -s "$ROOT/include/kern/exec-stack.h" "$target"; } ||
	    { [ "$which" = c ] && cmp -s "$ROOT/src/kern/exec/exec-stack.c" "$target"; }; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -DKERN_USER_ABI_LP64 -I"$WORK/$id" -I"$ROOT/include" \
	    "$WORK/$id/exec-stack.c" "$ROOT/tests/exec-stack-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: the default soft limit goes back to 1 MiB (the original bug).
mutate M1 h 's/(EXEC_STACK_DEFAULT_SIZE\t\t)\(8U/$1(1U/'
# M2: the cap on the soft depth is dropped; this is also the guard that keeps
# the page rounding from overflowing on a huge soft limit.
mutate M2 c 's/\tif \(soft >= EXEC_STACK_RESERVE_MAX\)\n\t\treturn EXEC_STACK_RESERVE_MAX;\n//'
# M3: the clamp to the least stack is dropped.
mutate M3 c 's/\tif \(size < EXEC_STACK_MIN\)\n\t\tsize = EXEC_STACK_MIN;\n//'
# M4: the cut to the address space budget is dropped.
mutate M4 c 's/\tif \(size > available\)\n\t\tsize = available;\n//'
# M5: the soft depth is not rounded up to a page.
mutate M5 c 's/\tsize = \(size \+ KERN_PAGE_SIZE - 1U\) & ~\(uint64_t\)\(KERN_PAGE_SIZE - 1U\);\n//'
# M6: the most goes up to 512 MiB.
mutate M6 h 's/(EXEC_STACK_RESERVE_MAX\t\t)\(64U/$1(512U/'
# M7: a budget that cannot hold the least stack is not an error.
mutate M7 c 's/\tif \(size < EXEC_STACK_MIN\)\n\t\treturn ENOMEM;\n//'
# M8: the guard is not taken from the budget.
mutate M8 c 's/available = address_budget - EXEC_STACK_GUARD_SIZE;/available = address_budget;/'
# M9: the mapping is not raised to the least reserve (R = soft only).
mutate M9 c 's/\tif \(size < EXEC_STACK_RESERVE_MIN\)\n\t\tsize = EXEC_STACK_RESERVE_MIN;\n//'
# M10: the fault boundary is off by one (the page exactly soft deep is refused).
mutate M10 c 's/> exec_stack_soft_size\(soft\)\)/>= exec_stack_soft_size(soft))/'
# M11: a page exactly at the reach is no longer always allowed.
mutate M11 c 's/page_address >= \*reach/page_address > *reach/'
# M12: a refused page lowers the reach too.
mutate M12 c 's/(exec_stack_soft_size\(soft\)\))\n\t\treturn 0;/$1 {\n\t\t*reach = page_address;\n\t\treturn 0;\n\t}/'
# M13: the reach is never lowered.
mutate M13 c 's/\t\*reach = page_address;\n\n\treturn 1;/\n\treturn 1;/'
# M14: the report takes max and min the wrong way round.
mutate M14 c 's/if \(reach < bottom\)/if (reach > bottom)/; s/if \(bottom < stack_bottom\)/if (bottom > stack_bottom)/'
# M15: the report ignores a reach deeper than the soft limit.
mutate M15 c 's/\tif \(reach < bottom\)\n\t\tbottom = reach;\n//'
# M16: the report may go below the mapping.
mutate M16 c 's/\tif \(bottom < stack_bottom\)\n\t\tbottom = stack_bottom;\n//'
# M17: the report does not guard a depth larger than the top (it wraps).
mutate M17 c 's/\tif \(depth >= \(uint64_t\)top\)\n\t\treturn stack_bottom;\n//'
# M18: the fault check ignores the soft limit when the reach is the top.
mutate M18 c 's/if \(page_address >= \*reach\)/if (page_address >= *reach || *reach == top)/'
# M19: the commit is the whole mapping again (the bug of BUG-849).
mutate M19 c 's/(exec_stack_commit_size\(\n\tuint64_t soft,\n\tuint64_t mapping_size\)\n\{\n\tuint64_t size;\n\n\t\/\*[^\n]*\*\/\n)\tsize = exec_stack_soft_size\(soft\);\n\tif \(size > mapping_size\)\n\t\tsize = mapping_size;/$1\tsize = mapping_size;/'
# M20: the commit may pass the mapping.
mutate M20 c 's/\tif \(size > mapping_size\)\n\t\tsize = mapping_size;\n//'
# M21: the extra is the whole wanted depth, not the difference.
mutate M21 c 's/return wanted - committed;/return wanted;/'
# M22: a covered depth is not detected (the difference wraps).
mutate M22 c 's/\tif \(wanted <= committed\)\n\t\treturn 0;\n//'
# M23: a raise does not add to the commit it keeps.
mutate M23 c 's/\t\*committed \+= \(size_t\)extra;\n//'
# M24: a raise adds before the charge is known, so a failure changes it.
mutate M24 c 's/\terror = vm_commit_reserve\(\(size_t\)extra\);\n\tif \(error != 0\)\n\t\treturn error;\n\t\*committed \+= \(size_t\)extra;/\t*committed += (size_t)extra;\n\terror = vm_commit_reserve((size_t)extra);\n\tif (error != 0)\n\t\treturn error;/'
# M25: a failed charge is reported as success.
mutate M25 c 's/\tif \(error != 0\)\n\t\treturn error;\n\t\*committed/\t(void)error;\n\t*committed/'
# M26: a raise that needs nothing still charges a page.
mutate M26 c 's/\tif \(extra == 0\)\n\t\treturn 0;/\tif (extra == 0)\n\t\textra = KERN_PAGE_SIZE;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
