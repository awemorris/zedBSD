#!/bin/sh
# Builds and runs tests/boot-panic-parameters-host-test.c, then checks the
# test with mutations of src/kern/boot.c and include/kern/boot-parameters.def.
#
#   sh tests/boot-panic-parameters-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.  CC (default clang) builds the test.
#
# The test and each mutation print PASS or FAIL / `Mn: KILLED` or
# `Mn: SURVIVED`; the script exits 1 if the test fails or a mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-panic-parameters.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -I$ROOT/include -I$ROOT/src -I$ROOT -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L -include time.h"

# build BOOT_C PANIC_C TEST_C DIRECTORY: compiles the three files and links them.
build() {
	for f in "$1" "$2" "$3"; do
		$CC $FLAGS -c "$f" -o "$4/$(basename "$f" .c).o" || return 1
	done
	$CC -fsanitize=address,undefined -Wl,--gc-sections \
	    "$4/boot.o" "$4/panic.o" "$4/boot-panic-parameters-host-test.o" \
	    -o "$4/test"
}

mkdir "$WORK/base" || exit 1
if ! build "$ROOT/src/kern/boot.c" "$ROOT/src/kern/panic.c" \
    "$ROOT/tests/boot-panic-parameters-host-test.c" "$WORK/base" \
    >"$WORK/base/build.log" 2>&1; then
	echo "BUILD FAILED"
	cat "$WORK/base/build.log"
	exit 1
fi
if ! timeout 60 "$WORK/base/test"; then
	echo "test FAILED"
	exit 1
fi

survived=0

# run_mutation ID BOOT_C: builds the test with the mutated files and runs it.
run_mutation() {
	if ! build "$2" "$ROOT/src/kern/panic.c" \
	    "$ROOT/tests/boot-panic-parameters-host-test.c" "$WORK/$1" \
	    >"$WORK/$1/build.log" 2>&1; then
		echo "$1: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$1/test" >"$WORK/$1/run.log" 2>&1; then
		echo "$1: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$1: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$1/run.log"))"
	fi
}

# mutate ID PERL-EXPRESSION: applies the expression to a copy of boot.c and runs the test.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	cp "$ROOT/src/kern/boot.c" "$WORK/$id/boot.c"
	perl -0pi -e "$expr" "$WORK/$id/boot.c"
	if cmp -s "$ROOT/src/kern/boot.c" "$WORK/$id/boot.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run_mutation "$id" "$WORK/$id/boot.c"
}

# mutate_table ID PERL-EXPRESSION: applies the expression to a copy of the
# parameter table and runs the test with boot.c built against that copy.
mutate_table() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id" || ! mkdir -p "$WORK/$id/include/kern"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	cp "$ROOT/include/kern/boot.h" "$ROOT/include/kern/boot-parameters.def" \
	    "$WORK/$id/include/kern/"
	perl -0pi -e "$expr" "$WORK/$id/include/kern/boot-parameters.def"
	if cmp -s "$ROOT/include/kern/boot-parameters.def" \
	    "$WORK/$id/include/kern/boot-parameters.def"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi

	# The copies come first on the include path, so they are the ones read.
	saved_flags=$FLAGS
	FLAGS="-I$WORK/$id/include $FLAGS"
	run_mutation "$id" "$ROOT/src/kern/boot.c"
	FLAGS=$saved_flags
}

# M1: the value of a panic parameter is not checked.
mutate M1 's/if \(!kern_panic_value_check\(panic_parameter,/if (0 \&\& !kern_panic_value_check(panic_parameter,/'
# M2: panic.action= is checked as panic.wait=.
mutate M2 's/panic_parameter = KERN_PANIC_PARAMETER_ACTION;/panic_parameter = KERN_PANIC_PARAMETER_WAIT;/'
# M3: panic.wait= is checked as panic.test=.
mutate M3 's/panic_parameter = KERN_PANIC_PARAMETER_WAIT;/panic_parameter = KERN_PANIC_PARAMETER_TEST;/'
# M4: panic.test= is checked as panic.action=.
mutate M4 's/else\n\t\t\t\tpanic_parameter = KERN_PANIC_PARAMETER_TEST;/else\n\t\t\t\tpanic_parameter = KERN_PANIC_PARAMETER_ACTION;/'
# M5: panic.test= is not checked.
mutate M5 's/\|\|\n\t\t    key == KERN_BOOT_PARAMETER_PANIC_TEST\) \{\n\t\t\tif \(key == KERN_BOOT_PARAMETER_PANIC_ACTION\)/) {\n\t\t\tif (key == KERN_BOOT_PARAMETER_PANIC_ACTION)/'
# M6: the name panic.action is not known.
mutate_table M6 's/KERN_BOOT_PARAMETER\(PANIC_ACTION, "panic.action"\)/KERN_BOOT_PARAMETER(PANIC_ACTION, "panic.actions")/'
# M7: the name panic.wait is not known.
mutate_table M7 's/KERN_BOOT_PARAMETER\(PANIC_WAIT, "panic.wait"\)/KERN_BOOT_PARAMETER(PANIC_WAIT, "panic.waits")/'
# M8: the name panic.test is not known.
mutate_table M8 's/KERN_BOOT_PARAMETER\(PANIC_TEST, "panic.test"\)/KERN_BOOT_PARAMETER(PANIC_TEST, "panic.tests")/'
# M9: a bad value is reported as EEXIST.
mutate M9 's/(kern_panic_value_check\(panic_parameter[^\n]*\n\t\t\t\terror = parse_error\(parameters, )EINVAL/$1EEXIST/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
