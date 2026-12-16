#!/bin/sh
# Mutation check of tests/amd64-gs-entry-static-check.sh.
#
#   sh tests/amd64-gs-entry-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-gs-entry-static-mut}
mkdir -p "$WORK"
survived=0
n=0

# The check reads every source file of the x86_64 HAL, so a copy holds all of them.
TREE=src/hal/x86_64

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	mkdir -p "$WORK/$id/$TREE"
	cp -R "$ROOT/$TREE/." "$WORK/$id/$TREE/"
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/amd64-gs-entry-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# The unmutated copy must pass; otherwise a KILLED below says nothing.
mkdir -p "$WORK/base/$TREE"
cp -R "$ROOT/$TREE/." "$WORK/base/$TREE/"
if ! sh "$ROOT/tests/amd64-gs-entry-static-check.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "base: the check fails on the unmutated sources"
	grep '^FAIL' "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

T=src/hal/x86_64/trap.S
D=src/hal/x86_64/dispatch.S
# M1: the common exit does not exchange the base for ring 3.
mutate M1 $T 's/3:\tswapgs\n//'
# M2: the SYSRETQ is not preceded by an exchange.
mutate M2 $T 's/\tswapgs\n(\.global amd64_user_return_sysretq)/$1/'
# M3: the first user task entry does not exchange.
mutate M3 $D 's/\tcli\n\tswapgs\n(\.global amd64_user_task_iretq)/$1/'
# M4: the user frame entry does not exchange.
mutate M4 $D 's/\tswapgs\n(\.global amd64_user_frame_iretq)/$1/'
# M5: the SYSCALL entry does not begin with an exchange.
mutate M5 $T 's/amd64_syscall_fast_entry:\n\tswapgs\n/amd64_syscall_fast_entry:\n/'
# M6: the SYSCALL entry exchanges after its first GS-relative access.
mutate M6 $T 's/\tswapgs\n(\tmovq %rsp, %gs:AMD64_PERCPU_SYSCALL_SCRATCH\n)/$1\tswapgs\n/'
# M7: the SYSCALL entry joins before the code segment test.
mutate M7 $T 's/jmp amd64_common_interrupt_kgs/jmp amd64_common_interrupt/'
# M8: the ordinary entry exchanges for every entry.
mutate M8 $T 's/\ttestb \$3, 24\(%rsp\)\n\tjz 1f\n//'
# M9: the ordinary entry does not fence.
mutate M9 $T 's/1:\tlfence\n\n\/\*\n \* The join/1:\n\n\/*\n * The join/'
# M10: the NMI gate uses the ordinary entry.
mutate M10 $T 's/ISR_PARANOID_NOERR 2\n/ISR_NOERR 2\n/'
# M11: the machine check gate uses the ordinary entry.
mutate M11 $T 's/ISR_PARANOID_NOERR 18\n/ISR_NOERR 18\n/'
# M12: the double fault gate uses the ordinary entry.
mutate M12 $T 's/ISR_PARANOID_ERR 8\n/ISR_ERR   8\n/'
# M13: the debug entry does not exchange the base for ring 3.
mutate M13 $T 's/(\tjz \.Ldebug_kernel\n)\tswapgs\n/$1/'
# M14: the paranoid entry never exchanges.
mutate M14 $T 's/\tjs 1f\n\tswapgs\n/\tjs 1f\n/'
# M15: the paranoid entry reads the sign the wrong way round.
mutate M15 $T 's/\tjs 1f\n/\tjns 1f\n/'
# M16: the paranoid exit does not exchange back.
mutate M16 $T 's/\taddq \$16, %rsp\n\tswapgs\n(\.global amd64_paranoid_user_iretq)/\taddq \$16, %rsp\n$1/'
# M17: the paranoid exit always exchanges back.
mutate M17 $T 's/\ttestl %r12d, %r12d\n\tjnz 2f\n/\tjmp 2f\n/'
# M18: the common exit leaves interrupts on.
mutate M18 $T 's/ \*\/\n\tcli\n\n\t\/\* A system call/ *\/\n\n\t\/* A system call/'
# M19: the entry does not compare with the dispatch file IRETQ.
mutate M19 $T 's/\tleaq amd64_user_task_iretq\(%rip\), %rdx\n\tcmpq %rdx, %rax\n\tje \.Luser_return_fault\n//'
# M20: the common exit has no label on its IRETQ.
mutate M20 $T 's/\.global amd64_user_return_iretq\namd64_user_return_iretq:\n//'
# M21: the double fault gate loses its stack.
mutate M21 src/hal/x86_64/int.c 's/\tidt\[8\]\.ist = 1;\n//'
# M22: the base the exchange brings in is left as firmware had it.
mutate M22 src/hal/x86_64/percpu.c 's/\tasm_write_msr\(AMD64_MSR_KERNEL_GS_BASE, 0\);\n//'
# M23: the MSR number is wrong.
mutate M23 src/hal/x86_64/defs.h 's/0xc0000102U/0xc0000101U/'
# M24: a signal handler is not checked.
mutate M24 src/hal/x86_64/task.c 's/\t    !amd64_user_address_valid\(stack_pointer\)\)/\t    0)/'
# M25: the kernel uses WRGSBASE.
mutate M25 src/hal/x86_64/task.c 's/(\tif \(!amd64_user_address_valid\(handler\) \|\|)/\t__asm__ volatile("wrgsbase %rax");\n$1/'
# M26: the SYSRETQ path does not turn interrupts off.
mutate M26 $T 's/\tcli\n\tmovq 40\(%rsp\), %rsp\n/\tmovq 40(%rsp), %rsp\n/'
# M27: the fault on a return to ring 3 does not exchange back.
mutate M27 $T 's/\.Luser_return_fault:\n\tswapgs\n/.Luser_return_fault:\n/'
# M28: the kernel's iretq of the common exit is taken for every frame.
mutate M28 $T 's/\ttestb \$3, 8\(%rsp\)\n\tjnz 3f\n\tiretq\n3:\tswapgs\n/\tiretq\n/'
# M29: the user task entry does not turn interrupts off before the exchange.
mutate M29 $D 's/\tcli\n\tswapgs\n(\.global amd64_user_task_iretq)/\tswapgs\n$1/'
# M30: a machine check gate is dropped from the paranoid macro (it enters the ordinary entry).
mutate M30 $T 's/(\.macro ISR_PARANOID_NOERR n\n\.Lfault\\n:\n\tpushq \$0\n\tpushq \$\\n\n\tjmp )amd64_paranoid_interrupt/$1amd64_common_interrupt/'

# M31: the paranoid entry does not fence.
mutate M31 $T 's/(\tmovl \$1, %r12d\n1:)\tlfence\n/$1\n/'
# M32: the paranoid exit does not turn interrupts off.
mutate M32 $T 's/(\tcall int_handler\n\tmovq %rbx, %rsp\n)\tcli\n(\ttestl %r12d, %r12d\n)/$1$2/'
# M33: the comparison with the return labels runs for the wrong code segment.
mutate M33 $T 's/(testb \$3, FRAME_CS\(%rsp\)\n\t)jnz \.Lcommon_dispatch/$1jz .Lcommon_dispatch/'
# M34: a write of the GS base outside percpu.c.
mutate M34 src/hal/x86_64/task.c 's/(\tasm_write_msr\(AMD64_MSR_FS_BASE, 0\);\n)/$1\tasm_write_msr(AMD64_MSR_GS_BASE, 0);\n/'
# M35: a write of the base the exchange brings in outside percpu.c.
mutate M35 src/hal/x86_64/task.c 's/(\tasm_write_msr\(AMD64_MSR_FS_BASE, 0\);\n)/$1\tasm_write_msr(0xc0000102U, 0);\n/'
# M36: the kernel loads the GS selector.
mutate M36 src/hal/x86_64/task.c 's/(\tasm_write_msr\(AMD64_MSR_FS_BASE, 0\);\n)/$1\t__asm__ volatile("movw %ax, %gs");\n/'
# M37: the entry writes an MSR.
mutate M37 $T 's/(\tmovl \$AMD64_MSR_GS_BASE, %ecx\n\trdmsr\n)/$1\twrmsr\n/'
# M38: the kernel uses RDGSBASE in a file the check read only by name before.
mutate M38 src/hal/x86_64/cr4-policy.c 's/(\t\/\* Keeps the long-mode bits)/\t__asm__ volatile("rdgsbase %rax");\n$1/'

# M39: the debug gate loses its stack.
mutate M39 src/hal/x86_64/int.c 's/\tidt\[1\]\.ist = 4;\n//'
# M40: the debug entry does not switch to the kernel stack.
mutate M40 $T 's/\tleaq -56\(%rax\), %rsp\n//'
# M41: the debug entry from ring 0 uses the ordinary entry.
mutate M41 $T 's/(\.Ldebug_kernel:\n\tpushq \$0\n\tpushq \$INT_DEBUG\n\tjmp )amd64_paranoid_interrupt/$1amd64_common_interrupt/'
# M42: the debug entry does not fence after the exchange.
mutate M42 $T 's/(\tjz \.Ldebug_kernel\n\tswapgs\n)\tlfence\n/$1/'
# M43: the debug entry from ring 3 joins before the code segment test and exchanges twice.
mutate M43 $T 's/(\tmovq \(%rdx\), %rdx\n\t)jmp amd64_common_interrupt_kgs/$1jmp amd64_common_interrupt/'
# M44: the debug entry enables interrupts.
mutate M44 $T 's/(\tleaq -56\(%rax\), %rsp\n)/$1\tsti\n/'
# M45: control does not turn the debug points back on on the way out.
mutate M45 src/hal/x86_64/int.c 's/\t\tamd64_debug_user_return\(\);\n//'
# M46: a ring 0 debug exception is not dropped before the status is read for a task.
mutate M46 src/hal/x86_64/int.c 's/if \(vector == INT_DEBUG && \(frame->cs & 3U\) == 0U\) \{/if (0) {/'
# M47: the TSS does not name the debug stack.
mutate M47 src/hal/x86_64/descriptor.c 's/\tstate->tss\.ist4 = \(uintptr_t\)state->debug_stack \+\n\t    sizeof\(state->debug_stack\);\n//'
# M48: the debug stack is 8 KiB.
mutate M48 src/hal/x86_64/descriptor.c 's/debug_stack\[PAGE_SIZE \* 4\]/debug_stack[PAGE_SIZE * 2]/'
# M49: the ring 0 debug path prints.
mutate M49 src/hal/x86_64/task.c 's/(\tamd64_debug_kernel_decide\()/\thal_printf("debug\\n");\n$1/'
# M50: another vector uses a paranoid stub.
mutate M50 $T 's/ISR_NOERR 5\n/ISR_PARANOID_NOERR 5\n/'
# M51: the debug entry copies the wrong word of the frame.
mutate M51 $T 's/\tmovq 48\(%rsp\), %rdx\n/\tmovq 40(%rsp), %rdx\n/'
# M52: the fault table names another entry for vector 1.
mutate M52 $T 's/\.quad \.Lfault0, \.Lfault1,/.quad .Lfault0, .Lfault2,/'

# M53: the ring 0 debug path does not check for a nested exception.
mutate M53 src/hal/x86_64/task.c 's/\tamd64_debug_stack_bounds\(&base, &top\);\n\tif \(amd64_debug_stack_nested\(.*?HAL_FATAL\("nested amd64 debug exception"\);\n//s'
# M54: the ring 0 debug path turns the points off when no point was hit.
mutate M54 src/hal/x86_64/task.c 's/if \(action\.disarm != 0\)/if (action.disarm == 0)/'
# M55: the ring 0 debug path does not record that the points were turned off.
mutate M55 src/hal/x86_64/task.c 's/\t\tcpu->debug_disarmed = 1U;\n//'
# M56: the ring 0 debug path does not stop a single step.
mutate M56 src/hal/x86_64/task.c 's/\tframe->rflags &= action\.rflags_keep;\n//'
# M57: the points are turned back on for a processor that did not turn them off.
mutate M57 src/hal/x86_64/task.c 's/if \(cpu->debug_disarmed == 0U\)/if (cpu->debug_disarmed != 0U)/'
# M58: loading the points of a task leaves the mark that they were turned off.
mutate M58 src/hal/x86_64/task.c 's/\tamd64_percpu_current\(\)->debug_disarmed = 0U;\n//'

# M59: the fault path does not switch to the frame it is given.
mutate M59 $T 's/\tmovq %rax, %rsp\n//'
# M60: the fault path rejoins past the dispatch, at the join of the other entries.
mutate M60 $T 's/\tjmp \.Lcommon_dispatch\n/\tjmp amd64_common_interrupt_kgs\n/'
# M61: the fault path rejoins the dispatch even when it was given no frame.
mutate M61 $T 's/\ttestq %rax, %rax\n\tjz \.Luser_return_stop\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
