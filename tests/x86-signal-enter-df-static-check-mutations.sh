#!/bin/sh
# Mutation check of tests/x86-signal-enter-df-static-check.sh.
#
#   sh tests/x86-signal-enter-df-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the x86 task sources; the
# static check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and
# a last line with the count; exits 1 if any mutation survived or did not
# apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/x86-signal-df-mut}
I386=src/hal/i386/task.c
X64=src/hal/x86_64/task.c
mkdir -p "$WORK"
survived=0
n=0

if ! sh "$ROOT/tests/x86-signal-enter-df-static-check.sh" "$ROOT" >"$WORK/base.log" 2>&1; then
	echo "base: the check fails on the unmodified sources"
	exit 1
fi

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	rm -rf "${WORK:?}/$id"
	for f in $I386 $X64 src/hal/i386/defs.h; do
		mkdir -p "$WORK/$id/$(dirname "$f")"
		cp "$ROOT/$f" "$WORK/$id/$f"
	done
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/x86-signal-enter-df-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: i386 does not clear DF for the handler.
mutate M1 $I386 's/\tframe->eflags &= ~\(uint32_t\)EFLAGS_DF;\n//'
# M2: x86_64 does not clear DF for the handler.
mutate M2 $X64 's/\tframe->rflags &= ~AMD64_RFLAGS_DIRECTION;\n//'
# M3: i386 clears DF in the saved frame too (the return would lose DF).
mutate M3 $I386 's/(\tframe->eflags &= ~\(uint32_t\)EFLAGS_DF;)/$1\n\trunning_task->signal_frame[depth].eflags &= ~(uint32_t)EFLAGS_DF;/'
# M4: x86_64 clears DF before the frame is saved.
mutate M4 $X64 's/\tframe->rflags &= ~AMD64_RFLAGS_DIRECTION;\n//; s/(\tdepth = current_task->signal_depth;\n)/$1\tframe->rflags &= ~AMD64_RFLAGS_DIRECTION;\n/'
# M5: i386 clears the wrong flag (IF).
mutate M5 $I386 's/&= ~\(uint32_t\)EFLAGS_DF;/\&= ~(uint32_t)EFLAGS_IF;/'
# M6: x86_64 DF constant is wrong.
mutate M6 $X64 's/AMD64_RFLAGS_DIRECTION\t\t0x0000000000000400ULL/AMD64_RFLAGS_DIRECTION\t\t0x0000000000000200ULL/'
# M7: x86_64 replaces the flags instead of masking them.
mutate M7 $X64 's/frame->rflags &= ~AMD64_RFLAGS_DIRECTION;/frame->rflags = 0x202ULL;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
