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
 * MCE is set when mce is nonzero (the CPU reports the machine-check
 * exception, CPUID.1:EDX bit 7) and never taken from current either: a
 * firmware's MCE bit is not trusted, and setting a bit the CPU lacks is a
 * #GP.
 */
uint64_t
amd64_cr4_compose(
	uint64_t current,
	int osxsave,
	int mce)
{
	uint64_t cr4;

	/* Keeps the long-mode bits and adds the bits the kernel needs. */
	cr4 = (current & CR4_LONG_MODE_KEEP) | CR4_KERNEL_REQUIRED;

	/* Adds OSXSAVE only for a kernel that manages extended state. */
	if (osxsave != 0)
		cr4 |= AMD64_CR4_OSXSAVE;

	/*
	 * Adds MCE only for a CPU that has it: with CR4.MCE clear an
	 * uncorrectable machine check shuts the CPU down and the machine
	 * resets without leaving anything behind (BUG-890).
	 */
	if (mce != 0)
		cr4 |= AMD64_CR4_MCE;

	/* Reports the CR4 value to run with. */
	return cr4;
}
