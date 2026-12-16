/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 machine-check path contract.
 */

#ifndef KERN_HAL_AMD64_MCE_H
#define KERN_HAL_AMD64_MCE_H

#include "int.h"

/*
 * Reports whether this CPU implements the machine-check exception, so that
 * CR4.MCE may be set.  Reads CPUID only, which is safe before any other CPU
 * state is set up.
 */
int amd64_mce_available(void);

/*
 * Prints one boot-log line saying what the firmware left of the machine-check
 * registers (the bank count and which banks have a nonzero MCi_CTL).  Reads
 * only; writes no machine-check register.
 */
void amd64_mce_report_boot(void);

/*
 * Handles one machine check (vector 18) taken on the current CPU, from ring
 * 3 or ring 0, on the machine-check stack.
 *
 * Prints every bank that holds an error, and stops through the HAL's fatal
 * path (which follows the kernel's panic policy).  It never returns to the
 * interrupted code: a machine check is not an exception of the program.  The
 * status registers are left as they are, so that they survive a warm reset
 * for the next boot or the firmware.
 */
void amd64_mce_handle(struct amd64_interrupt_frame *frame);

#endif
