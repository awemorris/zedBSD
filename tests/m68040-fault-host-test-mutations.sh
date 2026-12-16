#!/bin/sh
# Mutation check of tests/m68040-fault-host-test.c.
#
#   sh tests/m68040-fault-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/m68k/m68040/fault.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/hal/m68k/m68040
WORK=${1:-$ROOT/build/tmp/m68040-fault-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of fault.c and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$SRC/fault.c" "$WORK/$id/fault.c"
	perl -0pi -e "$expr" "$WORK/$id/fault.c"
	if cmp -s "$SRC/fault.c" "$WORK/$id/fault.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -m32 -std=c11 -O1 -Wall -Wextra -DHAL_ARCH_M68K -DHAL_ARCH_M68040 \
	    -I"$ROOT/include" -I"$SRC" "$WORK/$id/fault.c" "$ROOT/tests/m68040-fault-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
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

# M1: the integer zero divide is not arithmetic again (the original Bug).
mutate M1 's/\tif \(vector == M68040_VECTOR_ZERO_DIVIDE\)\n\t\treturn HAL_TRAP_CAUSE_ARITHMETIC;\n//'
# M2: the floating-point vectors are not arithmetic.
mutate M2 's/\t\/\* A floating-point exception\. \*\/\n\tif \(vector >= M68040_VECTOR_FP_FIRST && vector <= M68040_VECTOR_FP_LAST\)\n\t\treturn HAL_TRAP_CAUSE_ARITHMETIC;\n//'
# M3: the last floating-point vector is left out of the cause.
mutate M3 's/(\/\* A floating-point exception\. \*\/\n\tif \(vector >= M68040_VECTOR_FP_FIRST && vector <= )M68040_VECTOR_FP_LAST/${1}M68040_VECTOR_FP_LAST - 1/'
# M4: CHK and TRAPcc are not arithmetic.
mutate M4 's/\tif \(vector == M68040_VECTOR_CHK\)\n\t\treturn HAL_TRAP_CAUSE_ARITHMETIC;\n\tif \(vector == M68040_VECTOR_TRAPCC\)\n\t\treturn HAL_TRAP_CAUSE_ARITHMETIC;\n//'
# M5: an unimplemented floating-point instruction does not leave state to save.
mutate M5 's/\tif \(vector == M68040_VECTOR_LINE_F && format == FRAME_FORMAT_FP_UNIMPLEMENTED\)\n\t\treturn true;\n//'
# M6: the flags byte is read at the wrong offset (and the frame's flags are never cleared).
mutate M6 's/frame\[M68040_FP_FRAME_E_OFFSET\] &=/frame[M68040_FP_FRAME_E_OFFSET - 4] &=/'
# M7: E1 is not cleared.
mutate M7 's/~\(M68040_FP_FRAME_E1 \| M68040_FP_FRAME_E3\)/~M68040_FP_FRAME_E3/'
# M8: an unimplemented-instruction frame is restored.
mutate M8 's/\tif \(frame\[1\] != M68040_FP_FRAME_BUSY\)\n\t\treturn false;\n//'
# M9: a null frame is restored.
mutate M9 's/\tif \(frame\[0\] == FP_FRAME_NULL\)\n\t\treturn false;\n//'
# M10: line F is not an illegal instruction.
mutate M10 's/\tif \(vector == M68040_VECTOR_LINE_F\)\n\t\treturn HAL_TRAP_CAUSE_ILLEGAL_INSN;\n//'
# M11: E3 is not cleared.
mutate M11 's/~\(M68040_FP_FRAME_E1 \| M68040_FP_FRAME_E3\)/~M68040_FP_FRAME_E1/'
# M12: a zero divide frame does not carry the instruction's address.
mutate M12 's/\tif \(vector == M68040_VECTOR_ZERO_DIVIDE\)\n\t\treturn true;\n//'
# M13: CHK and TRAPcc frames do not either.
mutate M13 's/\tif \(vector == M68040_VECTOR_CHK\)\n\t\treturn true;\n\tif \(vector == M68040_VECTOR_TRAPCC\)\n\t\treturn true;\n//'
# M14: the format is not looked at.
mutate M14 's/\tif \(format != M68040_FRAME_FORMAT_INSN\)\n\t\treturn false;\n//'
# M15: traps 1 to 14 are not illegal instructions.
mutate M15 's/\tif \(vector >= M68040_VECTOR_TRAP_1 && vector <= M68040_VECTOR_TRAP_14\)\n\t\treturn HAL_TRAP_CAUSE_ILLEGAL_INSN;\n//'
# M16: trap 15 is not a breakpoint.
mutate M16 's/\tif \(vector == M68040_VECTOR_TRAP_15\)\n\t\treturn HAL_TRAP_CAUSE_BREAKPOINT;\n//'
# M17: the last of traps 1 to 14 is left out.
mutate M17 's/(vector >= M68040_VECTOR_TRAP_1 && vector <= )M68040_VECTOR_TRAP_14/${1}M68040_VECTOR_TRAP_14 - 1/'
# M18: trap 0 is taken with traps 1 to 14.
mutate M18 's/(vector >= )M68040_VECTOR_TRAP_1( && vector <= M68040_VECTOR_TRAP_14)/${1}M68040_VECTOR_TRAP_0${2}/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
