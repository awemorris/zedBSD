#!/bin/sh
# Mutation check of tests/fpe-code-host-test.c.
#
#   sh tests/fpe-code-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/fpe-code.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived or did not apply or did not
# build.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fpe-code-mut}
SRC=src/kern/fpe-code.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/kern"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -DKERN_UAPI_NATIVE -I"$ROOT/include" \
	    "$ROOT/tests/fpe-code-host-test.c" "$WORK/$id/$SRC" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: [a-z0-9]' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: an x86 zero divide is reported before an invalid operation.
mutate M1 's/(\tif \(\(unmasked & FPE_X86_IE\) != 0\)\n\t\treturn FPE_FLTINV;\n)(\tif \(\(unmasked & FPE_X86_ZE\) != 0\)\n\t\treturn FPE_FLTDIV;\n)/$2$1/'
# M2: the x87 masks are not applied.
mutate M2 's/unmasked = flags & ~masks & FPE_X86_FLAGS;\n\n\t\treturn fpe_code_x86_flags\(unmasked\);\n\t\}\n\n\t\/\* Finds the SIMD/unmasked = flags & FPE_X86_FLAGS;\n\n\t\treturn fpe_code_x86_flags(unmasked);\n\t}\n\n\t\/* Finds the SIMD/'
# M3: the MXCSR masks are taken from the wrong bit.
mutate M3 's/#define FPE_X86_MXCSR_MASK_SHIFT\t7/#define FPE_X86_MXCSR_MASK_SHIFT\t8/'
# M4: the M68K floating-point divide by zero is an invalid operation.
mutate M4 's/(case FPE_M68K_FP_DZ:\n\t\treturn )FPE_FLTDIV;/$1FPE_FLTINV;/'
# M5: the MIPS Cause field is read from the wrong bit.
mutate M5 's/#define FPE_MIPS_CAUSE_SHIFT\t12/#define FPE_MIPS_CAUSE_SHIFT\t2/'
# M6: the x86 overflow trap is an integer divide.
mutate M6 's/(if \(vector == FPE_X86_OVERFLOW\)\n\t\treturn )FPE_INTOVF;/$1FPE_INTDIV;/'
# M7: an x86 denormal operand is reported as an inexact result.
mutate M7 's/(if \(\(unmasked & FPE_X86_DE\) != 0\)\n\t\treturn )FPE_FLTUND;/$1FPE_FLTRES;/'
# M8: the ARMv7 denormal flag is ignored.
mutate M8 's/\tif \(\(flags & FPE_ARMV7_IDF\) != 0\)\n\t\treturn FPE_FLTUND;\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
