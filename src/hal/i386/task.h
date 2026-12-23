/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The private i386 task-context and signal-frame contract.
 */

#ifndef HAL_I386_TASK_H
#define HAL_I386_TASK_H

#include <hal/hal.h>
#include "asm.h"
#include "int.h"

/*
 * exec traverses overlay -> UFS -> loop -> FAT -> buffered disk I/O while
 * retaining syscall and pathname frames.  Eight KiB leaves no room for a
 * timer interrupt on that path; reserve sixteen KiB as on amd64.
 */
#define SYS_STACK_SIZE 16384U

struct task_resume_frame {
	uint32_t gs, fs, es, ds;
	uint32_t edi, esi, ebp, discarded_esp, ebx, edx, ecx, eax;
	uint32_t eflags;
	uint32_t ret_eip;
	union {
		struct {
			uint32_t eip, cs, eflags, return_eip, param;
		} sys;
		struct {
			uint32_t eip, cs, eflags, esp, ss;
		} user;
	} initial;
};

struct task_info {
	struct task_info *next;
	hal_space_t space;
	int run_cpu;
	hal_cpu_id_t target_cpu;
	void *sys_stack;
	unsigned owns_stack;
	struct task_resume_frame *resume_esp;
	uint8_t fpregs[512] __attribute__((aligned(16)));
	void *private_data;
	uintptr_t tls;
	void *active_user_frame;
	struct interrupt_frame signal_frame[HAL_SIGNAL_NEST_MAX];
	uint8_t signal_fpregs[HAL_SIGNAL_NEST_MAX][512]
	    __attribute__((aligned(16)));
	uint32_t signal_token[HAL_SIGNAL_NEST_MAX];
	unsigned signal_depth;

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

void i386_task_init(void);
void i386_task_init_secondary(hal_cpu_id_t, uintptr_t);
void asm_task_entrypoint(void);
void asm_task_dispatch(struct task_resume_frame **save, struct task_resume_frame **load);
void i386_task_enter_user_frame(void *);
void i386_task_leave_user_frame(void);
uint32_t i386_task_program_flags(const struct task_info *task, uint32_t flags);
void i386_task_set_program_trap(struct task_info *task, struct interrupt_frame *frame, int trap);

#endif
