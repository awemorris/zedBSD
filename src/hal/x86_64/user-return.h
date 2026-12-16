/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 policy for a refused return to ring 3, shared with host fixtures.
 *
 * IRETQ to ring 3 checks the return address and the selectors before it
 * changes the privilege level, so a refusal is taken in ring 0, on the
 * kernel's code segment, with the user's GS base in place.  A return address
 * outside the canonical form is a fault of the program that loaded it (it
 * can load a context it is allowed to write, such as a writable signal
 * context), not of the kernel, and the program alone must pay for it.  Where
 * the kernel keeps the saved frame out of the program's reach, the case does
 * not arise; the policy is the guard for the day it does.
 * The policy decides, from the frame the refusal left, whether the refusal
 * is that one and, if it is, builds the frame the processor would have
 * pushed had the fault been taken in ring 3.
 */

#ifndef KERN_HAL_AMD64_USER_RETURN_H
#define KERN_HAL_AMD64_USER_RETURN_H

#include <hal/types.h>
#include "int.h"

/* The architectural vector of the general-protection fault. */
#define AMD64_INT_VECTOR_GP 13

/* The words an IRETQ pops, in the order of the frame. */
#define AMD64_IRET_WORD_RIP    0
#define AMD64_IRET_WORD_CS     1
#define AMD64_IRET_WORD_RFLAGS 2
#define AMD64_IRET_WORD_RSP    3
#define AMD64_IRET_WORD_SS     4

/* The size in bytes of the five words an IRETQ pops. */
#define AMD64_IRET_FRAME_BYTES 40U

/*
 * Reports whether a 64-bit value is a canonical address (48 bits).
 */
int amd64_address_canonical(uint64_t value);

/*
 * Finds the five words of the IRETQ that faulted.
 *
 * frame is the interrupt frame a fault in ring 0 left on the kernel stack.
 * The fault was taken with the stack pointer at the first word of the IRETQ
 * frame; the processor aligned the stack down to 16 bytes, pushed its five
 * words, and the entry stub pushed the vector, the error code and the
 * registers.  The saved stack pointer of frame therefore lies at the end of
 * frame or 8 bytes above it.  Returns the address of the first word (the
 * return address), or NULL when the saved stack pointer is anywhere else.
 */
const uint64_t *amd64_user_return_iret_words(const struct amd64_interrupt_frame *frame);

/*
 * Reports whether the frame is the refusal of an IRETQ to ring 3 that the
 * kernel turns into a fault of the process.
 *
 * iretq is the address of the IRETQ that returns from an ordinary entry.
 * stack_top is the top of the kernel stack of the processor that took the
 * fault, where an ordinary entry from ring 3 pushes its frame.
 * True only for a general-protection fault with error code zero taken on
 * that instruction, whose five words end at stack_top, which hold a user
 * code segment and a user stack segment and a return address that is not
 * canonical.  A frame anywhere else is not the kernel's own: it is not
 * converted.
 */
int amd64_user_return_convertible(const struct amd64_interrupt_frame *frame, uintptr_t iretq, uintptr_t stack_top);

/*
 * Builds the frame of a general-protection fault taken in ring 3.
 *
 * frame must satisfy amd64_user_return_convertible.  The registers are the
 * program's, since the refusal came after they were restored.  The result
 * lies where the frame of an entry from ring 3 lies, above frame, and may
 * overlap it; frame is not used after the call.  Returns the new frame, or
 * NULL when the saved stack pointer of frame is not where a refusal leaves
 * it.
 */
struct amd64_interrupt_frame *amd64_user_return_rebuild(struct amd64_interrupt_frame *frame);

#endif
