#!/bin/sh
# Mutation check of tests/amd64-xstate-fxleak-host-test.c (BUG-784).
#
#   sh tests/amd64-xstate-fxleak-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/xstate.c and the
# test, built against the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived or did not
# apply.  The unmutated source must PASS first.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/hal/x86_64/xstate.c
WORK=${1:-$ROOT/build/tmp/xstate-fxleak-mut}
mkdir -p "$WORK"
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it; the status is the test's.
build_run() {
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src/hal/x86_64" \
		-DXSTATE_SOURCE="\"$2\"" "$ROOT/tests/amd64-xstate-fxleak-host-test.c" -o "$WORK/$1" >"$WORK/$1.log" 2>&1 || return 2
	"$WORK/$1" >>"$WORK/$1.log" 2>&1
}

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string) with NEW, and
# then OLD2 with NEW2, in a copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 OLD2=${4:-} NEW2=${5:-} SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
pairs = [(os.environ["OLD"], os.environ["NEW"])]
if os.environ["OLD2"]:
    pairs.append((os.environ["OLD2"], os.environ["NEW2"]))
for old, new in pairs:
    if old not in s:
        raise SystemExit(1)
    s = s.replace(old, new, 1)
open(os.environ["OUT"], "w").write(s)
'; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$WORK/$id.c"
	status=$?
	if [ $status -eq 2 ]; then
		echo "$id: INVALID (does not build)"
		survived=$((survived + 1))
	elif [ $status -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id.log") checks failed)"
	fi
}

build_run base "$SRC"
if [ $? -ne 0 ]; then
	echo "the unmutated source does not pass"
	tail -5 "$WORK/base.log"
	exit 1
fi

FN='if (xstate_fx_pointer_leak)
		__asm__ volatile("fninit" : : : "memory");'
# M1: the restore never runs FNINIT.
mutate M1 "$FN" ''
# M2: the flag is inverted: FNINIT runs where nothing leaks.
mutate M2 'if (xstate_fx_pointer_leak)
		__asm__' 'if (!xstate_fx_pointer_leak)
		__asm__'
# M3: FNINIT runs before the FXSAVE-mode restore only.
mutate M3 "$FN" 'if (xstate_fx_pointer_leak && boot_layout.mode == AMD64_XSTATE_MODE_FXSAVE)
		__asm__ volatile("fninit" : : : "memory");'
# M4: FNINIT runs before the XSAVE-mode restore only.
mutate M4 "$FN" 'if (xstate_fx_pointer_leak && boot_layout.mode != AMD64_XSTATE_MODE_FXSAVE)
		__asm__ volatile("fninit" : : : "memory");'
# M5: FNINIT runs always.
mutate M5 'if (xstate_fx_pointer_leak)
		__asm__' 'if (1)
		__asm__'
# M6: FNINIT runs after the FXRSTOR64 (too late to clear anything): two edits.
mutate M6 "$FN" '' \
'				 : "r"(area)
				 : "memory");
		return;' \
'				 : "r"(area)
				 : "memory");
		if (xstate_fx_pointer_leak)
			__asm__ volatile("fninit" : : : "memory");
		return;'
# M7: the AMD vendor string is not recognized (one word wrong).
mutate M7 '#define CPUID_VENDOR_AMD_ECX		0x444d4163U' '#define CPUID_VENDOR_AMD_ECX		0x444d4164U'
# M8: Hygon is not named.
mutate M8 'hygon = vendor_ebx == CPUID_VENDOR_HYGON_EBX &&' 'hygon = 0 && vendor_ebx == CPUID_VENDOR_HYGON_EBX &&'
# M9: the AMD vendor check ignores the EDX word.
mutate M9 'vendor_edx == CPUID_VENDOR_AMD_EDX &&' '1 &&'
# M10: the XSaveErPtr bit is read as bit 3.
mutate M10 '#define CPUID_EXT8_EBX_XSAVEERPTR	(1U << 2)' '#define CPUID_EXT8_EBX_XSAVEERPTR	(1U << 3)'
# M11: a CPU without leaf 80000008H is taken not to leak.
mutate M11 'if (max_extended_leaf < CPUID_LEAF_EXT_ADDRESS)
		return 1;' 'if (max_extended_leaf < CPUID_LEAF_EXT_ADDRESS)
		return 0;'
# M12: the leaf boundary is off by one (80000008H itself counts as absent).
mutate M12 'if (max_extended_leaf < CPUID_LEAF_EXT_ADDRESS)
		return 1;' 'if (max_extended_leaf <= CPUID_LEAF_EXT_ADDRESS)
		return 1;'
# M13: a processor that reports XSaveErPtr is taken to leak.
mutate M13 'if ((ext8_ebx & CPUID_EXT8_EBX_XSAVEERPTR) != 0U)
		return 0;' 'if ((ext8_ebx & CPUID_EXT8_EBX_XSAVEERPTR) != 0U)
		return 1;'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
