/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure amd64 debug-exception policy shared with host fixtures.
 *
 * A user program may arm hardware debug points on its own addresses, and a
 * point can hit while the kernel runs: the processor holds a debug trap
 * back for one instruction after a stack-segment load, so a trap raised by
 * user code is delivered at the first instruction of the kernel's entry.
 * The kernel has no use for such a hit.  The policy answers, without
 * touching hardware, what to do with the status of a debug exception taken
 * in ring 0, what to write back to the control register when control goes
 * back to the user, whether a switch of tasks has to write the debug
 * registers, which flags the program sees in its user frame and which
 * flags the live frame takes while a tracer steps the task, and whether a
 * debug exception interrupted the debug stack itself.
 *
 * The trap flag of a user task has two owners: the program, which may set
 * it itself, and a tracer that asked for one step.  The live frame has it
 * set while either asks for it; every copy or view of the frame shows only
 * the program's.
 */

#ifndef KERN_HAL_AMD64_DEBUG_POLICY_H
#define KERN_HAL_AMD64_DEBUG_POLICY_H

#include <hal/types.h>

/* Status word: the four point bits, the detect bit, the step bit, the task-switch bit. */
#define AMD64_DEBUG_STATUS_POINTS   0x000000000000000fULL
#define AMD64_DEBUG_STATUS_STEP     0x0000000000004000ULL
#define AMD64_DEBUG_STATUS_EVENTS   0x000000000000e00fULL

/* The trap flag of the flags register. */
#define AMD64_DEBUG_RFLAGS_TF       0x0000000000000100ULL

/*
 * What to do with one debug exception taken in ring 0.
 *
 * status is what the status register is written back with: every event bit
 * cleared and the others kept.  disarm is nonzero when the control register
 * must be written zero, which a point hit asks for, so that the point does
 * not hit again in the kernel.  rflags_keep is the mask the saved flags are
 * ANDed with: it drops the trap flag when the exception was a single step.
 * spurious is nonzero when neither a point nor a step explains the
 * exception.
 */
struct amd64_debug_kernel_action {
	uint64_t status;
	int disarm;
	uint64_t rflags_keep;
	int spurious;
};

/*
 * Decides what to do with one debug exception taken in ring 0, given the
 * status register as read.  The hit is never passed on to the user.
 */
void amd64_debug_kernel_decide(uint64_t status, struct amd64_debug_kernel_action *action);

/*
 * Gives the value the control register takes when control goes back to the
 * user: the control word of a task with debug points, and zero for one
 * with none.
 */
uint64_t amd64_debug_user_control(unsigned point_count, uint64_t control);

/*
 * Tells whether a switch of tasks has to write the debug registers: when
 * this CPU still holds the points of a task (loaded), or the task that
 * arrives has points of its own.
 */
int amd64_debug_switch_loads(unsigned loaded, unsigned point_count);

/*
 * Gives the flags the program sees in its user frame: a signal handler's
 * saved frame, a forked child's, or the registers a debugger reads.  While a
 * step is asked for (single_step nonzero) and the program did not set the
 * trap flag itself (program_trap zero), the trap flag is taken out;
 * otherwise the flags are given as they are.
 */
uint64_t amd64_debug_step_program_flags(int single_step, int program_trap, uint64_t flags);

/*
 * Gives the flags the live user frame takes: the trap flag is set when a
 * step is asked for or the program set it itself, and clear when neither.
 */
uint64_t amd64_debug_step_live_flags(int single_step, int program_trap, uint64_t flags);

/*
 * Tells whether a debug exception interrupted the debug stack itself.
 *
 * rsp and rip are where the exception interrupted, base and top bound the
 * debug stack (top is the address its first push goes just below), and
 * entry is the address of the first instruction of the system-call entry.
 * That instruction is the one place the stack pointer is the user's, which
 * the user chooses: a user could name the debug stack there, and that is no
 * nesting.  Everywhere else a stack pointer inside the debug stack means a
 * second exception arrived while the first was being handled, which the
 * stack cannot hold.
 */
int amd64_debug_stack_nested(uint64_t rsp, uint64_t rip, uint64_t entry, uint64_t base, uint64_t top);

#endif
