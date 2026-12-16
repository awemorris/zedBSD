#!/bin/sh
# Mutation check of tests/x86-mce-policy-host-test.c.
#
#   sh tests/x86-mce-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86/mce-policy.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/x86-mce-policy-mut}
SRC=src/hal/x86/mce-policy.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/hal/x86" "$WORK/$id/tests"
	cp "$ROOT/src/hal/x86/mce-policy.h" "$WORK/$id/src/hal/x86/mce-policy.h"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/x86-mce-policy-host-test.c" "$WORK/$id/tests/x86-mce-policy-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$WORK/$id/tests/x86-mce-policy-host-test.c" -o "$WORK/$id/test" \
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

# M1: CR4.MCE is set whether the CPU has the exception or not.
mutate M1 's/if \(!x86_mce_cpuid_has_mce\(edx\)\)\n\t\treturn cr4;//'
# M2: CR4.MCE is not set.
mutate M2 's/return cr4 \| X86_CR4_MCE;/return cr4;/'
# M3: the bank count is not bounded.
mutate M3 's/if \(count > X86_MCE_BANK_LIMIT\)\n\t\tcount = X86_MCE_BANK_LIMIT;//'
# M4: the bank count takes the capability bits above the low byte.
mutate M4 's/\(uint32_t\)\(mcg_cap & X86_MCG_CAP_COUNT\)/(uint32_t)(mcg_cap & 0x1ffU)/'
# M5: a bank is three registers apart, not four.
mutate M5 's/#define MCE_BANK_STRIDE 4U/#define MCE_BANK_STRIDE 3U/'
# M6: the field is not added (every field reads STATUS of bank 0 plus the bank).
mutate M6 's/ \+ \(uint32_t\)field;/;/'
# M7: a status without VAL is an error.
mutate M7 's/if \(\(status & X86_MCI_STATUS_VAL\) != 0U\)\n\t\treturn 1;\n\treturn 0;\n\}\n\n\/\*\n \* Reports whether MCi_ADDR/return 1;\n}\n\n\/*\n * Reports whether MCi_ADDR/'
# M8: ADDRV is read without VAL.
mutate M8 's/(x86_mce_status_has_addr\(\n\tuint64_t status\)\n\{\n\t\/\* Reads ADDRV; a status without VAL says nothing. \*\/\n)\tif \(\(status & X86_MCI_STATUS_VAL\) == 0U\)\n\t\treturn 0;\n/$1/'
# M9: MISCV is read without VAL.
mutate M9 's/(x86_mce_status_has_misc\(\n\tuint64_t status\)\n\{\n\t\/\* Reads MISCV; a status without VAL says nothing. \*\/\n)\tif \(\(status & X86_MCI_STATUS_VAL\) == 0U\)\n\t\treturn 0;\n/$1/'
# M10: PCC does not make an error uncorrected.
mutate M10 's/\(X86_MCI_STATUS_UC \| X86_MCI_STATUS_PCC\)/X86_MCI_STATUS_UC/'
# M11: UC does not make an error uncorrected.
mutate M11 's/\(X86_MCI_STATUS_UC \| X86_MCI_STATUS_PCC\)/X86_MCI_STATUS_PCC/'
# M12: an error without VAL is uncorrected.
mutate M12 's/\t\/\* A status without VAL holds no error. \*\/\n\tif \(\(status & X86_MCI_STATUS_VAL\) == 0U\)\n\t\treturn 0;\n\n//'
# M13: the MCA bit is taken for the MCE one.
mutate M13 's/\(edx & X86_MCE_CPUID_MCA\)/(edx \& X86_MCE_CPUID_MCE)/'
# M14: the MCE bit is taken for the MCA one.
mutate M14 's/\(edx & X86_MCE_CPUID_MCE\)/(edx \& X86_MCE_CPUID_MCA)/'
# M15: CR4.MCE is set for a CPU with MCE but without MCA.
mutate M15 's/\tif \(!x86_mce_cpuid_has_mca\(edx\)\)\n\t\treturn cr4;\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
