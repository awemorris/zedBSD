/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "defs.h"

/*
 * GS base and the entry paths.
 *
 * The kernel reads its per-CPU state through GS, so it must run with the
 * kernel's GS base.  A user program may load GS itself, which replaces the
 * base, so the base the kernel keeps in IA32_GS_BASE is exchanged with the
 * user's, kept in IA32_KERNEL_GS_BASE, by SWAPGS:
 *
 *   - an entry from ring 3 (the SYSCALL stub, and the ordinary gates when
 *     the saved code segment is ring 3) runs SWAPGS first;
 *   - every return to ring 3 runs it last, with interrupts off, so that an
 *     interrupt never finds the kernel running on the user's base;
 *   - an NMI, double fault or machine check can arrive in the windows where
 *     the code segment and the base disagree, so those gates enter through
 *     amd64_paranoid_interrupt, which reads the base itself and exchanges
 *     it only when it is the user's;
 *   - so can a debug exception, and it also arrives on the user's stack
 *     pointer, so its gate has a stack of its own; its entry exchanges the
 *     base itself for ring 3 and leaves the rest to the paranoid entry.
 *
 * Each IRETQ or SYSRETQ that returns to ring 3 has a label; a fault taken on
 * one of them finds the kernel's code segment on the user's base, and the
 * common entry exchanges it back.  Only a refusal of the common exit's IRETQ
 * for a return address outside the canonical form becomes a fault of the
 * process; every other one stops the kernel (see .Luser_return_fault).
 */

/* The frame offsets from the stack pointer after the registers are saved. */
#define FRAME_VECTOR	120
#define FRAME_RIP	136
#define FRAME_CS	144

.code64
.text

.macro PUSH_REGS
	pushq %rax
	pushq %rbx
	pushq %rcx
	pushq %rdx
	pushq %rsi
	pushq %rdi
	pushq %rbp
	pushq %r8
	pushq %r9
	pushq %r10
	pushq %r11
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
.endm

.macro POP_REGS
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %r11
	popq %r10
	popq %r9
	popq %r8
	popq %rbp
	popq %rdi
	popq %rsi
	popq %rdx
	popq %rcx
	popq %rbx
	popq %rax
.endm

/*
 * The ordinary entry from a gate: the vector and the error code are
 * pushed, so the saved code segment is at 24(%rsp).  An entry from ring 3
 * exchanges the GS base; the lfence stops the processor from running the
 * following loads on the wrong base while it still guesses the branch.
 */
.global amd64_common_interrupt
amd64_common_interrupt:
	testb $3, 24(%rsp)
	jz 1f
	swapgs
1:	lfence

/*
 * The join of every entry that already runs on the kernel's GS base: the
 * SYSCALL stub jumps here after its own SWAPGS, past the code segment test.
 */
.global amd64_common_interrupt_kgs
amd64_common_interrupt_kgs:
	PUSH_REGS
	cld

	/*
	 * A fault taken on an instruction that returns to ring 3 found the
	 * kernel's code segment on the user's GS base: the return exchanged the
	 * base just before it.  Anything that interrupted ring 3 is fine.
	 */
	testb $3, FRAME_CS(%rsp)
	jnz .Lcommon_dispatch
	movq FRAME_RIP(%rsp), %rax
	leaq amd64_user_return_iretq(%rip), %rdx
	cmpq %rdx, %rax
	je .Luser_return_fault
	leaq amd64_user_return_sysretq(%rip), %rdx
	cmpq %rdx, %rax
	je .Luser_return_fault
	leaq amd64_user_task_iretq(%rip), %rdx
	cmpq %rdx, %rax
	je .Luser_return_fault
	leaq amd64_user_frame_iretq(%rip), %rdx
	cmpq %rdx, %rax
	je .Luser_return_fault
	leaq amd64_paranoid_user_iretq(%rip), %rdx
	cmpq %rdx, %rax
	je .Luser_return_fault
.Lcommon_dispatch:
	movq %rsp, %rdi
	movq %rsp, %rbx
	andq $-16, %rsp
	call int_handler
	movq %rbx, %rsp

	/*
	 * Interrupts go off before the base is exchanged on the way out: an
	 * interrupt between the two would run kernel code on the user's base.
	 */
	cli

	/* A system call entered by SYSCALL returns by SYSRET while marked so. */
	cmpq $INT_SYSCALL_FAST, FRAME_VECTOR(%rsp)
	je amd64_sysret
	POP_REGS
	addq $16, %rsp

	/* Returns to the kernel as it came, or to ring 3 on its own GS base. */
	testb $3, 8(%rsp)
	jnz 3f
	iretq
3:	swapgs
.global amd64_user_return_iretq
amd64_user_return_iretq:
	iretq

/*
 * The kernel took a fault at one of its returns to ring 3, so the user's GS
 * base is in place; the base is exchanged back for the report.  A refusal of
 * the common exit's IRETQ for a non-canonical return address is the
 * program's own fault: the C side rebuilds the frame as if the fault had been
 * taken in ring 3 and returns it, and the common dispatch takes it from
 * there, so that the process gets its signal.  Any other fault stops the
 * kernel: no handler may run on, or return to, that state.
 */
.Luser_return_fault:
	swapgs
	lfence
	movq %rsp, %rdi
	andq $-16, %rsp
	call amd64_user_return_fault
	testq %rax, %rax
	jz .Luser_return_stop
	movq %rax, %rsp
	jmp .Lcommon_dispatch
.Luser_return_stop:
	ud2

/*
 * Returns from a system call by SYSRET: rcx and r11 take the return
 * address and flags (the SYSCALL ABI gives up their values), and the user
 * stack is loaded with interrupts off, which SYSRET turns back on from r11.
 */
amd64_sysret:
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	addq $8, %rsp
	popq %r10
	popq %r9
	popq %r8
	popq %rbp
	popq %rdi
	popq %rsi
	popq %rdx
	addq $8, %rsp
	popq %rbx
	popq %rax
	movq 16(%rsp), %rcx
	movq 32(%rsp), %r11
	cli
	movq 40(%rsp), %rsp
	swapgs
.global amd64_user_return_sysretq
amd64_user_return_sysretq:
	sysretq

/*
 * Enters a system call made by SYSCALL: rcx holds the return address, r11
 * the flags, and the stack is still the user's, and so is the GS base,
 * which SWAPGS replaces before the first GS-relative access.  Switches to
 * this CPU's kernel stack and builds the frame an interrupt gate would
 * have, marked INT_SYSCALL_FAST, then joins the common path past its code
 * segment test (the frame's code segment is ring 3, and a second SWAPGS
 * would undo the first).  Interrupts stay off (the FMASK clears IF) until
 * the frame is on the kernel stack.
 */
.global amd64_syscall_fast_entry
amd64_syscall_fast_entry:
	swapgs
	movq %rsp, %gs:AMD64_PERCPU_SYSCALL_SCRATCH
	movq %gs:AMD64_PERCPU_SYSCALL_RSP, %rsp
	pushq $(SEG_USER_DATA | 3)
	pushq %gs:AMD64_PERCPU_SYSCALL_SCRATCH
	pushq %r11
	pushq $(SEG_USER_CODE | 3)
	pushq %rcx
	pushq $0
	pushq $INT_SYSCALL_FAST
	jmp amd64_common_interrupt_kgs

/*
 * The entry of the vectors that can arrive while the code segment and the
 * GS base disagree: the NMI, the double fault, the machine check, and the
 * debug exception taken in ring 0.  Right after SYSCALL, or between a
 * return's SWAPGS and its IRETQ, the code segment is the kernel's on the
 * user's base.  The base itself is read: the kernel's lies in the upper half
 * of the address space and a user's never does (CR4.FSGSBASE is never set).
 * %r12 remembers whether the base was exchanged, and it is exchanged back on
 * the way out, which is always by IRETQ.  With %r12 set, the IRETQ at
 * amd64_paranoid_user_iretq returns to ring 3 or to a kernel window that
 * runs on the user's base (after SYSCALL, or between the SWAPGS of a return
 * and its IRETQ); with %r12 clear it returns to the kernel on its own base.
 * The registers are saved first, which leaves the ones RDMSR overwrites free.
 */
.global amd64_paranoid_interrupt
amd64_paranoid_interrupt:
	PUSH_REGS
	cld
	movl $AMD64_MSR_GS_BASE, %ecx
	rdmsr
	xorl %r12d, %r12d
	testl %edx, %edx
	js 1f
	swapgs
	movl $1, %r12d
1:	lfence
	movq %rsp, %rdi
	movq %rsp, %rbx
	andq $-16, %rsp
	call int_handler
	movq %rbx, %rsp
	cli
	testl %r12d, %r12d
	jnz 2f
	POP_REGS
	addq $16, %rsp
	iretq
2:	POP_REGS
	addq $16, %rsp
	swapgs
.global amd64_paranoid_user_iretq
amd64_paranoid_user_iretq:
	iretq

.macro ISR_NOERR n
.Lfault\n:
	pushq $0
	pushq $\n
	jmp amd64_common_interrupt
.endm

.macro ISR_ERR n
.Lfault\n:
	pushq $\n
	jmp amd64_common_interrupt
.endm

.macro ISR_PARANOID_NOERR n
.Lfault\n:
	pushq $0
	pushq $\n
	jmp amd64_paranoid_interrupt
.endm

.macro ISR_PARANOID_ERR n
.Lfault\n:
	pushq $\n
	jmp amd64_paranoid_interrupt
.endm

ISR_NOERR 0

/*
 * The entry of the debug exception, which runs on the debug stack (IST4).
 *
 * A trap held back for one instruction after a stack-segment load is taken
 * at the first instruction of the entry that follows, in ring 0 with the
 * user's stack pointer and, before SWAPGS, the user's GS base.  A debug
 * exception therefore always gets a stack of its own, and the frame the
 * CPU left on it is dealt with by where the exception came from.
 *
 *   - From ring 3 the GS base is the user's: it is exchanged, the five
 *     words the CPU pushed are copied to the top of this CPU's kernel
 *     stack (the stack an ordinary gate would have used, which holds
 *     nothing while the user runs), the error code and the vector are put
 *     under them, and the common path takes over from there, so that a
 *     user's debug exception ends as it always did.  Nothing runs on the
 *     debug stack but these moves, and no register but the two saved ones
 *     is used.
 *   - From ring 0 the GS base may be either, as for the other vectors that
 *     use the paranoid entry, which reads it.  The handler runs on the
 *     debug stack and the frame is left on it, and it returns by IRETQ.
 *
 * Interrupts stay off throughout, and nothing here may enable them.
 */
.Lfault1:
	testb $3, 8(%rsp)
	jz .Ldebug_kernel
	swapgs
	lfence
	pushq %rax
	pushq %rdx
	movq %gs:AMD64_PERCPU_SYSCALL_RSP, %rax
	andq $-16, %rax
	movq 48(%rsp), %rdx
	movq %rdx, -8(%rax)
	movq 40(%rsp), %rdx
	movq %rdx, -16(%rax)
	movq 32(%rsp), %rdx
	movq %rdx, -24(%rax)
	movq 24(%rsp), %rdx
	movq %rdx, -32(%rax)
	movq 16(%rsp), %rdx
	movq %rdx, -40(%rax)
	movq $0, -48(%rax)
	movq $INT_DEBUG, -56(%rax)
	movq %rsp, %rdx
	leaq -56(%rax), %rsp
	movq 8(%rdx), %rax
	movq (%rdx), %rdx
	jmp amd64_common_interrupt_kgs
.Ldebug_kernel:
	pushq $0
	pushq $INT_DEBUG
	jmp amd64_paranoid_interrupt

ISR_PARANOID_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_PARANOID_ERR 8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_PARANOID_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31

.macro IRQ n
.Lirq\n:
	pushq $0
	pushq $(INT_IRQ_BASE + \n)
	jmp amd64_common_interrupt
.endm

IRQ 0
IRQ 1
IRQ 2
IRQ 3
IRQ 4
IRQ 5
IRQ 6
IRQ 7
IRQ 8
IRQ 9
IRQ 10
IRQ 11
IRQ 12
IRQ 13
IRQ 14
IRQ 15
IRQ 16
IRQ 17
IRQ 18
IRQ 19
IRQ 20
IRQ 21
IRQ 22
IRQ 23
IRQ 24
IRQ 25
IRQ 26
IRQ 27
IRQ 28
IRQ 29
IRQ 30
IRQ 31
IRQ 32
IRQ 33
IRQ 34
IRQ 35
IRQ 36
IRQ 37
IRQ 38
IRQ 39
IRQ 40
IRQ 41
IRQ 42
IRQ 43
IRQ 44
IRQ 45
IRQ 46
IRQ 47
IRQ 48
IRQ 49
IRQ 50
IRQ 51
IRQ 52
IRQ 53
IRQ 54
IRQ 55
IRQ 56
IRQ 57
IRQ 58
IRQ 59
IRQ 60
IRQ 61
IRQ 62
IRQ 63

.macro MSI n
.Lmsi\n:
	pushq $0
	pushq $(AMD64_VECTOR_MSI_BASE + \n)
	jmp amd64_common_interrupt
.endm

MSI 0
MSI 1
MSI 2
MSI 3
MSI 4
MSI 5
MSI 6
MSI 7
MSI 8
MSI 9
MSI 10
MSI 11
MSI 12
MSI 13
MSI 14
MSI 15

.global amd64_notify_entry
amd64_notify_entry:
	pushq $0
	pushq $AMD64_VECTOR_NOTIFY
	jmp amd64_common_interrupt

.global amd64_tlb_entry
amd64_tlb_entry:
	pushq $0
	pushq $AMD64_VECTOR_TLB
	jmp amd64_common_interrupt

.global amd64_error_entry
amd64_error_entry:
	pushq $0
	pushq $AMD64_VECTOR_ERROR
	jmp amd64_common_interrupt

.global amd64_spurious_entry
amd64_spurious_entry:
	pushq $0
	pushq $AMD64_VECTOR_SPURIOUS
	jmp amd64_common_interrupt

.global amd64_syscall_entry
amd64_syscall_entry:
	pushq $0
	pushq $INT_SYSCALL
	jmp amd64_common_interrupt

.global amd64_undefined_entry
amd64_undefined_entry:
	pushq $0
	pushq $0xff
	jmp amd64_common_interrupt

.section .rodata
.balign 8
.global amd64_fault_table
amd64_fault_table:
	.quad .Lfault0, .Lfault1, .Lfault2, .Lfault3
	.quad .Lfault4, .Lfault5, .Lfault6, .Lfault7
	.quad .Lfault8, .Lfault9, .Lfault10, .Lfault11
	.quad .Lfault12, .Lfault13, .Lfault14, .Lfault15
	.quad .Lfault16, .Lfault17, .Lfault18, .Lfault19
	.quad .Lfault20, .Lfault21, .Lfault22, .Lfault23
	.quad .Lfault24, .Lfault25, .Lfault26, .Lfault27
	.quad .Lfault28, .Lfault29, .Lfault30, .Lfault31

.global amd64_irq_table
amd64_irq_table:
	.quad .Lirq0, .Lirq1, .Lirq2, .Lirq3
	.quad .Lirq4, .Lirq5, .Lirq6, .Lirq7
	.quad .Lirq8, .Lirq9, .Lirq10, .Lirq11
	.quad .Lirq12, .Lirq13, .Lirq14, .Lirq15
	.quad .Lirq16, .Lirq17, .Lirq18, .Lirq19
	.quad .Lirq20, .Lirq21, .Lirq22, .Lirq23
	.quad .Lirq24, .Lirq25, .Lirq26, .Lirq27
	.quad .Lirq28, .Lirq29, .Lirq30, .Lirq31
	.quad .Lirq32, .Lirq33, .Lirq34, .Lirq35
	.quad .Lirq36, .Lirq37, .Lirq38, .Lirq39
	.quad .Lirq40, .Lirq41, .Lirq42, .Lirq43
	.quad .Lirq44, .Lirq45, .Lirq46, .Lirq47
	.quad .Lirq48, .Lirq49, .Lirq50, .Lirq51
	.quad .Lirq52, .Lirq53, .Lirq54, .Lirq55
	.quad .Lirq56, .Lirq57, .Lirq58, .Lirq59
	.quad .Lirq60, .Lirq61, .Lirq62, .Lirq63

.global amd64_msi_table
amd64_msi_table:
	.quad .Lmsi0, .Lmsi1, .Lmsi2, .Lmsi3
	.quad .Lmsi4, .Lmsi5, .Lmsi6, .Lmsi7
	.quad .Lmsi8, .Lmsi9, .Lmsi10, .Lmsi11
	.quad .Lmsi12, .Lmsi13, .Lmsi14, .Lmsi15
