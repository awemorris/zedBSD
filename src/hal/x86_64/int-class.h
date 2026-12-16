/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 interrupt-vector classification shared with host fixtures.
 */

#ifndef KERN_HAL_AMD64_INT_CLASS_H
#define KERN_HAL_AMD64_INT_CLASS_H

#include <hal/types.h>

/* The architectural vector of the non-maskable interrupt. */
#define AMD64_INT_VECTOR_NMI   2

/* The architectural vector of the machine check. */
#define AMD64_INT_VECTOR_MCE   18

/* How many vectors the processor reserves for exceptions. */
#define AMD64_INT_EXCEPTION_COUNT 32

/*
 * Who owns one interrupt vector.
 *
 * NMI is vector 2 alone; it is never a FAULT and never returns to user mode
 * through the user-return path, whatever ring it interrupted.  MCE is vector
 * 18 alone, the same way: a machine check is not an exception of the
 * program, and it stops the machine.  FAULT is the other exception vectors.  IRQ, MSI, NOTIFY, TLB, ERROR and SPURIOUS are
 * asynchronous interrupts.  SYSCALL is a system call from ring 3.  UNDEFINED
 * is everything else, including a system-call vector taken from ring 0.
 */
enum amd64_int_class {
	AMD64_INT_CLASS_NMI = 0,
	AMD64_INT_CLASS_FAULT,
	AMD64_INT_CLASS_IRQ,
	AMD64_INT_CLASS_MSI,
	AMD64_INT_CLASS_NOTIFY,
	AMD64_INT_CLASS_TLB,
	AMD64_INT_CLASS_ERROR,
	AMD64_INT_CLASS_SPURIOUS,
	AMD64_INT_CLASS_SYSCALL,
	AMD64_INT_CLASS_UNDEFINED,
	AMD64_INT_CLASS_MCE
};

/*
 * Classifies one vector taken in the code segment cs.
 *
 * vector is the frame's vector as an int (a value outside 0 to 255, such as
 * the marker of an undefined entry, is UNDEFINED).  Only the privilege level
 * of cs (its low two bits) is read.
 */
enum amd64_int_class amd64_int_classify(int vector, uint64_t cs);

/*
 * Reports whether an interrupt of this class interrupting cs returns to
 * ring 3 through the user-return safe point.
 *
 * True only for the asynchronous classes IRQ, MSI, NOTIFY, TLB, ERROR and
 * SPURIOUS taken from ring 3.  NMI is false: it must not run the kernel's
 * user-return work.
 */
int amd64_int_returns_to_user(enum amd64_int_class class, uint64_t cs);

/*
 * Reports whether an ordinary entry taken in the code segment cs runs SWAPGS.
 *
 * A copy of the test in the assembly of the entry (testb $3 on the saved
 * code segment): an entry from ring 3 runs with the user's GS base, so the
 * stubs run SWAPGS exactly when the privilege level of cs (its low two bits)
 * is nonzero.  An NMI, a double fault, a machine check or a debug
 * exception may arrive between SWAPGS and the user return where cs says
 * nothing about GS, and they decide by amd64_gs_base_is_kernel instead.
 */
int amd64_entry_swaps_gs(uint64_t cs);

/*
 * Reports whether a GS base value is the kernel's per-CPU state rather than
 * the user's.  The kernel's states lie in the upper half of the address
 * space (the sign bit set); the user's GS base is always zero.  Relies on
 * CR4.FSGSBASE staying clear so that a user program cannot make a base.
 */
int amd64_gs_base_is_kernel(uint64_t gs_base);

#endif
