/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 machine-check path contract.
 */

#ifndef HAL_I386_MCE_H
#define HAL_I386_MCE_H

#include "int.h"

/*
 * Makes a machine check an exception on the current CPU (sets CR4.MCE) when
 * the CPU has both the exception and the architecture (CPUID.1:EDX bits 7
 * and 14).  A 386, an early 486 or a CPU whose CPUID lacks the feature is
 * left alone: CR4 does not exist on the first two, and setting the bit
 * without the feature is a #GP.  A Pentium or a K6, which has the exception
 * alone, is left alone too: its one bus-check pin is often wired wrongly.  Without CR4.MCE a machine check
 * shuts the CPU down and resets the machine with nothing left behind
 * (BUG-890).  Called with the interrupt table loaded.
 */
void i386_mce_init_cpu(void);

/*
 * Prints one boot-log line saying what the firmware left of the machine-check
 * registers (the bank count and which banks have a nonzero MCi_CTL).  Reads
 * only; writes no machine-check register.  Called once, on the boot CPU.
 */
void i386_mce_report_boot(void);

/*
 * Handles one machine check (vector 18) taken on the current CPU.
 *
 * Prints every bank that holds an error (or the Pentium's two registers) and
 * stops through the HAL's fatal path, which follows the kernel's panic
 * policy.  It never returns to the interrupted code.  The status registers
 * are left as they are, so that they survive a warm reset.
 */
void i386_mce_handle(struct interrupt_frame *fp);

#endif
