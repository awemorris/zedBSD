/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure x86 machine-check policy.
 */

#include "mce-policy.h"

/* Each bank owns four consecutive MSRs: CTL, STATUS, ADDR, MISC. */
#define MCE_BANK_STRIDE 4U

/*
 * Reports whether the CPU implements the machine-check exception.
 */
int
x86_mce_cpuid_has_mce(
	uint32_t edx)
{
	/* Reads the MCE feature bit. */
	if ((edx & X86_MCE_CPUID_MCE) != 0U)
		return 1;
	return 0;
}

/*
 * Reports whether the CPU implements the machine-check architecture.
 */
int
x86_mce_cpuid_has_mca(
	uint32_t edx)
{
	/* Reads the MCA feature bit. */
	if ((edx & X86_MCE_CPUID_MCA) != 0U)
		return 1;
	return 0;
}

/*
 * Reports how many banks to read.
 */
uint32_t
x86_mce_bank_count(
	uint64_t mcg_cap)
{
	uint32_t count;

	/* Takes the count from the low byte. */
	count = (uint32_t)(mcg_cap & X86_MCG_CAP_COUNT);

	/* Bounds a count no CPU has. */
	if (count > X86_MCE_BANK_LIMIT)
		count = X86_MCE_BANK_LIMIT;

	/* Reports the count to read. */
	return count;
}

/*
 * Reports the MSR number of one field of one bank.
 */
uint32_t
x86_mce_bank_msr(
	uint32_t bank,
	enum x86_mce_bank_field field)
{
	/* Places the field in the bank's group of four registers. */
	return X86_MSR_MC_BASE + bank * MCE_BANK_STRIDE + (uint32_t)field;
}

/*
 * Reports whether a bank's status holds an error.
 */
int
x86_mce_status_valid(
	uint64_t status)
{
	/* Reads VAL. */
	if ((status & X86_MCI_STATUS_VAL) != 0U)
		return 1;
	return 0;
}

/*
 * Reports whether MCi_ADDR holds an address.
 */
int
x86_mce_status_has_addr(
	uint64_t status)
{
	/* Reads ADDRV; a status without VAL says nothing. */
	if ((status & X86_MCI_STATUS_VAL) == 0U)
		return 0;
	if ((status & X86_MCI_STATUS_ADDRV) != 0U)
		return 1;
	return 0;
}

/*
 * Reports whether MCi_MISC holds data.
 */
int
x86_mce_status_has_misc(
	uint64_t status)
{
	/* Reads MISCV; a status without VAL says nothing. */
	if ((status & X86_MCI_STATUS_VAL) == 0U)
		return 0;
	if ((status & X86_MCI_STATUS_MISCV) != 0U)
		return 1;
	return 0;
}

/*
 * Reports whether an error is uncorrected.
 */
int
x86_mce_status_uncorrected(
	uint64_t status)
{
	/* A status without VAL holds no error. */
	if ((status & X86_MCI_STATUS_VAL) == 0U)
		return 0;

	/* Reads UC and PCC. */
	if ((status & (X86_MCI_STATUS_UC | X86_MCI_STATUS_PCC)) != 0U)
		return 1;
	return 0;
}

/*
 * Returns cr4 with CR4.MCE set for a CPU that implements it.
 */
uint64_t
x86_mce_cr4(
	uint64_t cr4,
	uint32_t edx)
{
	/* Leaves a CPU without the exception alone: the bit would be a #GP. */
	if (!x86_mce_cpuid_has_mce(edx))
		return cr4;

	/* Leaves a CPU without the architecture alone: its one pin is often miswired. */
	if (!x86_mce_cpuid_has_mca(edx))
		return cr4;

	/* Makes a machine check an exception. */
	return cr4 | X86_CR4_MCE;
}
