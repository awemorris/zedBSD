#!/bin/sh
# Mutation check of tests/panic-state-host-test.c.
#
#   sh tests/panic-state-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/kern/panic.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/panic-state-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of panic.c and runs the test.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/tests"
	cp "$ROOT/src/kern/panic.c" "$WORK/$id/src/kern/panic.c"
	cp "$ROOT/tests/panic-state-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/panic.c"
	if cmp -s "$ROOT/src/kern/panic.c" "$WORK/$id/src/kern/panic.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! clang -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/panic-state-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run.log"))"
	fi
}

# M1: a CPU that entered as a non-owner before records again.
mutate M1 's/if \(panic_bit_set\(panic_entered_bits, hal_cpu_current\(\)\) != 0U\)/if (0)/'
# M2: a stopped CPU outside the asked mask is counted.
mutate M2 's/if \(cpu == self \|\| !hal_cpu_mask_test\(asked, cpu\)\)/if (cpu == self)/'
# M3: the wait for the others never ends early.
mutate M3 's/panic_stopped_count\(&asked, self\) < others\)/1)/'
# M4: the wait for the others is skipped.
mutate M4 's/counted = kern_rtc_read_counter\(&start, &frequency\) && frequency != 0U;/counted = 0;/'
# M5: the caller is printed before the record.
mutate M5 's/\treboot = panic_can_reboot\(\);\n\tif \(reboot\)\n\t\tpanic_puts\(record\);\n/\treboot = panic_can_reboot();\n/; s/(\tpanic_puts\(caller\);\n)/$1\tif (reboot)\n\t\tpanic_puts(record);\n/'
# M6: the nested halt stops only this CPU, through the printing path.
mutate M6 's/\t\thal_cpu_panic_all\(\);\n\t\}\n\n\t\/\* The stop or the wait/\t\tpanic_halt_here();\n\t}\n\n\t\/* The stop or the wait/'
# M7: a nested entry at the stop stage goes on instead of resetting.
mutate M7 's/case KERN_PANIC_STAGE_STOP:\n\tcase KERN_PANIC_STAGE_WAIT:/case KERN_PANIC_STAGE_WAIT:/'
# M8: the stage goes back to REPORT before the wait.
mutate M8 's/(\tpanic_stage = KERN_PANIC_STAGE_WAIT;\n)/$1\tpanic_stage = KERN_PANIC_STAGE_REPORT;\n/'
# M9: a fault test that does not fault panics with the test's own text.
mutate M9 's/panic\.test=fault: the load did not fault/test panic requested by panic.test=/'
# M10: a missing counter is not said at start up.
mutate M10 's/else if \(!panic_counter_runs\(\)\)/else if (0)/'
# M11: a reboot policy does not look for the counter.
mutate M11 's/return panic_counter_runs\(\);\n\}/return 1;\n}/'
# M12: the countdown is not printed.
mutate M12 's/\t\t\tif \(left != shown\) \{/\t\t\tif (0) {/'
# M13: a CPU that parks is not marked.
mutate M13 's/\(void\)panic_bit_set\(panic_parked_bits, hal_cpu_current\(\)\);\n\thal_cpu_park/hal_cpu_park/'
# M14: the owner parks on a stop request.
mutate M14 's/if \(atomic_raw_load_acquire\(&panic_owner\) == \(unsigned\)hal_cpu_current\(\) \+ 1U\)\n\t\treturn;/;/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
