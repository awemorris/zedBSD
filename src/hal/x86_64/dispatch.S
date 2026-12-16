/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "defs.h"

.code64
.text
.global asm_task_dispatch
.type asm_task_dispatch, @function
asm_task_dispatch:
	pushfq
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	movq %rsp, (%rdi)
	movq (%rsi), %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	popfq
	ret
.size asm_task_dispatch, .-asm_task_dispatch

.global amd64_kernel_task_entry
.type amd64_kernel_task_entry, @function
amd64_kernel_task_entry:
	/* Releases the departed task with interrupts still off (rsp is 16-aligned here), then enables them. */
	call amd64_task_finish_switch
	sti
	popq %rax
	popq %rdi
	call *%rax
	call amd64_task_returned
	ud2
.size amd64_kernel_task_entry, .-amd64_kernel_task_entry

.global amd64_user_task_entry
.type amd64_user_task_entry, @function
amd64_user_task_entry:
	/* Releases the departed task; the 5-word iret frame leaves rsp 8 off alignment. */
	subq $8, %rsp
	call amd64_task_finish_switch
	addq $8, %rsp

	/*
	 * Returns to ring 3 on the user's GS base: interrupts off, so none
	 * finds kernel code on it, then the exchange and the return.
	 */
	cli
	swapgs
.global amd64_user_task_iretq
amd64_user_task_iretq:
	iretq
.size amd64_user_task_entry, .-amd64_user_task_entry

.global amd64_user_frame_entry
.type amd64_user_frame_entry, @function
amd64_user_frame_entry:
	/* Releases the departed task; the 22-word frame leaves rsp 16-aligned. */
	call amd64_task_finish_switch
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
	addq $16, %rsp

	/* Returns to ring 3 on the user's GS base, as the task entry above does. */
	cli
	swapgs
.global amd64_user_frame_iretq
amd64_user_frame_iretq:
	iretq
.size amd64_user_frame_entry, .-amd64_user_frame_entry

.global amd64_xmm_load
.type amd64_xmm_load, @function
amd64_xmm_load:
	movdqu (%rdi), %xmm0
	ret
.size amd64_xmm_load, .-amd64_xmm_load

.global amd64_xmm_store
.type amd64_xmm_store, @function
amd64_xmm_store:
	movdqu %xmm0, (%rdi)
	ret
.size amd64_xmm_store, .-amd64_xmm_store

/* Loads 32 bytes into YMM0 so the context self test has a wide register to track. */
.global amd64_ymm_load
.type amd64_ymm_load, @function
amd64_ymm_load:
	vmovdqu (%rdi), %ymm0
	ret
.size amd64_ymm_load, .-amd64_ymm_load

/* Stores YMM0 into 32 bytes so the context self test can read the wide register back. */
.global amd64_ymm_store
.type amd64_ymm_store, @function
amd64_ymm_store:
	vmovdqu %ymm0, (%rdi)
	ret
.size amd64_ymm_store, .-amd64_ymm_store
