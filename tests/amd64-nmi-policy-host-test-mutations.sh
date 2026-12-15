#!/bin/sh
# Mutation check of tests/amd64-nmi-policy-host-test.c.
#
#   sh tests/amd64-nmi-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/nmi-policy.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-nmi-policy-mut}
SRC=src/hal/x86_64/nmi-policy.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	rm -rf "${WORK:?}/$id"
	mkdir -p "$WORK/$id/src/hal/x86_64" "$WORK/$id/tests"
	cp "$ROOT/src/hal/x86_64/nmi-policy.h" "$WORK/$id/src/hal/x86_64/nmi-policy.h"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/amd64-nmi-policy-host-test.c" "$WORK/$id/tests/amd64-nmi-policy-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$WORK/$id/tests/amd64-nmi-policy-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: a stop request is recorded instead of parking.
mutate M1 's/if \(stop_requested != 0\)\n\t\treturn AMD64_NMI_ACTION_PARK;/if (stop_requested != 0)\n\t\treturn AMD64_NMI_ACTION_RECORD;/'
# M2: the system error latch is not fatal.
mutate M2 's/if \(\(reason & AMD64_NMI_REASON_SERR\) != 0U\)\n\t\treturn AMD64_NMI_ACTION_FATAL;//'
# M3: the I/O channel check latch is not fatal.
mutate M3 's/if \(\(reason & AMD64_NMI_REASON_IOCHK\) != 0U\)\n\t\treturn AMD64_NMI_ACTION_FATAL;//'
# M4: a pending record is overwritten (the slot is claimed whatever its state).
mutate M4 's/if \(!claimed\)\n\t\treturn;/claimed = 1;/'
# M5: the NMI is not counted.
mutate M5 's/__atomic_store_n\(&slot->count, seen \+ 1U, __ATOMIC_RELAXED\);//'
# M6: the clear bits are left set in the closing write.
mutate M6 's/out\[used\] = keep;\n\t\tused\+\+;\n\t\}\n\n\t\/\* Pulses the I\/O/out[used] = (uint8_t)(keep | AMD64_NMI_PORT_SERR_CLEAR);\n\t\tused++;\n\t}\n\n\t\/* Pulses the I\/O/'
# M7: the PIT gate and speaker bits are dropped.
mutate M7 's/keep = \(uint8_t\)\(reason & AMD64_NMI_PORT_KEEP\);/keep = 0;/'
# M8: the I/O channel check clear bit is the system error one.
mutate M8 's/keep \| AMD64_NMI_PORT_IOCHK_CLEAR/keep | AMD64_NMI_PORT_SERR_CLEAR/'
# M9: a slot that is still being written can be taken.
mutate M9 's/if \(state != AMD64_NMI_SLOT_FULL\)\n\t\treturn 0;/if (state == AMD64_NMI_SLOT_EMPTY)\n\t\treturn 0;/'
# M10: the slot is not emptied by a take.
mutate M10 's/__atomic_store_n\(&slot->state, AMD64_NMI_SLOT_EMPTY, __ATOMIC_RELEASE\);//'
# M11: the count wraps instead of stopping at the maximum.
mutate M11 's/if \(seen != 0xffffffffU\)\n\t\t//'
# M12: the report limit is off by one at the start.
mutate M12 's/report_number <= AMD64_NMI_REPORT_FIRST/report_number < AMD64_NMI_REPORT_FIRST/'
# M13: every report after the first ones is printed.
mutate M13 's/if \(\(report_number % AMD64_NMI_REPORT_EVERY\) == 0U\)\n\t\treturn 1;/return 1;/'
# M14: the record is not copied out by a take.
mutate M14 's/\*record = slot->record;\n//'
# M15: a latch with other bits set records instead of stopping (exact compare).
mutate M15 's/\(reason & AMD64_NMI_REASON_SERR\) != 0U/reason == AMD64_NMI_REASON_SERR/'

# M16: the request of nobody is not short-circuited.
mutate M16 's/if \(requested == 0U\)\n\t\treturn 0;\n\n//'
# M17: the +1 is dropped from the asker's comparison.
mutate M17 's/requested == self \+ 1U/requested == self/'
# M18: the +1 becomes -1.
mutate M18 's/requested == self \+ 1U/requested == self - 1U/'
# M19: a CPU that cannot be named is not special.
mutate M19 's/if \(self >= AMD64_NMI_CPU_UNKNOWN\)\n\t\treturn 1;\n\n//'
# M20: a CPU that cannot be named is never asked to stop.
mutate M20 's/if \(self >= AMD64_NMI_CPU_UNKNOWN\)\n\t\treturn 1;/if (self >= AMD64_NMI_CPU_UNKNOWN)\n\t\treturn 0;/'
# M21: the asker comparison is inverted.
mutate M21 's/requested == self \+ 1U/requested != self + 1U/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
