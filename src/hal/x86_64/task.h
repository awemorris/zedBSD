/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 task context and assembly-transition contract.
 */

#ifndef KERN_HAL_AMD64_TASK_H
#define KERN_HAL_AMD64_TASK_H

#include <hal/hal.h>
#include "int.h"

/*
 * The kernel stack of each created task.  Interrupts nest on it, and a GPU
 * command submission with a shader compile reaches past 15 KiB before an
 * interrupt adds its frames, so the earlier 16 KiB overran into the memory
 * below the stack (BUG-321).
 */
#define AMD64_SYS_STACK_SIZE 32768U

struct amd64_task {
	struct amd64_task *next;
	hal_space_t space;
	int run_cpu;
	hal_cpu_id_t target_cpu;
	void *sys_stack;
	uintptr_t resume_rsp;

	/*
	 * The task's extended-state save area, and the pointer to free it
	 * with.  The area is of the layout of xstate.h.
	 */
	void *fp_area;
	void *fp_area_raw;
	void *private_data;
	uintptr_t tls;
	void *active_user_frame;
	struct amd64_interrupt_frame signal_frame[HAL_SIGNAL_NEST_MAX];

	/*
	 * The save areas of the contexts the signal handlers interrupted,
	 * HAL_SIGNAL_NEST_MAX in one block, and the pointer to free the block
	 * with.  Only a task of a user space has them.
	 */
	void *signal_fp_areas;
	void *signal_fp_areas_raw;
	uint32_t signal_token[HAL_SIGNAL_NEST_MAX];
	unsigned signal_depth;

	/*
	 * The hardware debug points this task runs with, and the control
	 * word they add up to.  A task with none never has the debug
	 * registers written on its behalf.
	 */
	struct hal_debug_point debug_points[HAL_DEBUG_POINT_MAX];
	unsigned debug_point_count;
	uint64_t debug_control;

	/*
	 * Nonzero while a tracer has asked this task to take one
	 * instruction.  The live frame then has the trap flag set, while
	 * the frames saved by a signal handler, the frame a fork copies and
	 * the registers a debugger reads show only the program's own one.
	 */
	int single_step;

	/*
	 * Nonzero when the program set the trap flag itself.  It has a
	 * meaning only while a step is asked for; with no step asked for, a
	 * trap flag in the live frame is the program's own.
	 */
	int program_trap;
};

void asm_task_dispatch(uintptr_t *save, const uintptr_t *load);
void amd64_kernel_task_entry(void);
void amd64_user_task_entry(void);
void amd64_user_frame_entry(void);
void amd64_task_returned(void) __attribute__((noreturn));
void amd64_task_finish_switch(void);
void amd64_task_enter_user_frame(void *frame);
void amd64_task_leave_user_frame(void);
struct amd64_task *amd64_task_init_cpu(int run_selftest);
void amd64_debug_load(struct amd64_task *task);
int amd64_debug_hit(uintptr_t *address, int *mode);
void amd64_debug_kernel(struct amd64_interrupt_frame *frame);
void amd64_debug_user_return(void);
void amd64_xmm_load(const void *value);
void amd64_xmm_store(void *value);
void amd64_ymm_load(const void *value);
void amd64_ymm_store(void *value);

#endif
