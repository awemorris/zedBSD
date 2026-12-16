/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure x86 machine-check policy shared by the amd64 and i386 HALs and by
 * host fixtures.
 *
 * It answers, without touching hardware, which machine-check registers a
 * CPU has (from CPUID), how many banks to read, where each bank's registers
 * are, and which parts of a bank's status word mean something.  Reading the
 * registers and printing them is the HAL's (mce.c of each architecture).
 */

#ifndef KERN_HAL_X86_MCE_POLICY_H
#define KERN_HAL_X86_MCE_POLICY_H

#include <hal/types.h>

/* CPUID.1:EDX bits: the machine-check exception (CR4.MCE) and the architecture (MCG_CAP and the banks). */
#define X86_MCE_CPUID_MCE   (1U << 7)
#define X86_MCE_CPUID_MCA   (1U << 14)

/* CR4.MCE, the bit that makes a machine check an exception instead of a shutdown. */
#define X86_CR4_MCE         ((uint64_t)1U << 6)

/* The machine-check MSRs of the architecture (CPUID.1:EDX bit 14). */
#define X86_MSR_MCG_CAP     0x179U
#define X86_MSR_MCG_STATUS  0x17aU
#define X86_MSR_MCG_CTL     0x17bU
#define X86_MSR_MC_BASE     0x400U

/* The Pentium's two machine-check MSRs (CPUID.1:EDX bit 7 without bit 14). */
#define X86_MSR_P5_MC_ADDR  0x0U
#define X86_MSR_P5_MC_TYPE  0x1U

/* MCG_CAP: the bank count is in the low byte, and bit 8 says MCG_CTL exists. */
#define X86_MCG_CAP_COUNT   0xffU
#define X86_MCG_CAP_CTL_P   ((uint64_t)1U << 8)

/* MCG_STATUS: the restart IP is valid, the error IP is valid, a machine check is in progress. */
#define X86_MCG_STATUS_RIPV ((uint64_t)1U << 0)
#define X86_MCG_STATUS_EIPV ((uint64_t)1U << 1)
#define X86_MCG_STATUS_MCIP ((uint64_t)1U << 2)

/* MCi_STATUS: the bits the report uses. */
#define X86_MCI_STATUS_PCC  ((uint64_t)1U << 57)
#define X86_MCI_STATUS_ADDRV ((uint64_t)1U << 58)
#define X86_MCI_STATUS_MISCV ((uint64_t)1U << 59)
#define X86_MCI_STATUS_EN   ((uint64_t)1U << 60)
#define X86_MCI_STATUS_UC   ((uint64_t)1U << 61)
#define X86_MCI_STATUS_OVER ((uint64_t)1U << 62)
#define X86_MCI_STATUS_VAL  ((uint64_t)1U << 63)

/*
 * The most banks the report reads, whatever MCG_CAP says.  A CPU has at most
 * 32 in practice; the bound keeps a garbage count (a hypervisor's) from
 * running the MSR reads off the end of the machine-check MSR range.
 */
#define X86_MCE_BANK_LIMIT  32U

/* The fields of one bank a report may read. */
enum x86_mce_bank_field {
	X86_MCE_BANK_CTL = 0,
	X86_MCE_BANK_STATUS,
	X86_MCE_BANK_ADDR,
	X86_MCE_BANK_MISC
};

/*
 * Reports whether the CPU implements the machine-check exception, from
 * CPUID.1:EDX.  Setting CR4.MCE on a CPU that does not is a #GP.
 */
int x86_mce_cpuid_has_mce(uint32_t edx);

/*
 * Reports whether the CPU implements the machine-check architecture, from
 * CPUID.1:EDX: MCG_CAP, MCG_STATUS and the banks exist.
 */
int x86_mce_cpuid_has_mca(uint32_t edx);

/*
 * Reports how many banks to read: the count in MCG_CAP, at most
 * X86_MCE_BANK_LIMIT.
 */
uint32_t x86_mce_bank_count(uint64_t mcg_cap);

/*
 * Reports the MSR number of one field of bank, which is below the count
 * x86_mce_bank_count() gave.
 */
uint32_t x86_mce_bank_msr(uint32_t bank, enum x86_mce_bank_field field);

/*
 * Reports whether a bank's status holds an error (VAL).  Only such a bank
 * is printed.
 */
int x86_mce_status_valid(uint64_t status);

/* Reports whether the bank's address register (MCi_ADDR) holds an address (ADDRV). */
int x86_mce_status_has_addr(uint64_t status);

/* Reports whether the bank's miscellaneous register (MCi_MISC) holds data (MISCV). */
int x86_mce_status_has_misc(uint64_t status);

/*
 * Reports whether an error is uncorrected: UC, or the processor context may
 * be corrupt (PCC).
 */
int x86_mce_status_uncorrected(uint64_t status);

/*
 * Returns cr4 with CR4.MCE set when the CPU implements both the machine-check
 * exception and the machine-check architecture (edx is CPUID.1:EDX), and cr4
 * unchanged otherwise.
 *
 * A CPU with the exception but without the architecture (a Pentium, a K6)
 * reports a bus-check pin that boards often wire wrongly, so a machine check
 * enabled there can stop a machine that has always run.  It is left as it
 * is.  This is the i386 rule; the amd64 HAL builds CR4 in amd64_cr4_compose().
 */
uint64_t x86_mce_cr4(uint64_t cr4, uint32_t edx);

#endif
