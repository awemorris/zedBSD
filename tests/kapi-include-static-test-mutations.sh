#!/bin/sh
# Mutation check of tests/kapi-include-static-test.sh.
#
#   sh tests/kapi-include-static-test-mutations.sh [WORKDIR]
#
# Each mutation puts one wrong file in a copy of the directory shape of
# src/drivers or include/drivers/kapi; the static test, given that file, must
# FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived or did not apply.  The copies stay
# in WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/kapi-include-mut}
survived=0
n=0

# mutate ID FILE-IN-REPOSITORY SED-EXPRESSION [NEW-FILE]: copies the file to
# the same relative path under WORKDIR/ID, applies the expression and runs
# the test on the copy.  A new file starts from the kapi header of the same
# name as a template.
mutate() {
	id=$1
	src=$2
	expr=$3
	dest=${4:-$2}
	n=$((n + 1))
	mkdir -p "$WORK/$id/$(dirname -- "$dest")"
	sed "$expr" "$ROOT/$src" >"$WORK/$id/$dest"
	if cmp -s "$ROOT/$src" "$WORK/$id/$dest" && [ "$src" = "$dest" ]; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/kapi-include-static-test.sh" "$WORK/$id/$dest" \
	    >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: a driver includes a kernel header directly.
mutate M1 src/drivers/usb/usb-hub.c 's|<drivers/kapi/clock.h>|<kern/clock.h>|'
# M2: a driver includes a kernel header directly with quotes.
mutate M2 src/drivers/acpi/acpi-kern.c 's|"drivers/kapi/clock.h"|"kern/clock.h"|'
# M3: a kapi header includes another kernel header as well.
mutate M3 include/drivers/kapi/thread.h 's|#include <kern/thread.h>|#include <kern/thread.h>\n#include <kern/sched.h>|'
# M4: a kernel header that is not for drivers has a kapi header.
mutate M4 include/drivers/kapi/thread.h 's|kern/thread.h|kern/sched.h|' include/drivers/kapi/sched.h
# M5: a driver uses a name that cannot be hidden from drivers.
mutate M5 src/drivers/usb/usb-hub.c 's|#include <uapi/errno.h>|#include <uapi/errno.h>\nint rank = LOCK_RANK_SCHEDULER;|'

echo "$survived of $n mutations survived"
[ "$survived" -eq 0 ]
