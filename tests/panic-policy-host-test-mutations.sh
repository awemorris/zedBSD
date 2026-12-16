#!/bin/sh
# Mutation check of tests/panic-policy-host-test.c.
#
#   sh tests/panic-policy-host-test-mutations.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/panic-policy-mut.XXXXXX")}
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
	cp "$ROOT/tests/panic-policy-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/panic.c"
	if cmp -s "$ROOT/src/kern/panic.c" "$WORK/$id/src/kern/panic.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! clang -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -ffunction-sections -fdata-sections \
	    "$WORK/$id/tests/panic-policy-host-test.c" -Wl,--gc-sections \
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

# M1: a wait of exactly the maximum is clamped.
mutate M1 's/number > KERN_PANIC_WAIT_MAX_SECONDS\)/number >= KERN_PANIC_WAIT_MAX_SECONDS)/'
# M2: seven digits are taken as a number.
mutate M2 's/#define PANIC_DIGITS_MAX 6U/#define PANIC_DIGITS_MAX 7U/'
# M3: a tab does not separate tokens.
mutate M3 's/byte == \x27 \x27 \|\| byte == \x27\\t\x27 \|\|/byte == \x27 \x27 ||/'
# M4: the name of a token is not compared, only its length and the equals sign.
mutate M4 's/\t\tif \(token\[index\] != name\[index\]\)\n\t\t\treturn 0;\n//'
# M5: a second panic.action= is taken as the first.
mutate M5 's/if \(counts\[KERN_PANIC_PARAMETER_ACTION\] > 1U\) \{/if (0) {/'
# M6: the wait's product does not saturate.
mutate M6 's/if \(seconds != 0U && frequency_hz > UINT64_MAX \/ seconds\)/if (0)/'
# M7: the countdown rounds down.
mutate M7 's/return seconds - \(uint32_t\)whole;/return seconds - (uint32_t)whole - 1U;/'
# M8: a nested entry at the stop stage goes on quietly instead of resetting.
mutate M8 's/case KERN_PANIC_STAGE_STOP:\n\tcase KERN_PANIC_STAGE_WAIT:\n\t\treturn KERN_PANIC_REENTRY_RESET;/case KERN_PANIC_STAGE_WAIT:\n\t\treturn KERN_PANIC_REENTRY_RESET;\n\n\tcase KERN_PANIC_STAGE_STOP:\n\t\treturn KERN_PANIC_REENTRY_CONTINUE_QUIET;/'
# M9: the depth limit is reached one entry early.
mutate M9 's/depth > KERN_PANIC_REENTRY_MAX\)/depth >= KERN_PANIC_REENTRY_MAX)/'
# M10: fatal is taken for fault after the comma.
mutate M10 's/"fatal"\)\) \{\n\t\t\*kind = KERN_PANIC_TEST_FATAL;/"fatal")) {\n\t\t*kind = KERN_PANIC_TEST_FAULT;/'
# M11: a test delay of 0 is taken.
mutate M11 's/\} else if \(number == 0U \|\|\n\t\t\t   number > KERN_PANIC_TEST_MAX_SECONDS\) \{/} else if (number > KERN_PANIC_TEST_MAX_SECONDS) {/'
# M12: a test delay of exactly the maximum is refused.
mutate M12 's/number > KERN_PANIC_TEST_MAX_SECONDS\) \{/number >= KERN_PANIC_TEST_MAX_SECONDS) {/'
# M13: without a counter the wait is not over.
mutate M13 's/if \(frequency_hz == 0U\)\n\t\treturn 1;/if (frequency_hz == 0U)\n\t\treturn 0;/'
# M14: a wait is over only past its end.
mutate M14 's/if \(elapsed >= needed\)/if (elapsed > needed)/'
# M15: the countdown does not ask whether the wait is over.
mutate M15 's/if \(kern_panic_wait_over\(start, now, frequency_hz, seconds\)\)\n\t\treturn 0U;//'
# M16: a parameter is never counted.
mutate M16 's/\t\t\tif \(counts\[index\] < 2U\)\n\t\t\t\tcounts\[index\]\+\+;//'
# M17: a wait that is clamped is not reported.
mutate M17 's/\n\t\t\tresult \|= KERN_PANIC_POLICY_CLAMPED_WAIT;//'
# M18: a wait that is not digits is not reported.
mutate M18 's/(\(!panic_digits_value\(value, value_length, &number\)\) \{\n\t\t\t)result \|= KERN_PANIC_POLICY_BAD_WAIT;/$1result |= 0U;/'
# M19: a terminator does not end a line.
mutate M19 's/if \(at >= capacity \|\| line\[at\] == \x27\\0\x27\)/if (at >= capacity)/; s/while \(at < capacity && line\[at\] != \x27\\0\x27 &&/while (at < capacity \&\&/'
# M20: a token may run past the capacity.
mutate M20 's/while \(at < capacity && line\[at\] != \x27\\0\x27 &&/while (line[at] != \x27\\0\x27 \&\&/'
# M21: a text is equal to a longer literal.
mutate M21 's/\tif \(literal\[length\] != \x27\\0\x27\)\n\t\treturn 0;\n//'
# M22: the default wait is 0.
mutate M22 's/policy->wait_seconds = KERN_PANIC_WAIT_DEFAULT_SECONDS;/policy->wait_seconds = 0U;/'
# M23: the default action is to halt.
mutate M23 's/policy->action = KERN_PANIC_ACTION_REBOOT;\n\tpolicy->wait_seconds/policy->action = KERN_PANIC_ACTION_HALT;\n\tpolicy->wait_seconds/'
# M24: a missing line is read.
mutate M24 's/\tif \(line == NULL\)\n\t\treturn 0U;\n//'
# M25: a test without a comma is a fault test.
mutate M25 's/(if \(digits == length\) \{\n\t\t\*kind = )KERN_PANIC_TEST_FATAL;/$1KERN_PANIC_TEST_FAULT;/'
# M26: a token as long as the name is looked at past its end.
mutate M26 's/if \(token_length <= name_length\)/if (token_length < name_length)/'
# M27: panic.test= is not read.
mutate M27 's/if \(counts\[KERN_PANIC_PARAMETER_TEST\] != 0U\) \{/if (0) {/'
# M28: halt is read as reboot.
mutate M28 's/policy->action = KERN_PANIC_ACTION_HALT;\n\t\t\} else \{/policy->action = KERN_PANIC_ACTION_REBOOT;\n\t\t} else {/'
# M29: the form of a wait value is not checked.
mutate M29 's/return panic_digits_value\(value, length, &number\);/return 1;/'
# M30: the form of a test value is not checked.
mutate M30 's/return panic_test_split\(value, length, &number, &kind\);/return 1;/'
# M31: hal is taken for fatal after the comma.
mutate M31 's/("hal"\)\) \{\n\t\t\*kind = )KERN_PANIC_TEST_HAL;/$1KERN_PANIC_TEST_FATAL;/'
# M32: hal is looked for one byte short of its length.
mutate M32 's/(length - digits - )1U,\n(\t\t\t      "hal"\))/${1}2U,\n$2/'
# M33: ha is taken for hal.
mutate M33 's/"hal"\)\) \{/"ha")) {/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
