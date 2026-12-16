#!/bin/sh
# Mutation check of tests/uart-output-lock-host-test.c.
#
#   sh tests/uart-output-lock-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/drivers/serial/uart-output-lock.h;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1
# if any mutation survived, did not apply, or did not build.  Nothing is
# removed: a new directory is made under build/tmp each run unless WORKDIR is
# given, and it must hold no result of an earlier run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uart-output-lock-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/drivers/serial" "$WORK/$id/tests"
	cp "$ROOT/src/drivers/serial/uart-output-lock.h" "$WORK/$id/src/drivers/serial/"
	cp "$ROOT/tests/uart-output-lock-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/drivers/serial/uart-output-lock.h"
	if cmp -s "$ROOT/src/drivers/serial/uart-output-lock.h" "$WORK/$id/src/drivers/serial/uart-output-lock.h"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! ${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra \
	    -I"$ROOT/include" -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/uart-output-lock-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 20 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL' "$WORK/$id/run.log" || echo timeout))"
	fi
}

# M1: the failure is remembered without a panic.
mutate M1 's/if \(kern_panic_started\(\) != 0\)\n\t\t__atomic_store_n/if (1)\n\t\t__atomic_store_n/'
# M2: a remembered failure is not looked at.
mutate M2 's/if \(__atomic_load_n\(fatal_lockless, __ATOMIC_RELAXED\) != 0U\)\n\t\treturn false;/;/'
# M3: the failure is remembered as soon as the line is taken or tried.
mutate M3 's/(\t\/\* Waits a bounded time for the line\. \*\/\n)/$1\tif (kern_panic_started() != 0)\n\t\t__atomic_store_n(fatal_lockless, 1U, __ATOMIC_RELAXED);\n/'
# M4: the wait has no limit.
mutate M4 's/spins < UART_OUTPUT_LOCK_SPINS; spins\+\+/spins < 0xffffffffU; spins++/'
# M5: the line is not given back.
mutate M5 's/if \(owned\)\n\t\t__atomic_store_n\(lock, 0U/if (!owned)\n\t\t__atomic_store_n(lock, 0U/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
