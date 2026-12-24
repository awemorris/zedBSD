#!/bin/sh
# Mutation check of tests/resource-stack-host-test.c (BUG-816).
#
#   sh tests/resource-stack-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/resource.c or
# include/kern/exec-stack.h; the test must FAIL for it.  Prints `Mn: KILLED`
# or `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/resource-stack-mut}
mkdir -p "$WORK"
RES=$(clang -print-resource-dir)/include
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
	cp "$ROOT/src/kern/proc/resource.c" "$WORK/$id/resource.c"
	if [ "$which" = h ]; then
		target="$WORK/$id/kern/exec-stack.h"
		original="$ROOT/include/kern/exec-stack.h"
	else
		target="$WORK/$id/resource.c"
		original="$ROOT/src/kern/proc/resource.c"
	fi
	perl -0pi -e "$expr" "$target"
	if cmp -s "$original" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	sed "s|\"../src/kern/proc/resource.c\"|\"$WORK/$id/resource.c\"|" "$ROOT/tests/resource-stack-host-test.c" > "$WORK/$id/test.c"
	if ! clang -std=gnu11 -O1 -Wall -Wextra -ffreestanding -nostdinc -isystem "$RES" \
	    -DKERN_UAPI_NATIVE -I"$WORK/$id" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    "$WORK/$id/test.c" -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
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
# M2: the cap of the hard limit goes back to 1 MiB (setrlimit of 8 MiB is EINVAL).
mutate M2 c 's/(case RLIMIT_STACK:\n\t\tcap = )RLIM_INFINITY;/${1}1048576U;/'
# M3: the default hard limit goes back to 1 MiB.
mutate M3 c 's/(RLIMIT_STACK\]\.maximum = )RLIM_INFINITY;/${1}1048576U;/'
# M4: a new address space is not given the soft limit.
mutate M4 c 's/\t\terror = vmspace_set_stack_limit\(vm, stack\.current\);\n//'
# M5: a changed soft limit is not pushed to the address space.
mutate M5 c 's/\t\terror = vmspace_set_stack_limit\(process->vmspace, requested->current\);\n//'
# M6: the error of the stack charge is dropped (setrlimit reports success).
mutate M6 c 's/error = vmspace_set_stack_limit\(process->vmspace, requested->current\);/(void)vmspace_set_stack_limit(process->vmspace, requested->current);/'
# M7: a new address space ignores a failed stack charge.
mutate M7 c 's/error = vmspace_set_stack_limit\(vm, stack\.current\);/(void)vmspace_set_stack_limit(vm, stack.current);/'

# R1: a changed locked-memory limit is not pushed to the address space.
mutate R1 c 's/error = vmspace_set_lock_limit\(process->vmspace, requested->current\);/error = 0;/'
# R2: a new address space is not given the locked-memory limit.
mutate R2 c 's/error = vmspace_set_lock_limit\(vm, memlock\.current\);/error = 0;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
