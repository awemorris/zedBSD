/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "defs.h"

.code32
.text

/*
 * general interrupt handler (c-code calling bridge)
 */
general_int_handler:
	/*
	 * At this moment (every stub has pushed the vector number, and a
	 * dummy error code of 0 for the vectors the CPU gives none; nothing
	 * is ever written below %esp, so a nested NMI cannot corrupt them):
	 *	 0(%esp) ... int num
	 *	 4(%esp) ... error code
	 *	 8(%esp) ... eip
	 *	12(%esp) ... cs
	 *	16(%esp) ... eflags
	 *	20(%esp) ... esp	(interrupt on usermode only)
	 *	24(%esp) ... ss		(interrupt on usermode only)
	 */

	/* Save GPRs. */
	pushl	%ds
	pushl	%es
	pushal

	/* Set the data segments. */
	movl	$(SEG_SYS_DATA), %eax
	movw	%ax, %ds
	movw	%ax, %es

	/*
	 * Clear the direction flag: C runs with DF=0 as the ABI requires.
	 * The interrupted code's DF is restored from the frame by IRET.
	 */
	cld

	/* Call int_handler(). */
	pushl	%esp
	call	EXT_C(int_handler)
	addl	$4, %esp

	/* Restore GPRs. */
	popal
	popl	%es
	popl	%ds
	addl	$8, %esp

	/* Return to the address where the interrupted occurred. */
	iret

/*
 * Processor Fault Handlers
 */

fault_0x00:
	pushl $0
	pushl $0x00
	jmp general_int_handler

fault_0x01:
	pushl $0
	pushl $0x01
	jmp general_int_handler

fault_0x02:
	pushl $0
	pushl $0x02
	jmp general_int_handler

fault_0x03:
	pushl $0
	pushl $0x03
	jmp general_int_handler

fault_0x04:
	pushl $0
	pushl $0x04
	jmp general_int_handler;

fault_0x05:
	pushl $0
	pushl $0x05
	jmp general_int_handler

fault_0x06:
	pushl $0
	pushl $0x06
	jmp general_int_handler

fault_0x07:
	pushl $0
	pushl $0x07
	jmp general_int_handler

fault_0x08:
	pushl $0x08
	jmp general_int_handler

fault_0x09:
	pushl $0
	pushl $0x09
	jmp general_int_handler

fault_0x0a:
	pushl $0x0a
	jmp general_int_handler

fault_0x0b:
	pushl $0x0b
	jmp general_int_handler

fault_0x0c:
	pushl $0x0c
	jmp general_int_handler

fault_0x0d:
	pushl $0x0d
	jmp general_int_handler

fault_0x0e:
	pushl $0x0e
	jmp general_int_handler

fault_0x0f:
	pushl $0
	pushl $0x0f
	jmp general_int_handler

fault_0x10:
	pushl $0
	pushl $0x10
	jmp general_int_handler

fault_0x11:
	pushl $0x11
	jmp general_int_handler

fault_0x12:
	pushl $0
	pushl $0x12
	jmp general_int_handler

fault_0x13:
	pushl $0
	pushl $0x13
	jmp general_int_handler

/*
 * IRQ Handlers
 */

irq_0:
	pushl $0
	pushl $(INT_IRQ_BASE+0)
	jmp general_int_handler

irq_1:
	pushl $0
	pushl $(INT_IRQ_BASE+1)
	jmp general_int_handler

irq_2:
	pushl $0
	pushl $(INT_IRQ_BASE+2)
	jmp general_int_handler

irq_3:
	pushl $0
	pushl $(INT_IRQ_BASE+3)
	jmp general_int_handler

irq_4:
	pushl $0
	pushl $(INT_IRQ_BASE+4)
	jmp general_int_handler

irq_5:
	pushl $0
	pushl $(INT_IRQ_BASE+5)
	jmp general_int_handler

irq_6:
	pushl $0
	pushl $(INT_IRQ_BASE+6)
	jmp general_int_handler

irq_7:
	pushl $0
	pushl $(INT_IRQ_BASE+7)
	jmp general_int_handler

irq_8:
	pushl $0
	pushl $(INT_IRQ_BASE+8)
	jmp general_int_handler

irq_9:
	pushl $0
	pushl $(INT_IRQ_BASE+9)
	jmp general_int_handler

irq_10:
	pushl $0
	pushl $(INT_IRQ_BASE+10)
	jmp general_int_handler

irq_11:
	pushl $0
	pushl $(INT_IRQ_BASE+11)
	jmp general_int_handler

irq_12:
	pushl $0
	pushl $(INT_IRQ_BASE+12)
	jmp general_int_handler

irq_13:
	pushl $0
	pushl $(INT_IRQ_BASE+13)
	jmp general_int_handler

irq_14:
	pushl $0
	pushl $(INT_IRQ_BASE+14)
	jmp general_int_handler

irq_15:
	pushl $0
	pushl $(INT_IRQ_BASE+15)
	jmp general_int_handler

.global EXT_C(_asm_cpu_notify_handler)
EXT_C(_asm_cpu_notify_handler):
	pushl $0
	pushl $(INT_CPU_NOTIFY)
	jmp general_int_handler
.global EXT_C(_asm_cpu_panic_handler)
EXT_C(_asm_cpu_panic_handler):
	pushl $0
	pushl $(INT_CPU_PANIC)
	jmp general_int_handler
.global EXT_C(_asm_cpu_tlb_handler)
EXT_C(_asm_cpu_tlb_handler):
	pushl $0
	pushl $(INT_CPU_TLB)
	jmp general_int_handler

/*
 * "syscall" Handler
 */

.global EXT_C(_asm_syscall_int_handler)
EXT_C(_asm_syscall_int_handler):
	pushl $0
	pushl $(INT_SYSCALL)
	jmp general_int_handler;

/*
 * Per-vector entry stubs.
 *
 * Every vector enters through the stub at its own index until a dedicated
 * handler replaces it, so the dispatcher can name a vector it did not
 * expect.  Each stub starts on a VECTOR_STUB_SIZE boundary.
 */
	.balign	VECTOR_STUB_SIZE
.global EXT_C(_asm_vector_stubs)
EXT_C(_asm_vector_stubs):
	.set	stub_vector, 0
	.rept	256
	.balign	VECTOR_STUB_SIZE
	pushl	$0
	pushl	$stub_vector
	jmp	general_int_handler
	.set	stub_vector, stub_vector + 1
	.endr


/*
 * Interrupt Handler Table
 *
 * void *asm_fault_int_handler_tbl[INT_FAULT_COUNT];
 */
	.section .rodata
.global EXT_C(_asm_fault_int_handler_tbl)
EXT_C(_asm_fault_int_handler_tbl):
	.long	fault_0x00
	.long	fault_0x01
	.long	fault_0x02
	.long	fault_0x03
	.long	fault_0x04
	.long	fault_0x05
	.long	fault_0x06
	.long	fault_0x07
	.long	fault_0x08
	.long	fault_0x09
	.long	fault_0x0a
	.long	fault_0x0b
	.long	fault_0x0c
	.long	fault_0x0d
	.long	fault_0x0e
	.long	fault_0x0f
	.long	fault_0x10
	.long	fault_0x11
	.long	fault_0x12
	.long	fault_0x13

/*
 * IRQ Handler Table
 *
 * void *asm_irq_int_handler_tbl[16];
 */
.global EXT_C(_asm_irq_int_handler_tbl)
EXT_C(_asm_irq_int_handler_tbl):
	.long	irq_0
	.long	irq_1
	.long	irq_2
	.long	irq_3
	.long	irq_4
	.long	irq_5
	.long	irq_6
	.long	irq_7
	.long	irq_8
	.long	irq_9
	.long	irq_10
	.long	irq_11
	.long	irq_12
	.long	irq_13
	.long	irq_14
	.long	irq_15
