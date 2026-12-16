/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure classification of the amd64 interrupt vectors.
 */

#include "int-class.h"
#include "defs.h"
#include "irq.h"

/* The lowest two bits of a segment selector or code-segment field: the privilege level. */
#define SELECTOR_PRIVILEGE_MASK 3U
#define SELECTOR_RING_USER      3U

/*
 * Classifies one vector taken in the code segment cs.
 */
enum amd64_int_class
amd64_int_classify(
	int vector,
	uint64_t cs)
{
	int user;

	/* Whether the interrupted code was ring 3. */
	user = (cs & SELECTOR_PRIVILEGE_MASK) == SELECTOR_RING_USER;

	/* The non-maskable interrupt is its own class in either ring. */
	if (vector == AMD64_INT_VECTOR_NMI)
		return AMD64_INT_CLASS_NMI;

	/* The machine check is its own class in either ring. */
	if (vector == AMD64_INT_VECTOR_MCE)
		return AMD64_INT_CLASS_MCE;

	/* The other architectural exceptions. */
	if (vector >= 0 && vector < AMD64_INT_EXCEPTION_COUNT)
		return AMD64_INT_CLASS_FAULT;

	/* The legacy I/O APIC vectors. */
	if (vector >= INT_IRQ_BASE && vector <= INT_IRQ_BASE + IRQ_MAX)
		return AMD64_INT_CLASS_IRQ;

	/* The message-signaled interrupt vectors. */
	if (vector >= AMD64_VECTOR_MSI_BASE &&
	    vector < AMD64_VECTOR_MSI_BASE + AMD64_VECTOR_MSI_COUNT)
		return AMD64_INT_CLASS_MSI;

	/* The locally generated APIC vectors. */
	if (vector == AMD64_VECTOR_NOTIFY)
		return AMD64_INT_CLASS_NOTIFY;
	if (vector == AMD64_VECTOR_TLB)
		return AMD64_INT_CLASS_TLB;
	if (vector == AMD64_VECTOR_ERROR)
		return AMD64_INT_CLASS_ERROR;
	if (vector == AMD64_VECTOR_SPURIOUS)
		return AMD64_INT_CLASS_SPURIOUS;

	/* A system call counts only when ring 3 made it. */
	if ((vector == INT_SYSCALL || vector == INT_SYSCALL_FAST) && user)
		return AMD64_INT_CLASS_SYSCALL;

	/* Nothing owns the vector. */
	return AMD64_INT_CLASS_UNDEFINED;
}

/*
 * Reports whether an interrupt of this class interrupting cs returns to
 * ring 3 through the user-return safe point.
 */
int
amd64_int_returns_to_user(
	enum amd64_int_class class,
	uint64_t cs)
{
	/* An interrupt that interrupted the kernel returns to the kernel. */
	if ((cs & SELECTOR_PRIVILEGE_MASK) != SELECTOR_RING_USER)
		return 0;

	/* Only the asynchronous interrupt classes run the user-return work. */
	if (class == AMD64_INT_CLASS_IRQ)
		return 1;
	if (class == AMD64_INT_CLASS_MSI)
		return 1;
	if (class == AMD64_INT_CLASS_NOTIFY)
		return 1;
	if (class == AMD64_INT_CLASS_TLB)
		return 1;
	if (class == AMD64_INT_CLASS_ERROR)
		return 1;
	if (class == AMD64_INT_CLASS_SPURIOUS)
		return 1;

	/* Exceptions, system calls and the NMI have their own user-return handling. */
	return 0;
}

/*
 * Reports whether an entry taken in cs exchanges the GS base: a copy of the
 * test the ordinary entry in trap.S makes (testb $3 on the saved code
 * segment).  Any nonzero privilege level exchanges; the CPU only produces 0
 * and 3 for the code segment of an entry, so the other values never occur.
 */
int
amd64_entry_swaps_gs(
	uint64_t cs)
{
	/* Only the privilege level of the code segment is read. */
	return (cs & SELECTOR_PRIVILEGE_MASK) != 0;
}

/*
 * Reports whether a GS base is the kernel's per-CPU state.
 */
int
amd64_gs_base_is_kernel(
	uint64_t gs_base)
{
	/*
	 * The kernel's per-CPU states are in its image, in the upper half of
	 * the address space; the only base a user program can load is zero,
	 * since no write of the base is allowed to it.
	 */
	return (int64_t)gs_base < 0;
}
