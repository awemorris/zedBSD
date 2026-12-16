/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy helper that decides the CR4 value every amd64 CPU runs with.
 */

#include "cr4-policy.h"

/*
 * Long mode forbids clearing these while paging is on: PAE, and LA57 which
 * cannot change at all.  They are carried over from the current CR4.
 */
#define CR4_LONG_MODE_KEEP (AMD64_CR4_PAE | AMD64_CR4_LA57)

/*
 * The bits the kernel needs on every CPU: FXSAVE and SSE exception support.
 * CR4.OSXSAVE is added only when the caller says the kernel saves extended
 * state with XSAVE and programs XCR0; otherwise a CPU running with OSXSAVE
 * would advertise AVX to user code that the kernel cannot save and restore.
 * CR4.PGE is absent as well: the BSP enables it when paging is set up.
 */
#define CR4_KERNEL_REQUIRED (AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT)

/*
 * Builds the CR4 value a CPU runs with from the allow-list of bits the
 * kernel uses, so that the firmware's leftover bits on the boot CPU (for
 * example OSXSAVE, FSGSBASE, SMEP) never differ from an application CPU.
 * OSXSAVE is set when osxsave is nonzero and never taken from current.
 *
 * FSGSBASE must stay out: it lets ring 3 write its own GS base with WRGSBASE,
 * and the entry paths take a GS base with the sign bit set for the kernel's
 * (amd64_gs_base_is_kernel), which a user program must not be able to make.
 */
uint64_t
amd64_cr4_compose(
	uint64_t current,
	int osxsave)
{
	uint64_t cr4;

	/* Keeps the long-mode bits and adds the bits the kernel needs. */
	cr4 = (current & CR4_LONG_MODE_KEEP) | CR4_KERNEL_REQUIRED;

	/* Adds OSXSAVE only for a kernel that manages extended state. */
	if (osxsave != 0)
		cr4 |= AMD64_CR4_OSXSAVE;

	/* Reports the CR4 value to run with. */
	return cr4;
}

/*
 * Returns the CR4 value with the machine-check exception enabled.
 *
 * This is a second step, after amd64_cr4_compose(): CR4.MCE is added once
 * the interrupt table, which holds the machine-check gate and its stack, is
 * loaded, so that no CPU takes a machine check through a table that is not
 * the kernel's.  The compose step never lets the firmware's MCE bit through,
 * so every CPU ends with the same CR4.  Setting a bit the CPU lacks is a #GP,
 * hence mce.  With CR4.MCE clear an uncorrectable machine check shuts the CPU
 * down and the machine resets without leaving anything behind.
 */
uint64_t
amd64_cr4_with_mce(
	uint64_t current,
	int mce)
{
	/* Leaves CR4 alone for a CPU without the exception. */
	if (mce == 0)
		return current;

	/* Adds the bit and nothing else. */
	return current | AMD64_CR4_MCE;
}
