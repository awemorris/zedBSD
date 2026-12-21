/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's instruction cache maintenance for PowerPC (32 and 64 bit).
 *
 * __clear_cache makes the instructions a program wrote into [begin, end) visible to instruction fetch: it stores each data
 * cache line of the range to memory, waits, invalidates each instruction cache line of the range, waits and discards the
 * instructions already fetched.
 *
 * The range is walked in steps of 32 bytes, the smallest cache line of the processors zedBSD runs on.  A step that is no
 * larger than the real line reaches every line once or more, so a processor with larger lines only repeats work.
 *
 * The instructions are the platform's own glue, which the coding standard allows to be written in assembly.
 *
 * Procedure referenced: PowerPC User Instruction Set Architecture, Book II, the section on storage control instructions (dcbst,
 * icbi, sync, isync) and its sequence for making stored instructions executable.  Values referenced: the name and type of the
 * routine of the GCC manual "The GCC low-level runtime library".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * An ISO C translation unit holds at least one declaration, and on a target that is not PowerPC the rest of this file is left
 * out.
 */
typedef int rt_cache_ppc_unit;

#if defined(__powerpc__) || defined(__PPC__)

/* The step of the walk over the range: the smallest cache line of the supported processors, in bytes. */
#define CACHE_STEP 32U

/* The function of this file as the compiler calls it. */
void __clear_cache(void *begin, void *end);

/*
 * Makes the instructions written in a range visible to instruction fetch.
 */
void
__clear_cache(
	void *begin,
	void *end)
{
	uintptr_t first;
	uintptr_t last;
	uintptr_t address;

	/* An empty range has nothing to make visible. */
	first = (uintptr_t)begin;
	last = (uintptr_t)end;
	if (first >= last)
		return;

	/* Stores every data cache line of the range to memory. */
	for (address = first & ~(uintptr_t)(CACHE_STEP - 1U);
	     address < last;
	     address += CACHE_STEP)
		__asm__ volatile("dcbst 0,%0" : : "r"(address) : "memory");

	/* Waits for the stores to reach memory. */
	__asm__ volatile("sync" : : : "memory");

	/* Invalidates every instruction cache line of the range. */
	for (address = first & ~(uintptr_t)(CACHE_STEP - 1U);
	     address < last;
	     address += CACHE_STEP)
		__asm__ volatile("icbi 0,%0" : : "r"(address) : "memory");

	/* Waits for the invalidation, and discards the instructions the processor has already fetched. */
	__asm__ volatile("sync" : : : "memory");
	__asm__ volatile("isync" : : : "memory");
}

#endif
