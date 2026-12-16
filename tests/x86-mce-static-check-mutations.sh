#!/bin/sh
# Mutation check of tests/x86-mce-static-check.sh.
#
#   sh tests/x86-mce-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/x86-mce-static-mut}
mkdir -p "$WORK"
survived=0
n=0

FILES="src/hal/x86_64/int.c src/hal/x86_64/descriptor.c src/hal/x86_64/mce.c
src/hal/x86_64/asm.c src/hal/x86_64/cmain.c src/hal/x86_64/smp.c
src/hal/i386/int.c src/hal/i386/mce.c src/hal/i386/cmain.c src/hal/i386/smp.c
mk/platform-x86_64/vmunix.mk mk/platform-i386/vmunix.mk
mk/platform-pc9821/vmunix.mk mk/platform-pc9801ns/vmunix.mk"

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
	if sh "$ROOT/tests/x86-mce-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: vector 18 does not use IST3.
mutate M1 src/hal/x86_64/int.c 's/idt\[18\]\.ist = 3;//'
# M2: the TSS does not name the machine-check stack.
mutate M2 src/hal/x86_64/descriptor.c 's/state->tss\.ist3 = \(uintptr_t\)state->mce_stack \+\n\t    sizeof\(state->mce_stack\);//'
# M3: the machine check handler clears a status register.
mutate M3 src/hal/x86_64/mce.c 's/pcat_cons_output_end\(output_token\);\n\n\t\/\* Lets/asm_write_msr(0x401, 0);\n\tpcat_cons_output_end(output_token);\n\n\t\/* Lets/'
# M4: the i386 handler clears a status register.
mutate M4 src/hal/i386/mce.c 's/\t\/\* Stops: the kernel/\t__asm__ volatile("wrmsr" : : "c"(0x401U), "a"(0), "d"(0));\n\t\/* Stops: the kernel/'
# M5: the x86_64 handler is called after the user frame is registered.
mutate M5 src/hal/x86_64/int.c 's/\tif \(class == AMD64_INT_CLASS_MCE\) \{\n\t\tamd64_mce_handle\(frame\);\n\t\treturn;\n\t\}\n//; s/(\tif \(user_interrupt\)\n\t\tamd64_task_enter_user_frame\(frame\);\n)/$1\tif (class == AMD64_INT_CLASS_MCE) {\n\t\tamd64_mce_handle(frame);\n\t\treturn;\n\t}\n/'
# M6: the fault path does not refuse vector 18.
mutate M6 src/hal/x86_64/int.c 's/HAL_FATAL\("amd64 machine check reached the fault path"\);/(void)0;/'
# M7: the boot CPU enables MCE before its interrupt table.
mutate M7 src/hal/x86_64/cmain.c 's/\tamd64_descriptor_init\(\);\n\tprekern_amd64_int_init\(\);/\tamd64_cpu_enable_mce();\n\tamd64_descriptor_init();\n\tprekern_amd64_int_init();/; s/(\tamd64_syscall_init\(\);\n)\n\t\/\* Turns machine checks on now that their gate and stack are loaded. \*\/\n\tamd64_cpu_enable_mce\(\);\n/$1/'
# M8: an application CPU enables MCE before its interrupt table.
mutate M8 src/hal/x86_64/smp.c 's/\tamd64_descriptor_init\(\);\n\tamd64_int_load\(\);\n\tamd64_syscall_init\(\);\n\n\t\/\* Turns machine checks on now that their gate and stack are loaded. \*\/\n\tamd64_cpu_enable_mce\(\);\n/\tamd64_cpu_enable_mce();\n\tamd64_descriptor_init();\n\tamd64_int_load();\n\tamd64_syscall_init();\n/'
# M9: amd64_cpu_init adds MCE itself, before the interrupt table.
mutate M9 src/hal/x86_64/asm.c 's/(\tcr4 = amd64_cr4_compose\(cr4_before, use_osxsave\);)/$1\n\tcr4 = amd64_cr4_with_mce(cr4, 1);/'
# M10: the MCE step adds the bit for every CPU.
mutate M10 src/hal/x86_64/asm.c 's/amd64_cr4_with_mce\(cr4, amd64_mce_available\(\)\)/amd64_cr4_with_mce(cr4, 1)/'
# M11: the i386 handler is called after the user frame is registered.
mutate M11 src/hal/i386/int.c 's/\tif \(int_num == INT_MACHINE_CHECK\) \{\n\t\ti386_mce_handle\(fp\);\n\t\treturn;\n\t\}\n//; s/(\t\ti386_task_enter_user_frame\(fp\);\n)/$1\tif (int_num == INT_MACHINE_CHECK) {\n\t\ti386_mce_handle(fp);\n\t\treturn;\n\t}\n/'
# M12: the i386 boot CPU enables MCE before its interrupt table.
mutate M12 src/hal/i386/cmain.c 's/\ti386_int_init\(\);\n\ti386_mce_init_cpu\(\);/\ti386_mce_init_cpu();\n\ti386_int_init();/'
# M13: an i386 application CPU enables MCE before its interrupt table.
mutate M13 src/hal/i386/smp.c 's/\ti386_int_load\(\);\n\ti386_mce_init_cpu\(\);/\ti386_mce_init_cpu();\n\ti386_int_load();/'
# M14: the i386 rule needs only the MCE bit.
mutate M14 src/hal/i386/mce.c 's/ \|\| !x86_mce_cpuid_has_mca\(edx\)//'
# M15: pc9821 does not build the i386 machine-check file.
mutate M15 mk/platform-pc9821/vmunix.mk 's/\tsrc\/hal\/i386\/mce\.c \\\n//'
# M16: x86_64 does not build the policy file.
mutate M16 mk/platform-x86_64/vmunix.mk 's/\tsrc\/hal\/x86\/mce-policy\.c \\\n//'
# M17: the x86_64 machine-check branch is dropped.
mutate M17 src/hal/x86_64/int.c 's/\tif \(class == AMD64_INT_CLASS_MCE\) \{\n\t\tamd64_mce_handle\(frame\);\n\t\treturn;\n\t\}\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
