/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's instruction cache maintenance for riscv64.
 *
 * __clear_cache makes the instructions a program wrote into [begin, end) visible to instruction fetch.  The fence.i
 * instruction reaches only the hart that runs it, and the program may run on any hart, so the work is asked of the kernel,
 * which makes the code current on every hart.  The C library's __riscv_flush_icache is that request; this member refers to it
 * and to nothing else, and an archive member is linked only when a program refers to __clear_cache.
 *
 * Procedure referenced: The RISC-V Instruction Set Manual, Volume I, the Zifencei extension (fence.i orders the instruction
 * stream of its own hart only).  Values referenced: the name and type of the routine of the GCC manual "The GCC low-level
 * runtime library".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <sys/cachectl.h>

/*
 * An ISO C translation unit holds at least one declaration, and on a target that is not riscv64 the rest of this file is left
 * out.
 */
typedef int rt_cache_riscv64_unit;

#if defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64

/* The function of this file as the compiler calls it. */
void __clear_cache(void *begin, void *end);

/*
 * Makes the instructions written in a range visible to instruction fetch on every hart.
 */
void
__clear_cache(
	void *begin,
	void *end)
{
	int status;

	/* Asks the kernel to make the range current on every hart; the kernel treats the range as a hint and the call has nothing to report. */
	status = __riscv_flush_icache(begin, end, 0);
	(void)status;
}

#endif
