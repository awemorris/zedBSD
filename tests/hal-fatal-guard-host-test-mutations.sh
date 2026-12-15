#!/bin/sh
# Mutation check of tests/hal-fatal-guard-host-test.c.
#
#   sh tests/hal-fatal-guard-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/hal/fatal-guard.h; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1
# if any mutation survived, did not apply, or did not build.
#
# The last mutation (split compare-and-exchange) is caught only by the
# thread race, which is a matter of chance: the test is run up to RUNS times
# and the mutation counts as killed when any run fails.  The number of runs
# and the time they took are printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/hal-fatal-guard-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
RUNS=5
survived=0

# mutate ID RUNS PERL-EXPRESSION: applies the expression to a copy of the header and runs the test up to RUNS times.
mutate() {
	id=$1
	runs=$2
	expr=$3
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/hal" "$WORK/$id/tests"
	cp "$ROOT/src/hal/fatal-guard.h" "$WORK/$id/src/hal/fatal-guard.h"
	cp "$ROOT/tests/hal-fatal-guard-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/hal/fatal-guard.h"
	if cmp -s "$ROOT/src/hal/fatal-guard.h" "$WORK/$id/src/hal/fatal-guard.h"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! clang -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT/include" -pthread \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/hal-fatal-guard-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	run=1
	start=$(date +%s)
	while [ "$run" -le "$runs" ]; do
		if ! timeout 200 "$WORK/$id/test" >"$WORK/$id/run$run.log" 2>&1; then
			end=$(date +%s)
			echo "$id: KILLED on run $run of $runs in $((end - start)) s ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run$run.log"))"
			return
		fi
		run=$((run + 1))
	done
	end=$(date +%s)
	echo "$id: SURVIVED ($runs runs, $((end - start)) s)"
	survived=$((survived + 1))
}

# M1: the owner is stored without the plus one.
mutate M1 1 's/stored = cpu \+ 1U;/stored = cpu;/'
# M2: AGAIN and OTHER are swapped.
mutate M2 1 's/if \(expected != stored\)\n\t\treturn HAL_FATAL_ENTRY_OTHER;/if (expected == stored)\n\t\treturn HAL_FATAL_ENTRY_OTHER;/'
# M3: a losing entry overwrites the owner.
mutate M3 1 's/if \(taken\)\n\t\treturn HAL_FATAL_ENTRY_FIRST;/if (taken)\n\t\treturn HAL_FATAL_ENTRY_FIRST;\n\t__atomic_store_n(&guard->owner, stored, __ATOMIC_RELAXED);/'
# M4: a guard always hands over.
mutate M4 1 's/if \(ready != 0U\)\n\t\treturn 1;/if (1)\n\t\treturn 1;/'
# M5: the mark writes zero.
mutate M5 1 's/&guard->kernel_ready, 1U,/\&guard->kernel_ready, 0U,/'
# M6: a value above the unknown one is not folded into it.
mutate M6 1 's/if \(cpu > HAL_FATAL_GUARD_CPU_UNKNOWN\)\n\t\tcpu = HAL_FATAL_GUARD_CPU_UNKNOWN;//'
# M7: the unknown CPU can be the owner again.
mutate M7 1 's/if \(cpu == HAL_FATAL_GUARD_CPU_UNKNOWN\)\n\t\treturn HAL_FATAL_ENTRY_OTHER;//'
# M8: the limit of AGAIN entries is one too many (> for >=).
mutate M8 1 's/count >= HAL_FATAL_GUARD_AGAIN_MAX/count > HAL_FATAL_GUARD_AGAIN_MAX/'
# M9: there is no limit of AGAIN entries.
mutate M9 1 's/if \(count >= HAL_FATAL_GUARD_AGAIN_MAX\)\n\t\treturn HAL_FATAL_ENTRY_HALT;//'
# M10: a CPU that is not the owner also counts an entry.
mutate M10 1 's/if \(expected != stored\)\n\t\treturn HAL_FATAL_ENTRY_OTHER;/(void)__atomic_add_fetch(&guard->again, 1U, __ATOMIC_RELAXED);\n\tif (expected != stored)\n\t\treturn HAL_FATAL_ENTRY_OTHER;/'
# M11: the compare-and-exchange is a load and a store (only the race sees this).
mutate M11 "$RUNS" 's/taken = __atomic_compare_exchange_n\(.*?__ATOMIC_ACQUIRE\);/expected = guard->owner;\n\ttaken = 0;\n\tif (expected == 0U) {\n\t\tguard->owner = stored;\n\t\ttaken = 1;\n\t}/s'

echo "mutations: 11, not killed: $survived"
test "$survived" -eq 0
