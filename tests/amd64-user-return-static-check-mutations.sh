#!/bin/sh
# Mutation check of tests/amd64-user-return-static-check.sh.
#
#   sh tests/amd64-user-return-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-user-return-static-mut}
mkdir -p "$WORK"
survived=0
n=0

FILES="src/hal/x86_64/int.c src/hal/x86_64/task.c"

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	for f in $FILES; do
		mkdir -p "$WORK/$id/$(dirname "$f")"
		cp "$ROOT/$f" "$WORK/$id/$f"
	done
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/amd64-user-return-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# The unmutated copy must pass; otherwise a KILLED below says nothing.
mkdir -p "$WORK/base/src/hal/x86_64"
for f in $FILES; do
	cp "$ROOT/$f" "$WORK/base/$f"
done
if ! sh "$ROOT/tests/amd64-user-return-static-check.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "base: the check fails on the unmutated sources"
	grep '^FAIL' "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

I=src/hal/x86_64/int.c
T=src/hal/x86_64/task.c
# M1: the conversion is asked about the SYSRETQ instead of the IRETQ.
mutate M1 $I 's/(amd64_user_return_convertible\(frame, \(uintptr_t\))amd64_user_return_iretq,/$1amd64_user_return_sysretq,/'
# M2: the report reads a frame before it tests for the SYSRET.
mutate M2 $I 's/(\tif \(frame->rip == \(uintptr_t\)amd64_user_return_sysretq\) \{)/\twords = amd64_user_return_iret_words(frame);\n$1/'
# M3: an exec does not check the stack.
mutate M3 $T 's/ \|\|\n\t    !amd64_user_address_valid\(user_stack_pointer\)\)/)/'
# M4: a task creation checks the stack a fork copies.
mutate M4 $T 's/(\t    !amd64_user_address_valid\(\(uint64_t\)\(uintptr_t\)start\))\)\n/$1 ||\n\t    !amd64_user_address_valid((uint64_t)(uintptr_t)user_stack_pointer))\n/'
# M5: the report stops the kernel before the conversion is tried.
mutate M5 $I 's/(\tconvertible = amd64_user_return_convertible)/\tpcat_cons_output_fatal();\n$1/'
# M6: a task creation checks the stack a fork copies, on a second line of the condition.
mutate M6 $T 's/(\t    !amd64_user_address_valid\(\(uint64_t\)\(uintptr_t\)start\))\)\n/$1 ||\n\t    !amd64_user_address_valid(\n\t\t(uint64_t)(uintptr_t)user_stack_pointer))\n/'
# M7: the conversion is given a top of stack that does not come from the per-processor area.
mutate M7 $I 's/amd64_percpu_current\(\)->syscall_rsp/(uint64_t)frame->rsp/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
