/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The si_code of a SIGFPE, chosen from what the arithmetic trap reports.
 *
 * Every architecture reports an arithmetic trap as the same HAL cause, but the
 * reason (an integer division, an overflow, or one of the floating-point
 * exceptions) is only in the architecture's own trap number and floating-point
 * status.  The HAL passes the trap number as the vector and puts the
 * floating-point status in the error code of an arithmetic trap.  The status is
 * therefore the error code of a trap whose vector selects it, and has this
 * meaning:
 *
 *   x86 vector 16 (x87 error):    (FCW << 16) | FSW
 *   x86 vector 19 (SIMD error):   MXCSR
 *   MIPS exception code 15:       FCSR
 *   ARMv7 (VFP exception):        the exception flags of the VFP
 *
 * These functions only compute; they touch no hardware, so a host test runs
 * them.  Each returns one of the FPE_ codes of <uapi/signal.h>.
 */

#ifndef KERN_KERN_FPE_CODE_H
#define KERN_KERN_FPE_CODE_H

#include <stdint.h>

int fpe_code_x86(uintptr_t vector, uintptr_t status);
int fpe_code_m68k(uintptr_t vector);
int fpe_code_mips(uintptr_t exception_code, uintptr_t status);
int fpe_code_armv7(uintptr_t status);
int fpe_code_sparcv9(uintptr_t trap_type);

#endif /* KERN_KERN_FPE_CODE_H */
