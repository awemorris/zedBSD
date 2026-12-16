#!/bin/sh
# Mutation check of tests/slow-report-host-test.c.
#
#   sh tests/slow-report-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/kern/slow-report.h;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/slow-report-mut}
SRC=include/kern/slow-report.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/include/kern" "$WORK/$id/tests"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/slow-report-host-test.c" "$WORK/$id/tests/slow-report-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id/include" \
	    "$WORK/$id/tests/slow-report-host-test.c" -o "$WORK/$id/test" \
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

# M1: the threshold needs one more than its value.
mutate M1 's/elapsed >= threshold/elapsed > threshold/'
# M2: the interval is judged as passed one unit early.
mutate M2 's/now_ms - gate->last_ms < interval_ms/now_ms - gate->last_ms + 1 < interval_ms/'
# M3: the interval is judged as passed only after one more unit.
mutate M3 's/now_ms - gate->last_ms < interval_ms/now_ms - gate->last_ms <= interval_ms/'
# M4: an admitted report is not recorded.
mutate M4 's/\tgate->last_ms = now_ms;\n\treturn 1;\n\}\n\n#endif/\treturn 1;\n}\n\n#endif/'
# M5: the first report of an unstarted gate is held back.
mutate M5 's/if \(!gate->armed\) \{\n\t\tgate->last_ms = now_ms;\n\t\tgate->armed = 1;\n\t\treturn 1;/if (!gate->armed) {\n\t\tgate->last_ms = now_ms;\n\t\tgate->armed = 1;\n\t\treturn 0;/'
# M6: a time that went backwards is admitted.
mutate M6 's/\tif \(now_ms < gate->last_ms\)\n\t\treturn 0;\n//'
# M7: the elapsed time ignores the start.
mutate M7 's/distance = now - start;/distance = now;/'
# M8: the fraction of a second is dropped.
mutate M8 's/rest = distance % frequency;/rest = 0;/'
# M9: a backwards reading wraps instead of giving no time.
mutate M9 's/ \|\| now < start\)/)/'
# M10: the whole seconds do not saturate.
mutate M10 's/if \(whole > UINT64_MAX \/ per_second\)\n\t\treturn UINT64_MAX;//'
# M11: the unit is mixed up (microseconds taken for milliseconds).
mutate M11 's/rest = rest \* per_second \/ frequency;/rest = rest * 1000ULL \/ frequency;/'
# M12: a started gate admits at once.
mutate M12 's/gate->last_ms = now_ms;\n\tgate->armed = 1;\n\}/gate->last_ms = 0;\n\tgate->armed = 1;\n}/'
# M13: a backwards tick reading wraps around.
mutate M13 's/if \(now < start\)\n\t\treturn 0;\n\treturn now - start;/return now - start;/'
# M14: the tick length ignores the start.
mutate M14 's/return now - start;/return now;/'

echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ]
