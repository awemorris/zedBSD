#!/bin/sh
# Mutation check of tests/amd64-user-return-host-test.c.
#
#   sh tests/amd64-user-return-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/user-return.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-user-return-mut}
SRC=src/hal/x86_64/user-return.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/hal/x86_64" "$WORK/$id/tests"
	for f in int.h defs.h user-return.h; do
		cp "$ROOT/src/hal/x86_64/$f" "$WORK/$id/src/hal/x86_64/$f"
	done
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/amd64-user-return-host-test.c" "$WORK/$id/tests/amd64-user-return-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fno-strict-aliasing -I"$ROOT/include" \
	    "$WORK/$id/tests/amd64-user-return-host-test.c" -o "$WORK/$id/test" \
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

# The unmutated copy must pass; otherwise a KILLED below says nothing.
mkdir -p "$WORK/base/src/hal/x86_64" "$WORK/base/tests"
for f in int.h defs.h user-return.h user-return.c; do
	cp "$ROOT/src/hal/x86_64/$f" "$WORK/base/src/hal/x86_64/$f"
done
cp "$ROOT/tests/amd64-user-return-host-test.c" "$WORK/base/tests/amd64-user-return-host-test.c"
if ! cc -std=gnu11 -O1 -Wall -Wextra -fno-strict-aliasing -I"$ROOT/include" \
    "$WORK/base/tests/amd64-user-return-host-test.c" -o "$WORK/base/test" >"$WORK/base/build.log" 2>&1 ||
    ! timeout 60 "$WORK/base/test" >"$WORK/base/run.log" 2>&1; then
	echo "base: the test fails on the unmutated source"
	exit 1
fi
echo "base: PASS"

# M1: the address of the faulting instruction is not checked.
mutate M1 's/\tif \(frame->rip != iretq\)\n\t\treturn 0;\n//'
# M2: the vector is not checked.
mutate M2 's/\tif \(frame->vector != AMD64_INT_VECTOR_GP\)\n\t\treturn 0;\n//'
# M3: the error code is not checked.
mutate M3 's/\tif \(frame->error_code != 0\)\n\t\treturn 0;\n//'
# M4: the user code segment is not checked.
mutate M4 's/\tif \(words\[AMD64_IRET_WORD_CS\] != \(SEG_USER_CODE \| 3U\)\)\n\t\treturn 0;\n//'
# M5: the user stack segment is not checked.
mutate M5 's/\tif \(words\[AMD64_IRET_WORD_SS\] != \(SEG_USER_DATA \| 3U\)\)\n\t\treturn 0;\n//'
# M6: a canonical return address converts instead of a non-canonical one.
mutate M6 's/\tif \(canonical\)\n/\tif (!canonical)\n/'
# M7: the canonical form is 49 bits.
mutate M7 's/\(value << 16\) >> 16/(value << 15) >> 15/'
# M8: a stack that was 8 bytes above the alignment is not accepted.
mutate M8 's/\tif \(frame->rsp == end \+ 8U\)\n\t\treturn \(const uint64_t \*\)\(uintptr_t\)frame->rsp;\n//'
# M9: a stack 16 bytes above the end is accepted too.
mutate M9 's/if \(frame->rsp == end \+ 8U\)/if (frame->rsp == end + 8U || frame->rsp == end + 16U)/'
# M10: the built frame does not name the general-protection vector.
mutate M10 's/\trebuilt->vector = AMD64_INT_VECTOR_GP;\n//'
# M11: the built frame lies 8 bytes too high.
mutate M11 's/(__builtin_offsetof\(struct amd64_interrupt_frame, rip\))\);/$1 - 8U);/'
# M12: the built frame keeps the kernel's code segment.
mutate M12 's/\trebuilt->cs = cs;\n//'
# M13: a fault taken in ring 3 converts too.
mutate M13 's/\tif \(frame->cs != SEG_KERNEL_CODE\)\n\t\treturn 0;\n//'
# M14: the user code segment is compared without its privilege level.
mutate M14 's/words\[AMD64_IRET_WORD_CS\] != \(SEG_USER_CODE \| 3U\)/(words[AMD64_IRET_WORD_CS] & ~3U) != SEG_USER_CODE/'
# M15: the top of the kernel stack is not checked.
mutate M15 's/\tif \(\(uintptr_t\)words \+ AMD64_IRET_FRAME_BYTES != stack_top\)\n\t\treturn 0;\n//'
# M16: the top is compared a word too high.
mutate M16 's/\(uintptr_t\)words \+ AMD64_IRET_FRAME_BYTES != stack_top/(uintptr_t)words + AMD64_IRET_FRAME_BYTES + 8U != stack_top/'
# M17: a rebuild without words goes on.
mutate M17 's/\tif \(words == NULL\)\n\t\treturn NULL;\n\n\t\/\* Reads/\n\t\/* Reads/'
# M18: the words move from the lowest up, over words not yet read.
mutate M18 's/for \(i = sizeof\(\*frame\) \/ sizeof\(uint64_t\); i > 0; i--\)\n\t\tto\[i - 1U\] = from\[i - 1U\];/for (i = 0; i < sizeof(*frame) \/ sizeof(uint64_t); i++)\n\t\tto[i] = from[i];/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
