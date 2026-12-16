/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 policy for a refused return to ring 3.
 */

#include "user-return.h"
#include "defs.h"

/*
 * Reports whether a 64-bit value is a canonical address (48 bits).
 */
int
amd64_address_canonical(
	uint64_t value)
{
	uint64_t extended;

	/* Extends bit 47 over the upper bits; a canonical address does not change. */
	extended = (uint64_t)((int64_t)(value << 16) >> 16);
	if (extended != value)
		return 0;

	/* Succeeded: the address is canonical. */
	return 1;
}

/*
 * Finds the five words of the IRETQ that faulted.
 */
const uint64_t *
amd64_user_return_iret_words(
	const struct amd64_interrupt_frame *frame)
{
	uintptr_t end;

	/* The end of the frame, where the aligned stack of the fault began. */
	end = (uintptr_t)frame + sizeof(*frame);

	/* The stack was already aligned: the five words follow the frame at once. */
	if (frame->rsp == end)
		return (const uint64_t *)(uintptr_t)frame->rsp;

	/* The stack was 8 bytes above the alignment: the processor skipped one word. */
	if (frame->rsp == end + 8U)
		return (const uint64_t *)(uintptr_t)frame->rsp;

	/* The saved stack pointer is not where a return from the common exit leaves it. */
	return NULL;
}

/*
 * Reports whether the frame is the refusal of an IRETQ to ring 3 that the
 * kernel turns into a fault of the process.
 */
int
amd64_user_return_convertible(
	const struct amd64_interrupt_frame *frame,
	uintptr_t iretq)
{
	const uint64_t *words;
	int canonical;

	/* The fault must have been taken on the IRETQ itself. */
	if (frame->rip != iretq)
		return 0;

	/* It must have been taken in ring 0. */
	if (frame->cs != SEG_KERNEL_CODE)
		return 0;

	/* It must be a general-protection fault. */
	if (frame->vector != AMD64_INT_VECTOR_GP)
		return 0;

	/* A selector fault names its selector; only the address check has no error code. */
	if (frame->error_code != 0)
		return 0;

	/* Finds the frame the IRETQ was about to pop. */
	words = amd64_user_return_iret_words(frame);
	if (words == NULL)
		return 0;

	/* The code segment must be the user's: a wrong one is the kernel's own mistake. */
	if (words[AMD64_IRET_WORD_CS] != (SEG_USER_CODE | 3U))
		return 0;

	/* The stack segment must be the user's for the same reason. */
	if (words[AMD64_IRET_WORD_SS] != (SEG_USER_DATA | 3U))
		return 0;

	/* A canonical return address does not explain the refusal. */
	canonical = amd64_address_canonical(words[AMD64_IRET_WORD_RIP]);
	if (canonical)
		return 0;

	/* Succeeded: the program asked to return to an address it cannot run. */
	return 1;
}

/*
 * Builds the frame of a general-protection fault taken in ring 3.
 */
struct amd64_interrupt_frame *
amd64_user_return_rebuild(
	struct amd64_interrupt_frame *frame)
{
	struct amd64_interrupt_frame copy;
	struct amd64_interrupt_frame *rebuilt;
	const uint64_t *words;

	/*
	 * Keeps the registers and the error code, and names the vector: the
	 * dispatcher sees a fault of the program, not of the kernel's return.
	 */
	words = amd64_user_return_iret_words(frame);
	copy = *frame;
	copy.vector = AMD64_INT_VECTOR_GP;

	/* Takes the five words of the return as the place the fault happened. */
	copy.rip = words[AMD64_IRET_WORD_RIP];
	copy.cs = words[AMD64_IRET_WORD_CS];
	copy.rflags = words[AMD64_IRET_WORD_RFLAGS];
	copy.rsp = words[AMD64_IRET_WORD_RSP];
	copy.ss = words[AMD64_IRET_WORD_SS];

	/*
	 * Puts the frame where an entry from ring 3 puts it, over the words
	 * that were just read.  The copy is whole, so the overlap is harmless.
	 */
	rebuilt = (struct amd64_interrupt_frame *)((uintptr_t)words -
	    __builtin_offsetof(struct amd64_interrupt_frame, rip));
	*rebuilt = copy;

	/* Reports the frame the dispatcher takes over. */
	return rebuilt;
}
