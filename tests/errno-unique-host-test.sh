#!/bin/sh
# Checks the error numbers of <uapi/errno.h> and the EHOSTDOWN name.
#
#   sh tests/errno-unique-host-test.sh [WORKDIR]
#
# Environment: ERRNO_TEST_ROOT (a tree whose include/ is checked, default:
# this tree), STRING_C (the C library string.c given to the strerror test,
# default: ERRNO_TEST_ROOT/src/libc/string.c) and STRERROR_TEST (the strerror
# test script, default: plan/ws001/tests/strerror-host-test.py of this tree;
# the plan repository is a repository of its own, so a tree without the plan/
# link must name the script).  Checks that no two
# numeric error names share a value except the documented aliases, that
# EHOSTDOWN is 82, that a program including <errno.h> can use EHOSTDOWN, and
# that strerror describes every number.  Prints `PASS:` or `FAIL:` for each
# case and exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")/.." && pwd)
ROOT=${ERRNO_TEST_ROOT:-$HERE}
WORK=${1:-$HERE/build/tmp/errno-unique}
STRING_C=${STRING_C:-$ROOT/src/libc/string.c}
ERRNO_H=$ROOT/include/uapi/errno.h
bad=0
mkdir -p "$WORK"

# Reports one case.
report() {
	if [ "$2" -eq 0 ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		bad=1
	fi
}

# Every `#define E<NAME> <number>` line, as `number name`, sorted by number.
sed -n 's/^#define \(E[A-Z0-9]*\) \([0-9][0-9]*\)[[:space:]]*$/\2 \1/p' "$ERRNO_H" | sort -n >"$WORK/numbers.txt"

# A number carried by two names is an error: every alias of the header is
# written as another name (ENOTSUP, EWOULDBLOCK), not as a second number.
duplicates=$(awk '{ count[$1]++; names[$1] = names[$1] " " $2 } END { for (n in count) if (count[n] > 1) print n ":" names[n] }' "$WORK/numbers.txt")
if [ -z "$duplicates" ]; then
	report "no two error names share a number" 0
else
	echo "$duplicates"
	report "no two error names share a number" 1
fi

# EHOSTDOWN must be there and be 82.
if [ "$(grep -c ' EHOSTDOWN$' "$WORK/numbers.txt")" -eq 1 ] && grep -q '^82 EHOSTDOWN$' "$WORK/numbers.txt"; then
	report "EHOSTDOWN is 82" 0
else
	report "EHOSTDOWN is 82" 1
fi

# A program that includes <errno.h> sees the name.
cat >"$WORK/use.c" <<'EOC'
#include <errno.h>

int x = EHOSTDOWN;
EOC
if cc -std=gnu11 -fsyntax-only -Werror -nostdinc \
    -isystem "$ROOT/include/libc" -I"$ROOT/include" \
    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    "$WORK/use.c" >"$WORK/use.log" 2>&1; then
	report "<errno.h> declares EHOSTDOWN" 0
else
	report "<errno.h> declares EHOSTDOWN" 1
fi

# strerror describes every number of the header.
STRERROR_TEST=${STRERROR_TEST:-$HERE/plan/ws001/tests/strerror-host-test.py}
if [ ! -f "$STRERROR_TEST" ]; then
	echo "strerror test not found: $STRERROR_TEST (set STRERROR_TEST)"
	report "strerror describes every error number" 1
else
	if ZEDBSD_ROOT="$ROOT" TMPDIR="$WORK" /usr/bin/python3 "$STRERROR_TEST" "$STRING_C" >"$WORK/strerror.log" 2>&1; then
		report "strerror describes every error number" 0
	else
		tail -5 "$WORK/strerror.log"
		report "strerror describes every error number" 1
	fi
fi

exit $bad
