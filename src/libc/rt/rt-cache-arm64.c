/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's instruction cache maintenance for arm64.
 *
 * __clear_cache makes the instructions a program wrote into [begin, end) visible to instruction fetch: it cleans each data
 * cache line of the range to the point of unification, waits, invalidates each instruction cache line of the range, waits and
 * flushes the pipeline.  The line sizes come from CTR_EL0, which the kernel lets a program read; the data loop and
 * the instruction loop each use their own line size.
 *
 * The instructions are the platform's own glue, which the coding standard allows to be written in assembly.
 *
 * Procedure referenced: Arm Architecture Reference Manual for A-profile, the sections on CTR_EL0 (DminLine and IminLine are
 * the base-2 logarithms of the line sizes in words) and on cache maintenance by virtual address (DC CVAU, IC IVAU, DSB ISH,
 * ISB).  Values referenced: the name and type of the routine of the GCC manual "The GCC low-level runtime library".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * An ISO C translation unit holds at least one declaration, and on a target that is not arm64 the rest of this file is left
 * out.
 */
typedef int rt_cache_arm64_unit;

#if defined(__aarch64__)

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
	uint64_t ctr;
	uintptr_t first;
	uintptr_t last;
	uintptr_t address;
	size_t data_line;
	size_t instruction_line;

	/* An empty range has nothing to make visible. */
	first = (uintptr_t)begin;
	last = (uintptr_t)end;
	if (first >= last)
		return;

	/* Reads the sizes of the smallest data cache line and instruction cache line, which CTR_EL0 gives as the log of a count of words. */
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	data_line = (size_t)4 << ((ctr >> 16) & 15);
	instruction_line = (size_t)4 << (ctr & 15);

	/* Cleans every data cache line of the range to the point of unification, so the instruction side can see the new bytes. */
	for (address = first & ~((uintptr_t)data_line - 1);
	     address < last;
	     address += data_line)
		__asm__ volatile("dc cvau, %0" : : "r"(address) : "memory");

	/* Waits for the cleaning to finish. */
	__asm__ volatile("dsb ish" : : : "memory");

	/* Invalidates every instruction cache line of the range. */
	for (address = first & ~((uintptr_t)instruction_line - 1);
	     address < last;
	     address += instruction_line)
		__asm__ volatile("ic ivau, %0" : : "r"(address) : "memory");

	/* Waits for the invalidation, and discards the instructions the pipeline has already fetched. */
	__asm__ volatile("dsb ish" : : : "memory");
	__asm__ volatile("isb" : : : "memory");
}

#endif
