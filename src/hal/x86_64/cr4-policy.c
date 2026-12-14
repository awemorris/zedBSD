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
 * CR4.OSXSAVE is deliberately absent.  The context switch saves only the
 * FXSAVE area and never programs XCR0, so a CPU running with OSXSAVE would
 * advertise AVX to user code that the kernel cannot save and restore.
 * CR4.PGE is absent as well: the BSP enables it when paging is set up.
 */
#define CR4_KERNEL_REQUIRED (AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT)

/*
 * Builds the CR4 value a CPU runs with from the allow-list of bits the
 * kernel uses, so that the firmware's leftover bits on the boot CPU (for
 * example OSXSAVE, FSGSBASE, SMEP) never differ from an application CPU.
 */
uint64_t
amd64_cr4_compose(
	uint64_t current)
{
	/* Reports only the bits the kernel needs plus the long-mode ones. */
	return (current & CR4_LONG_MODE_KEEP) | CR4_KERNEL_REQUIRED;
}
