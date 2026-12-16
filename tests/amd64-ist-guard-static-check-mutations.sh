#!/bin/sh
# Mutation check of tests/amd64-ist-guard-static-check.sh.
#
#   sh tests/amd64-ist-guard-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it, and must pass on the unmutated copy.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The directories under WORKDIR are
# reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-ist-guard-static-mut}
mkdir -p "$WORK"
survived=0
n=0

FILES="src/hal/x86_64/descriptor.c src/hal/x86_64/cmain.c src/hal/x86_64/smp.c"

# copy_tree ID: copies the sources the check reads into WORK/ID.
copy_tree() {
	for f in $FILES; do
		mkdir -p "$WORK/$1/$(dirname "$f")"
		cp "$ROOT/$f" "$WORK/$1/$f"
	done
}

# The unmutated copy passes.
copy_tree M0
if ! sh "$ROOT/tests/amd64-ist-guard-static-check.sh" "$WORK/M0" >"$WORK/M0/run.log" 2>&1; then
	echo "M0: the unmutated check does not pass (see $WORK/M0/run.log)"
	exit 1
fi
echo "M0: PASS"

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	copy_tree "$id"
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/amd64-ist-guard-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

D=src/hal/x86_64/descriptor.c
# M1: a stack array comes back into the state.
mutate M1 $D 's/(\tstruct amd64_tss tss __attribute__\(\(aligned\(16\)\)\);\n)/$1\tuint8_t nmi_stack[PAGE_SIZE * 4] __attribute__((aligned(16)));\n/'
# M2: a second place takes a stack from the window.
mutate M2 $D 's/(\t\tist_bottoms\[cpu\]\[index\] = \(uintptr_t\)bottom;\n)/$1\t(void)amd64_stack_map(\&bottom);\n/'
# M3: a stack is given back.
mutate M3 $D 's/(\t\tist_bottoms\[cpu\]\[index\] = \(uintptr_t\)bottom;\n)/$1\tamd64_stack_unmap(bottom);\n/'
# M4: IST1 names the bottom of its stack.
mutate M4 $D 's/state->tss\.ist1 = ist_bottoms\[cpu\]\[0\] \+ AMD64_STACK_SIZE;/state->tss.ist1 = ist_bottoms[cpu][0];/'
# M5: IST2 names the stack of IST1.
mutate M5 $D 's/state->tss\.ist2 = ist_bottoms\[cpu\]\[1\]/state->tss.ist2 = ist_bottoms[cpu][0]/'
# M6: IST3 is not set.
mutate M6 $D 's/\tstate->tss\.ist3 = ist_bottoms\[cpu\]\[2\] \+ AMD64_STACK_SIZE;\n//'
# M7: IST4 names the stack of IST3.
mutate M7 $D 's/state->tss\.ist4 = ist_bottoms\[cpu\]\[3\]/state->tss.ist4 = ist_bottoms[cpu][2]/'
# M8: the guard check is dropped.
mutate M8 $D 's/_Static_assert\(AMD64_STACK_GUARD_SIZE >= 8192U/_Static_assert(AMD64_STACK_GUARD_SIZE >= 4096U/'
# M9: init no longer stops for stacks that are not prepared.
mutate M9 $D 's/HAL_FATAL\("amd64 exception stacks not prepared"\);/(void)0;/'
# M10: init checks the stacks after it clears the state.
mutate M10 $D 's/(\tfor \(index = 0; index < AMD64_IST_COUNT; index\+\+\) \{\n\t\tif \(cpu >= AMD64_SMP_MAX_CPUS \|\| ist_bottoms\[cpu\]\[index\] == 0\)\n\t\t\tHAL_FATAL\("amd64 exception stacks not prepared"\);\n\t\}\n)(\n\t\/\* Selects and clears the current CPU.s private descriptor state\. \*\/\n\tstate = &states\[cpu\];\n\tbase = \(uintptr_t\)&state->tss;\n\thal_memset\(state, 0, sizeof\(\*state\)\);\n)/$2$1/'
C=src/hal/x86_64/cmain.c
# M11: the boot CPU does not make its stacks.
mutate M11 $C 's/\tif \(amd64_descriptor_prepare\(hal_cpu_current\(\)\) != HAL_OK\)\n\t\tHAL_FATAL\("amd64 boot CPU exception stacks allocation failed"\);\n//'
# M12: the boot CPU makes its stacks before the allocator is ready.
mutate M12 $C 's/(\tprekern_amd64_range_page_init\(\);\n)/\tif (amd64_descriptor_prepare(hal_cpu_current()) != HAL_OK)\n\t\tHAL_FATAL("x");\n$1/; s/\n\tif \(amd64_descriptor_prepare\(hal_cpu_current\(\)\) != HAL_OK\)\n\t\tHAL_FATAL\("amd64 boot CPU exception stacks allocation failed"\);\n(\n\t\/\* Installs)/$1/'
# M13: the boot CPU makes its stacks after the tables load.
mutate M13 $C 's/\tif \(amd64_descriptor_prepare\(hal_cpu_current\(\)\) != HAL_OK\)\n\t\tHAL_FATAL\("amd64 boot CPU exception stacks allocation failed"\);\n(\n\t\/\* Installs the BSP descriptor and interrupt tables\. \*\/\n\tamd64_descriptor_init\(\);\n)/$1\t(void)amd64_descriptor_prepare(hal_cpu_current());\n/'
S=src/hal/x86_64/smp.c
# M14: start_one does not make the stacks of the CPU it starts.
mutate M14 $S 's/\terror = amd64_descriptor_prepare\(cpu->logical_id\);\n\tif \(error != HAL_OK\)\n\t\treturn HAL_ERR_NOMEM;\n//'
# M15: start_one makes the stacks after the INIT message.
mutate M15 $S 's/\terror = amd64_descriptor_prepare\(cpu->logical_id\);\n\tif \(error != HAL_OK\)\n\t\treturn HAL_ERR_NOMEM;\n//; s/(\terror = amd64_lapic_send_init\(cpu->apic_id\);\n)/$1\t(void)amd64_descriptor_prepare(cpu->logical_id);\n/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
