/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MC68040 exception classification and the floating-point unit's
 * clean-up after an exception, as pure decisions the host tests can run.
 *
 * Values referenced: M68040 User's Manual (MC68040UM/AD), section 8.4
 * (the exception vectors and their frames), section 9.6.1 (an
 * unimplemented instruction's frame is dropped), sections 9.7.4 and
 * 9.7.5 (a busy frame has its E3 flag cleared before it is restored) and
 * section 9.8 (a floating-point exception handler must start with FSAVE,
 * and the frame's layout).
 */

#ifndef KERN_HAL_M68K_M68040_FAULT_H
#define KERN_HAL_M68K_M68040_FAULT_H

#include <hal/hal.h>
#include "defs.h"

/*
 * Tells the kernel's cause for an exception vector other than the access
 * error's, which the dispatch decodes further.  Traps 1 to 14 are illegal
 * instructions and trap 15 is a breakpoint; trap 0 is left to the caller.
 */
enum hal_trap_cause m68040_fault_cause(unsigned vector);

/*
 * Tells whether the frame of the exception carries the address of the
 * instruction that raised it (the frame's format 2 of a zero divide, CHK
 * or TRAPcc, where the frame's program counter is the next instruction).
 */
bool m68040_fault_has_insn_address(unsigned vector, unsigned format);

/*
 * Tells whether the exception leaves the floating-point unit with state
 * that the handler must save before any other floating-point instruction
 * (vectors 48 to 55, and an unimplemented floating-point instruction,
 * which is vector 11 with a format 2 frame).
 */
bool m68040_fault_fp_pending(unsigned vector, unsigned format);

/*
 * Clears the pending exception from a saved floating-point state frame
 * (M68040_FP_FRAME_MAX bytes).  Returns true when the frame is a busy one
 * that now has to be restored; false when there is nothing to restore (a
 * null or idle frame) or the frame is dropped (an unimplemented
 * instruction's, or one of a kind not known).
 */
bool m68040_fp_frame_settle(uint8_t *frame);

#endif
