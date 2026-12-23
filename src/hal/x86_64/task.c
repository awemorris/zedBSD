/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The amd64 opaque task contexts and context-switch bookkeeping.
 */

#include <hal/hal.h>
#include "task.h"
#include "bsp.h"
#include "defs.h"
#include "asm.h"
#include "debug-policy.h"
#include "descriptor.h"
#include "int.h"
#include "irq.h"
#include "percpu.h"
#include "space.h"
#include "xstate.h"
#include "debug-log.h"

/*
 * The task running on this CPU, read in one GS-relative load by
 * hal_task_get_current().  Loading the per-CPU state pointer and then its
 * field is two loads, and a caller preempted and moved to another CPU
 * between them reads the old CPU's task: another thread's.  A fork did,
 * and gave its child another thread's page-fault frame (BUG-082).  The
 * two places that switch the running task write the field directly, with
 * interrupts off.
 */
#define current_task ((struct amd64_task *)hal_task_get_current())

/*
 * The direction flag of the flags register.  A signal handler starts with it
 * clear.
 */
#define AMD64_RFLAGS_DIRECTION		0x0000000000000400ULL

/*
 * The byte a kernel stack is filled with before its task first runs.  The
 * lowest byte that no longer holds it marks how deep the stack has grown,
 * because nothing else writes to a task's own stack.
 */
#define AMD64_STACK_FILL_BYTE 0xa5U
#define AMD64_STACK_FILL_WORD 0xa5a5a5a5a5a5a5a5ULL

/*
 * The lowest bytes of a kernel stack, which a task must never reach.  A
 * stack that grows past its bottom faults on the unmapped guard below it;
 * a task found at a switch to have written here was within a few frames
 * of that, and stops the kernel too.
 */
#define AMD64_STACK_GUARD_BYTES 128U

_Static_assert(AMD64_SYS_STACK_SIZE == AMD64_STACK_SIZE,
    "a task's kernel stack fills the stack part of its window slot");

static struct amd64_task *task_list;
static uint32_t task_count;
static size_t task_stack_bytes;

/*
 * The deepest kernel stack use measured so far, in bytes, over every task
 * destroyed since boot.  It only grows, by a compare-and-exchange, so each
 * new record is reported once; zero means no task has been measured.
 */
static size_t task_stack_high_water;

static hal_task_t xmm_selftest_main;
static hal_task_t xmm_selftest_task;
static volatile unsigned xmm_selftest_stage;
static hal_task_t ymm_selftest_main;
static hal_task_t ymm_selftest_task;
static volatile unsigned ymm_selftest_stage;
static volatile unsigned initial_task_claimed;
static volatile unsigned task_registry_lock;
static const uint8_t xmm_main_pattern[16] = {
	0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
	0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01
};
static const uint8_t xmm_task_pattern[16] = {
	0xa5, 0x5a, 0xc3, 0x3c, 0x96, 0x69, 0xf0, 0x0f,
	0x12, 0x21, 0x34, 0x43, 0x56, 0x65, 0x78, 0x87
};

/*
 * Each pattern fills all 256 bits of ymm0, and its upper 128 bits differ from
 * its lower ones, so a save that kept only the XMM half cannot match.
 */
static const uint8_t ymm_main_pattern[32] = {
	0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
	0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01,
	0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78,
	0x87, 0x96, 0xa5, 0xb4, 0xc3, 0xd2, 0xe1, 0xf0
};
static const uint8_t ymm_task_pattern[32] = {
	0xa5, 0x5a, 0xc3, 0x3c, 0x96, 0x69, 0xf0, 0x0f,
	0x12, 0x21, 0x34, 0x43, 0x56, 0x65, 0x78, 0x87,
	0x81, 0x18, 0x72, 0x27, 0x63, 0x36, 0x54, 0x45,
	0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10
};

static int amd64_user_address_valid(uint64_t value);
static int xmm_equal(const uint8_t *left, const uint8_t *right);
static void xmm_selftest_entry(void *argument);
static void xmm_context_selftest(void);
static int ymm_equal(const uint8_t *left, const uint8_t *right);
static void ymm_selftest_entry(void *argument);
static void ymm_context_selftest(void);
static void task_free_fp_areas(struct amd64_task *task);
static void task_fp_wait_off_cpu(struct amd64_task *task);
static void task_fp_read(struct amd64_task *task, uint8_t *copy);
static uint8_t *task_fp_write_begin(struct amd64_task *task, bool *enabled);
static void task_fp_write_end(struct amd64_task *task, uint8_t *area, bool enabled);
static void tasklist_add(struct amd64_task *task);
static void tasklist_del(struct amd64_task *task);
static void build_initial_stack(struct amd64_task *task, void (*start)(void *), void *argument, void *user_stack);
static int task_stack_guard_intact(const struct amd64_task *task);
static size_t task_stack_depth(const struct amd64_task *task);
static void task_stack_record_depth(const struct amd64_task *task);
static uint64_t task_program_flags(const struct amd64_task *task, uint64_t flags);
static void task_copy_step_flags(struct amd64_interrupt_frame *copy, const struct amd64_task *task);
static void task_set_program_trap(struct amd64_task *task, struct amd64_interrupt_frame *frame, int trap);

/*
 * Initializes task state for the current CPU.
 */
struct amd64_task *
amd64_task_init_cpu(
	int run_selftest)
{
	const struct amd64_xstate_layout *layout;
	struct amd64_task *task;
	hal_cpu_id_t cpu;

	/* Resolves the current CPU before inspecting its task state. */
	cpu = hal_cpu_current();

	/* Prevents a second initial-task installation on this CPU. */
	if (current_task != NULL)
		HAL_FATAL("amd64 initial task created twice on one CPU");

	/* Allocates the initial task record. */
	task = kernel_alloc(sizeof(*task));
	if (task == NULL)
		return NULL;

	/* Initializes the task as a running system-space context. */
	hal_memset(task, 0, sizeof(*task));
	task->space = HAL_SPACE_SYS;
	task->run_cpu = (int)cpu;
	task->target_cpu = cpu;

	/* Allocates the save area, which starts as the initial image. */
	task->fp_area = amd64_xstate_area_alloc(1U, &task->fp_area_raw);
	if (task->fp_area == NULL) {
		kernel_free(task);
		return NULL;
	}

	/* Puts this CPU in the initial state, as the first XRSTOR of the area. */
	amd64_xstate_restore(task->fp_area);

	/* Publishes the task as this CPU's running task. */
	tasklist_add(task);
	amd64_percpu_current()->running_task = task;

	/* Verifies FP context switching only on the first CPU. */
	if (run_selftest) {
		xmm_context_selftest();

		/* Reads whether the processor was given the upper register halves. */
		layout = amd64_xstate_get_layout();

		/* Verifies the upper register halves where AVX is enabled. */
		if ((layout->xcr0 & AMD64_XFEATURE_AVX) != 0U)
			ymm_context_selftest();
	}

	/* Reports the published initial task. */
	return task;
}

/*
 * Wraps the calling CPU's current context as that CPU's initial task.
 * The first CPU to arrive runs the context self-test; every CPU starts
 * its task from the initial image the boot CPU made.
 */
hal_task_t
hal_task_create_for_init_context(
	void)
{
	unsigned previous;

	/* Claims the self-test role exactly once across all CPUs. */
	previous = __atomic_exchange_n(
		&initial_task_claimed,
		1U,
		__ATOMIC_ACQ_REL);

	/* Establishes this CPU's initial task. */
	return amd64_task_init_cpu(previous == 0U);
}

/*
 * Creates an inactive amd64 task context.
 */
hal_task_t
hal_task_create(
	hal_space_t space,
	void (*start)(void *),
	void *argument,
	void *user_stack_pointer)
{
	struct amd64_task *task;
	int error;

	/* Validates the entry point and system-versus-user stack convention. */
	if (start == NULL ||
	    ((space == HAL_SPACE_SYS) != (user_stack_pointer == NULL)))
		return NULL;

	/*
	 * Requires a user entry point the processor can return to.  The stack
	 * is not checked: the stack a fork copies is the program's own, and it
	 * may hold any value.
	 */
	if (space != HAL_SPACE_SYS &&
	    !amd64_user_address_valid((uint64_t)(uintptr_t)start))
		return NULL;

	/* Allocates the task record. */
	task = kernel_alloc(sizeof(*task));
	if (task == NULL)
		return NULL;
	hal_memset(task, 0, sizeof(*task));

	/* Allocates the task's own save area. */
	task->fp_area = amd64_xstate_area_alloc(1U, &task->fp_area_raw);
	if (task->fp_area == NULL) {
		kernel_free(task);
		return NULL;
	}

	/* Allocates the signal areas, which only a user task has. */
	if (space != HAL_SPACE_SYS) {
		task->signal_fp_areas = amd64_xstate_area_alloc(
			HAL_SIGNAL_NEST_MAX,
			&task->signal_fp_areas_raw);
		if (task->signal_fp_areas == NULL) {
			task_free_fp_areas(task);
			kernel_free(task);
			return NULL;
		}
	}

	/*
	 * Maps the separately owned kernel stack in the kernel stack window,
	 * page by page, above an unmapped guard.
	 */
	error = amd64_stack_map(&task->sys_stack);
	if (error != HAL_OK) {
		task_free_fp_areas(task);
		kernel_free(task);
		return NULL;
	}

	/* Fills the stack so that its guard and its deepest use can be read later. */
	hal_memset(task->sys_stack, (int)AMD64_STACK_FILL_BYTE, AMD64_SYS_STACK_SIZE);

	/* Initializes the inactive execution context. */
	task->space = space;
	task->run_cpu = -1;
	task->target_cpu = hal_cpu_current();
	build_initial_stack(task, start, argument, user_stack_pointer);
	tasklist_add(task);

	/* Returns the registered inactive task. */
	return task;
}

/*
 * Registers the current user-return frame with its task.
 */
void
amd64_task_enter_user_frame(
	void *frame)
{
	/* Publishes the frame only when this CPU has a current task. */
	if (current_task != NULL)
		current_task->active_user_frame = frame;
}

/*
 * Withdraws the current user-return frame from its task.
 */
void
amd64_task_leave_user_frame(
	void)
{
	/* Clears the frame only when this CPU has a current task. */
	if (current_task != NULL)
		current_task->active_user_frame = NULL;
}

/*
 * Forks the current user task and interrupt frame.
 */
hal_task_t
hal_task_fork_current(
	hal_space_t child_space,
	intptr_t child_result)
{
	struct amd64_interrupt_frame *source;
	struct amd64_interrupt_frame *copy;
	struct amd64_task *child;
	uintptr_t *resume;
	void *child_area;
	void *parent_area;
	unsigned depth;

	/* Requires an active user frame and a user child address space. */
	if (current_task == NULL ||
	    child_space == HAL_SPACE_SYS ||
	    current_task->active_user_frame == NULL)
		return NULL;

	/* Requires the active frame to return to ring three. */
	source = current_task->active_user_frame;
	if ((source->cs & 3U) != 3U)
		return NULL;

	/* Creates the child with the parent's user entry and stack. */
	child = hal_task_create(
		child_space,
		(void (*)(void *))source->rip,
		NULL,
		(void *)(uintptr_t)source->rsp);
	if (child == NULL)
		return NULL;

	/* Builds a resume prefix immediately below the copied user frame. */
	resume = (uintptr_t *)((uintptr_t)child->sys_stack +
	    AMD64_SYS_STACK_SIZE - sizeof(*source) - 8U * sizeof(uintptr_t));
	hal_memset(resume, 0, 8U * sizeof(uintptr_t));

	/* Interrupts stay off until the frame entry stub has released the departed task. */
	resume[6] = 0x2U;
	resume[7] = (uintptr_t)amd64_user_frame_entry;
	copy = (struct amd64_interrupt_frame *)(resume + 8);
	*copy = *source;

	/*
	 * A step a tracer asked of the parent is not asked of the child,
	 * which would end on the trap with no tracer to take it.  The child
	 * keeps the program's own trap flag.
	 */
	task_copy_step_flags(copy, current_task);
	child->single_step = 0;
	child->program_trap = 0;

	copy->rax = (uint64_t)child_result;
	child->resume_rsp = (uintptr_t)resume;
	child->tls = current_task->tls;

	/* Saves the live parent FP image before copying it to the child. */
	amd64_xstate_save(current_task->fp_area);
	amd64_xstate_copy(child->fp_area, current_task->fp_area);

	/*
	 * Copies the contexts saved by the signal handlers the parent is
	 * inside.  A fork in a handler leaves the child in the same handler,
	 * and its return from it restores the context of the copy.
	 */
	for (depth = 0; depth < current_task->signal_depth; depth++) {
		child->signal_frame[depth] = current_task->signal_frame[depth];
		child_area = amd64_xstate_area_at(child->signal_fp_areas, depth);
		parent_area = amd64_xstate_area_at(current_task->signal_fp_areas, depth);
		amd64_xstate_copy(child_area, parent_area);
		child->signal_token[depth] = current_task->signal_token[depth];
	}

	/* The child is as many handlers deep as the parent. */
	child->signal_depth = current_task->signal_depth;

	/* Returns the complete child context. */
	return child;
}

/*
 * Validates an in-place user exec transition.
 */
int
hal_task_exec_validate(
	hal_space_t new_space,
	uintptr_t entry,
	uintptr_t user_stack_pointer)
{
	/* Requires a current task. */
	if (current_task == NULL)
		return -1;

	/* Requires a non-system destination address space. */
	if (new_space == HAL_SPACE_SYS)
		return -1;

	/* Requires an active user-return frame. */
	if (current_task->active_user_frame == NULL)
		return -1;

	/* Requires nonzero user entry and stack addresses. */
	if (entry == 0 || user_stack_pointer == 0)
		return -1;

	/* Requires an entry and a stack in the user half of the address space. */
	if (!amd64_user_address_valid(entry) ||
	    !amd64_user_address_valid(user_stack_pointer))
		return -1;

	/* Reports a valid user exec transition. */
	return 0;
}

/*
 * Replaces the current user execution context.
 */
int
hal_task_exec_current(
	hal_space_t new_space,
	uintptr_t entry,
	uintptr_t user_stack_pointer)
{
	struct amd64_interrupt_frame *frame;
	uint64_t code_segment;
	uint64_t stack_segment;
	uint64_t flags;
	int error;

	/* Validates the complete exec transition before mutation. */
	error = hal_task_exec_validate(new_space, entry, user_stack_pointer);
	if (error != 0)
		return -1;

	/* Rebuilds the active frame for a clean ring-three entry. */
	frame = current_task->active_user_frame;
	code_segment = SEG_USER_CODE | 3U;
	stack_segment = SEG_USER_DATA | 3U;
	flags = 0x202U;
	hal_memset(frame, 0, sizeof(*frame));
	frame->rip = entry;
	frame->cs = code_segment;
	frame->rflags = flags;
	frame->rsp = user_stack_pointer;
	frame->ss = stack_segment;

	/* Resets task metadata and the architectural TLS base. */
	current_task->space = new_space;
	current_task->tls = 0;
	asm_write_msr(AMD64_MSR_FS_BASE, 0);
	current_task->signal_depth = 0;

	/* The rebuilt frame has no trap flag, and no step is asked of the new image. */
	current_task->single_step = 0;
	current_task->program_trap = 0;

	/*
	 * Restores the canonical initial extended state.  The processor loads
	 * it from the image itself first, so that its last XRSTOR is not from
	 * this task's area when the area is overwritten next.
	 */
	amd64_xstate_restore(amd64_xstate_initial_image());
	amd64_xstate_copy(current_task->fp_area, amd64_xstate_initial_image());

	/* Activates the replacement address space. */
	hal_space_switch(new_space);

	/* Reports a completed exec transition. */
	return 0;
}

/*
 * Reports the current task's active user stack pointer.
 */
uintptr_t
hal_task_get_user_stack(
	void)
{
	struct amd64_interrupt_frame *frame;

	/* Resolves the active frame when a current task exists. */
	if (current_task != NULL)
		frame = current_task->active_user_frame;
	else
		frame = NULL;

	/* Rejects an absent or non-user frame. */
	if (frame == NULL || (frame->cs & 3U) != 3U)
		return 0;

	/* Returns the ring-three stack pointer. */
	return (uintptr_t)frame->rsp;
}

/*
 * Reads the current task's active user context.
 */
int
hal_task_get_user_context(
	uintptr_t *pc,
	uintptr_t *stack_pointer,
	intptr_t *return_value)
{
	struct amd64_interrupt_frame *frame;

	/* Resolves the active frame when a current task exists. */
	if (current_task != NULL)
		frame = current_task->active_user_frame;
	else
		frame = NULL;

	/* Requires a destination and ring-three frame. */
	if (frame == NULL || (frame->cs & 3U) != 3U)
		return -1;

	/* Copies each requested user-context field. */
	if (pc != NULL)
		*pc = (uintptr_t)frame->rip;
	if (stack_pointer != NULL)
		*stack_pointer = (uintptr_t)frame->rsp;
	if (return_value != NULL)
		*return_value = (intptr_t)frame->rax;

	/* Reports a complete context snapshot. */
	return 0;
}

/*
 * Redirects the current user frame into a signal handler.
 */
int
hal_task_signal_enter(
	uintptr_t handler,
	uintptr_t stack_pointer,
	int signal,
	uintptr_t information,
	uintptr_t context,
	uintptr_t restorer,
	uint32_t token)
{
	struct amd64_interrupt_frame *frame;
	void *area;
	unsigned depth;

	UNUSED_PARAMETER(restorer);

	/* Resolves the active frame when a current task exists. */
	if (current_task != NULL)
		frame = current_task->active_user_frame;
	else
		frame = NULL;

	/* Validates the frame, nesting capacity, and signal entry data. */
	if (frame == NULL ||
	    current_task->signal_fp_areas == NULL ||
	    current_task->signal_depth >= HAL_SIGNAL_NEST_MAX ||
	    handler == 0 ||
	    stack_pointer == 0 ||
	    token == 0)
		return -1;

	/*
	 * Refuses an entry or stack address the processor would not accept in
	 * the return frame: the kernel's return to the handler would fault on
	 * the user's GS base.
	 */
	if (!amd64_user_address_valid(handler) ||
	    !amd64_user_address_valid(stack_pointer))
		return -1;

	/* Saves the interrupted integer and floating-point contexts. */
	depth = current_task->signal_depth;
	current_task->signal_frame[depth] = *frame;

	/*
	 * The saved frame keeps only the program's own trap flag: the one a
	 * tracer's step added would come back with the return after the tracer
	 * has let go.
	 */
	task_copy_step_flags(&current_task->signal_frame[depth], current_task);

	area = amd64_xstate_area_at(current_task->signal_fp_areas, depth);
	amd64_xstate_save(area);
	current_task->signal_token[depth] = token;
	current_task->signal_depth = depth + 1U;

	/* Rewrites the live frame for the signal-handler ABI. */
	frame->rip = handler;
	frame->rsp = stack_pointer;
	frame->rdi = (uint64_t)(uint32_t)signal;
	frame->rsi = information;
	frame->rdx = context;

	/*
	 * Starts the handler with the direction flag clear as the ABI
	 * requires.  The saved frame keeps the interrupted flags, so the
	 * signal return restores the direction flag the code had.
	 */
	frame->rflags &= ~AMD64_RFLAGS_DIRECTION;

	/*
	 * The handler starts without the program's own trap flag, which its
	 * return restores; a step a tracer asked for goes on into it.
	 */
	task_set_program_trap(current_task, frame, 0);

	/* Reports a completed signal entry. */
	return 0;
}

/*
 * Restores the current task's interrupted signal context.
 */
int
hal_task_signal_return(
	uint32_t token,
	intptr_t *value)
{
	struct amd64_interrupt_frame *frame;
	void *area;
	unsigned depth;

	/* Resolves the active frame when a current task exists. */
	if (current_task != NULL)
		frame = current_task->active_user_frame;
	else
		frame = NULL;

	/* Requires a live signal frame, result destination, and token. */
	if (frame == NULL ||
	    value == NULL ||
	    current_task->signal_depth == 0 ||
	    token == 0)
		return -1;

	/* Requires the token for the innermost saved signal context. */
	depth = current_task->signal_depth - 1U;
	if (token != current_task->signal_token[depth])
		return -1;

	/* Restores the integer result and floating-point context. */
	*frame = current_task->signal_frame[depth];

	/*
	 * The saved flags hold only the program's own trap flag; a step asked
	 * for now goes on over the return from the handler.
	 */
	task_set_program_trap(current_task, frame, (frame->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);

	*value = (intptr_t)frame->rax;
	area = amd64_xstate_area_at(current_task->signal_fp_areas, depth);
	amd64_xstate_restore(area);
	current_task->signal_token[depth] = 0;
	current_task->signal_depth = depth;

	/* Reports a completed signal return. */
	return 0;
}

/*
 * Forgets the context the innermost signal handler interrupted, without
 * restoring it.
 */
int
hal_task_signal_discard(
	uint32_t token)
{
	unsigned depth;

	/* Requires a user frame. */
	if (current_task == NULL || current_task->active_user_frame == NULL)
		return -1;

	/* Requires a handler to forget. */
	if (current_task->signal_depth == 0)
		return -1;

	/* Refuses the token 0, which no handler is given. */
	if (token == 0)
		return -1;

	/* Refuses a token that is not the innermost handler's. */
	depth = current_task->signal_depth - 1U;
	if (token != current_task->signal_token[depth])
		return -1;

	/*
	 * Drops the saved context and leaves the frame and the live
	 * floating-point state alone: the program left the handler by
	 * longjmp(), and what runs now is not what the context would resume.
	 */
	current_task->signal_token[depth] = 0;
	current_task->signal_depth = depth;

	/* Succeeded: the handler below is now the innermost. */
	return 0;
}

/*
 * Destroys one inactive amd64 task.
 */
void
hal_task_destroy(
	hal_task_t handle)
{
	struct amd64_task *task;

	/* Ignores an absent task handle. */
	task = handle;
	if (task == NULL)
		return;

	/* Refuses to destroy a task running on any CPU. */
	if (__atomic_load_n(&task->run_cpu, __ATOMIC_ACQUIRE) >= 0)
		HAL_FATAL("destroying running amd64 task");

	/* Withdraws the task from the global registry. */
	tasklist_del(task);

	/* Releases the separately owned kernel stack when present, after measuring it. */
	if (task->sys_stack != NULL) {
		task_stack_record_depth(task);
		amd64_stack_unmap(task->sys_stack);
	}

	/* Releases the save areas, then the task record last. */
	task_free_fp_areas(task);
	kernel_free(task);
}

/*
 * Switches execution to one inactive amd64 task.
 */
void
hal_task_context_switch(
	hal_task_t handle)
{
	struct amd64_task *to;
	struct amd64_task *from;
	hal_cpu_id_t current_cpu;
	hal_cpu_id_t target_cpu;
	int guard_intact;
	int debug_load;

	/* Resolves both task contexts before validating the transition. */
	to = handle;
	from = current_task;
	if (to == NULL || from == NULL)
		HAL_FATAL("invalid amd64 task switch");

	/* Leaves an already current task unchanged. */
	if (to == from)
		return;

	/*
	 * Stops at a departing task that has grown into the bottom of its
	 * kernel stack, before the overrun corrupts the memory below it
	 * further (BUG-321).
	 */
	if (from->sys_stack != NULL) {
		guard_intact = task_stack_guard_intact(from);
		if (!guard_intact)
			HAL_FATAL("amd64 kernel stack overflow");
	}

	/* Requires the destination to be inactive. */
	if (__atomic_load_n(&to->run_cpu, __ATOMIC_ACQUIRE) >= 0)
		HAL_FATAL("amd64 HAL task already running");

	/* Requires the destination to target the current CPU. */
	target_cpu = (hal_cpu_id_t)__atomic_load_n(
		&to->target_cpu,
		__ATOMIC_ACQUIRE);
	current_cpu = hal_cpu_current();
	if (target_cpu != current_cpu)
		HAL_FATAL("amd64 HAL task resumed on wrong CPU");

	/*
	 * The departing task stays marked as running until the arriving
	 * context has left its stack: amd64_task_finish_switch() clears it
	 * after the stack switch below, so that another CPU cannot resume a
	 * task whose stack is still being pushed to.
	 */
	amd64_percpu_current()->switching_from = from;
	current_cpu = hal_cpu_current();
	__atomic_store_n(&to->run_cpu, (int)current_cpu, __ATOMIC_RELEASE);

	/* Switches task identity, address space, and architectural TLS. */
	from->tls = (uintptr_t)asm_read_msr(AMD64_MSR_FS_BASE);
	amd64_percpu_current()->running_task = to;
	hal_space_switch(to->space);
	asm_write_msr(AMD64_MSR_FS_BASE, (uint64_t)to->tls);

	/*
	 * The debug registers are written only when this CPU holds the points
	 * of a task or the arriving task has some, so a system with no
	 * debugger pays nothing.  The departing task's own number of points
	 * is not asked: another CPU can have changed it since it was loaded.
	 */
	debug_load = amd64_debug_switch_loads(
		amd64_percpu_current()->debug_points_loaded,
		to->debug_point_count);
	if (debug_load != 0)
		amd64_debug_load(to);

	/* Selects the destination kernel stack for future privilege changes. */
	if (to->sys_stack != NULL) {
		amd64_set_tss_rsp0(
			(uintptr_t)to->sys_stack + AMD64_SYS_STACK_SIZE);
	}

	/* Saves and restores FP state before the assembly stack switch. */
	amd64_xstate_save_switch(from->fp_area);
	amd64_xstate_restore(to->fp_area);
	asm_task_dispatch(&from->resume_rsp, &to->resume_rsp);

	/* Resumed here by a later switch; releases the task that made it. */
	amd64_task_finish_switch();
}

/*
 * Marks the task this CPU just switched away from as no longer running.
 *
 * Every context that starts running on a CPU calls this first, whether it
 * resumed through asm_task_dispatch() or entered through one of the new
 * task stubs.  Only after this may hal_task_transfer() move that task to
 * another CPU.
 */
void
amd64_task_finish_switch(
	void)
{
	struct amd64_percpu *cpu;
	struct amd64_task *departed;

	/* Takes the departing task recorded by hal_task_context_switch(). */
	cpu = amd64_percpu_current();
	departed = cpu->switching_from;
	cpu->switching_from = NULL;

	/* Publishes that the departed task's stack is free to resume elsewhere. */
	if (departed != NULL)
		__atomic_store_n(&departed->run_cpu, -1, __ATOMIC_RELEASE);
}

/*
 * Stops a task that returned through its kernel entry wrapper.
 */
void
amd64_task_returned(
	void)
{
	/* Reports the invalid return through the fatal path. */
	HAL_FATAL("amd64 task returned");

	/* Retains a physical halt fallback for a returning fatal handler. */
	for (;;)
		asm_hlt();
}

/*
 * Idles the current CPU until one interrupt arrives.
 */
void
hal_cpu_idle(
	void)
{
	/* Waits in the board's idle state (an MWAIT C-state, or halted) for one interrupt. */
	bsp_cpu_idle();
}

/*
 * Reports the task running on the current CPU.
 */
hal_task_t
hal_task_get_current(
	void)
{
	struct amd64_task *task;

	/* Traps on an absent selection; the CPU may change after this. */
	(void)amd64_percpu_current();

	/*
	 * Reads the running task in one GS-relative load.  Loading the state
	 * pointer and then the field is two loads, and a caller preempted and
	 * moved to another CPU between them would read the old CPU's task:
	 * another thread's.  One load is taken whole on one CPU, where the
	 * caller is the running task.
	 */
	__asm__ volatile("movq %%gs:%c1, %0"
			 : "=r"(task)
			 : "i"(AMD64_PERCPU_RUNNING_TASK));

	/* Returns the current task. */
	return task;
}

/*
 * Sets one task's userspace TLS base.
 */
void
hal_task_set_tls(
	hal_task_t handle,
	uintptr_t value)
{
	/* Updates only a valid task handle. */
	if (handle != NULL) {
		((struct amd64_task *)handle)->tls = value;

		/* Updates hardware immediately for the running task. */
		if (handle == current_task)
			asm_write_msr(AMD64_MSR_FS_BASE, (uint64_t)value);
	}
}

/*
 * Reports one task's userspace TLS base.
 */
uintptr_t
hal_task_get_tls(
	hal_task_t handle)
{
	uintptr_t value;

	/* Reads hardware for the currently running task. */
	if (handle == current_task) {
		value = (uintptr_t)asm_read_msr(AMD64_MSR_FS_BASE);

		/* Returns the live architectural TLS base. */
		return value;
	}

	/* Returns the saved TLS base for an inactive valid task. */
	if (handle != NULL)
		return ((struct amd64_task *)handle)->tls;

	/* Returns the neutral TLS value for an absent task. */
	return 0;
}

/*
 * Sets one task's kernel-private pointer.
 */
void
hal_task_set_private(
	hal_task_t handle,
	void *private_data)
{
	/* Updates only a valid task handle. */
	if (handle != NULL)
		((struct amd64_task *)handle)->private_data = private_data;
}

/*
 * Reports one task's kernel-private pointer.
 */
void *
hal_task_get_private(
	hal_task_t handle)
{
	/* Returns the saved pointer for a valid task. */
	if (handle != NULL)
		return ((struct amd64_task *)handle)->private_data;

	/* Returns no pointer for an absent task. */
	return NULL;
}

/*
 * Reports one task's address space.
 */
hal_space_t
hal_task_get_space(
	hal_task_t handle)
{
	/* Returns the saved address space for a valid task. */
	if (handle != NULL)
		return ((struct amd64_task *)handle)->space;

	/* Returns system space for an absent task. */
	return HAL_SPACE_SYS;
}

/*
 * Transfers an inactive task to a ready target CPU.
 */
int
hal_task_transfer(
	hal_task_t handle,
	hal_cpu_id_t target_cpu)
{
	struct amd64_task *task;
	struct hal_cpu_mask ready;
	unsigned cpu_count;
	int transferable;

	/* Validates the handle before querying the topology. */
	task = handle;
	if (task == NULL)
		return HAL_ERR_INVALID;
	cpu_count = hal_cpu_count();
	if (target_cpu >= cpu_count)
		return HAL_ERR_INVALID;

	/* Requires a task not currently running on any CPU. */
	if (__atomic_load_n(&task->run_cpu, __ATOMIC_ACQUIRE) >= 0)
		return HAL_ERR_BUSY;

	/* Refuses to move a task that owns an IRQ wait. */
	transferable = amd64_irq_task_transferable(task);
	if (!transferable)
		return HAL_ERR_BUSY;

	/* Requires the selected target CPU to be ready. */
	hal_cpu_ready_mask(&ready);
	if (!hal_cpu_mask_test(&ready, target_cpu))
		return HAL_ERR_STATE;

	/* Publishes the destination before another CPU can resume the task. */
	__atomic_store_n(&task->target_cpu, target_cpu, __ATOMIC_RELEASE);

	/* Reports a completed inactive-task transfer. */
	return HAL_OK;
}

/*
 * Reports registered task and kernel-stack accounting.
 */
void
amd64_hal_task_memory_stats(
	uint32_t *count,
	size_t *bytes)
{
	bool enabled;

	/* Acquires the task registry with local interrupts disabled. */
	enabled = hal_irq_disable();
	while (__atomic_exchange_n(
	    &task_registry_lock,
	    1U,
	    __ATOMIC_ACQUIRE) != 0) {
		__asm__ volatile("pause");
	}

	/* Copies each statistic requested by the caller. */
	if (count != NULL)
		*count = task_count;
	if (bytes != NULL)
		*bytes = task_stack_bytes;

	/* Releases the registry and restores prior interrupt state. */
	__atomic_store_n(&task_registry_lock, 0U, __ATOMIC_RELEASE);
	if (enabled)
		hal_irq_enable();
}

/* Compares two complete XMM self-test patterns. */
static int
xmm_equal(
	const uint8_t *left,
	const uint8_t *right)
{
	unsigned index;

	/* Compares every pattern byte in ascending order. */
	for (index = 0; index < 16U; index++) {
		/* Rejects the first byte which differs between the patterns. */
		if (left[index] != right[index])
			return 0;
	}

	/* Reports two identical patterns. */
	return 1;
}

/* Compares two complete YMM self-test patterns. */
static int
ymm_equal(
	const uint8_t *left,
	const uint8_t *right)
{
	unsigned index;

	/* Compares every pattern byte in ascending order. */
	for (index = 0; index < 32U; index++) {
		/* Rejects the first byte which differs between the patterns. */
		if (left[index] != right[index])
			return 0;
	}

	/* Reports two identical patterns. */
	return 1;
}

/* Runs the child half of the YMM context-switch self-test. */
static void
ymm_selftest_entry(
	void *argument)
{
	uint8_t observed[32];
	int equal;

	UNUSED_PARAMETER(argument);

	/* Loads the child pattern and yields to the initial task. */
	amd64_ymm_load(ymm_task_pattern);
	ymm_selftest_stage = 1;
	hal_task_context_switch(ymm_selftest_main);

	/* Verifies that the child pattern survived the first switch. */
	amd64_ymm_store(observed);
	equal = ymm_equal(observed, ymm_task_pattern);
	if (!equal)
		HAL_FATAL("amd64 YMM task context corruption");

	/* Reports completion and yields to the initial task again. */
	ymm_selftest_stage = 2;
	hal_task_context_switch(ymm_selftest_main);
	HAL_FATAL("amd64 YMM self-test task resumed unexpectedly");
}

/* Runs the initial-task half of the YMM context-switch self-test. */
static void
ymm_context_selftest(
	void)
{
	uint8_t observed[32];
	int equal;

	/* Creates the paired self-test task. */
	ymm_selftest_main = current_task;
	ymm_selftest_task = hal_task_create(
		HAL_SPACE_SYS,
		ymm_selftest_entry,
		NULL,
		NULL);
	if (ymm_selftest_task == NULL)
		HAL_FATAL("amd64 YMM self-test task allocation failed");

	/* Loads the main pattern and makes the first round trip. */
	amd64_ymm_load(ymm_main_pattern);
	hal_task_context_switch(ymm_selftest_task);
	amd64_ymm_store(observed);

	/* Requires the child to have run its first half. */
	if (ymm_selftest_stage != 1)
		HAL_FATAL("amd64 YMM initial task context corruption");

	/* Requires the main pattern to have survived the switch to the child. */
	equal = ymm_equal(observed, ymm_main_pattern);
	if (!equal)
		HAL_FATAL("amd64 YMM initial task context corruption");

	/* Completes the second child round trip. */
	hal_task_context_switch(ymm_selftest_task);

	/* Requires the child to have run its second half. */
	if (ymm_selftest_stage != 2)
		HAL_FATAL("amd64 YMM self-test did not complete");

	/* Releases all temporary self-test ownership. */
	hal_task_destroy(ymm_selftest_task);
	ymm_selftest_task = NULL;
	ymm_selftest_main = NULL;
	amd64_hal_debugf("hal: YMM context self-test passed\n");
}

/* Runs the child half of the XMM context-switch self-test. */
static void
xmm_selftest_entry(
	void *argument)
{
	uint8_t observed[16];
	int equal;

	UNUSED_PARAMETER(argument);

	/* Loads the child pattern and yields to the initial task. */
	amd64_xmm_load(xmm_task_pattern);
	xmm_selftest_stage = 1;
	hal_task_context_switch(xmm_selftest_main);

	/* Verifies that the child pattern survived the first switch. */
	amd64_xmm_store(observed);
	equal = xmm_equal(observed, xmm_task_pattern);
	if (!equal)
		HAL_FATAL("amd64 XMM task context corruption");

	/* Reports completion and yields to the initial task again. */
	xmm_selftest_stage = 2;
	hal_task_context_switch(xmm_selftest_main);
	HAL_FATAL("amd64 XMM self-test task resumed unexpectedly");
}

/* Runs the initial-task half of the XMM context-switch self-test. */
static void
xmm_context_selftest(
	void)
{
	uint8_t observed[16];
	int equal;

	/* Creates the paired self-test task. */
	xmm_selftest_main = current_task;
	xmm_selftest_task = hal_task_create(
		HAL_SPACE_SYS,
		xmm_selftest_entry,
		NULL,
		NULL);
	if (xmm_selftest_task == NULL)
		HAL_FATAL("amd64 XMM self-test task allocation failed");

	/* Loads the main pattern and makes the first round trip. */
	amd64_xmm_load(xmm_main_pattern);
	hal_task_context_switch(xmm_selftest_task);
	amd64_xmm_store(observed);

	/* Verifies the child stage and preserved main pattern in order. */
	if (xmm_selftest_stage != 1)
		HAL_FATAL("amd64 XMM initial task context corruption");
	equal = xmm_equal(observed, xmm_main_pattern);
	if (!equal)
		HAL_FATAL("amd64 XMM initial task context corruption");

	/* Completes the second child round trip. */
	hal_task_context_switch(xmm_selftest_task);
	if (xmm_selftest_stage != 2)
		HAL_FATAL("amd64 XMM self-test did not complete");

	/* Releases all temporary self-test ownership. */
	hal_task_destroy(xmm_selftest_task);
	xmm_selftest_task = NULL;
	xmm_selftest_main = NULL;
	amd64_hal_debugf("hal: XMM context self-test passed\n");
}

/* Releases a task's save areas; an area never allocated is skipped. */
static void
task_free_fp_areas(
	struct amd64_task *task)
{
	/* Frees the signal areas, then the task's own area. */
	amd64_xstate_area_free(task->signal_fp_areas_raw);
	amd64_xstate_area_free(task->fp_area_raw);
	task->signal_fp_areas_raw = NULL;
	task->signal_fp_areas = NULL;
	task->fp_area_raw = NULL;
	task->fp_area = NULL;
}

/* Adds one task to the global accounting registry. */
static void
tasklist_add(
	struct amd64_task *task)
{
	struct amd64_task **link;
	bool enabled;

	/* Acquires the registry with local interrupts disabled. */
	enabled = hal_irq_disable();
	link = &task_list;
	while (__atomic_exchange_n(
	    &task_registry_lock,
	    1U,
	    __ATOMIC_ACQUIRE) != 0) {
		__asm__ volatile("pause");
	}

	/* Finds the list tail without changing registration order. */
	while (*link != NULL)
		link = &(*link)->next;

	/* Appends the task and updates registry accounting. */
	*link = task;
	task->next = NULL;
	task_count++;
	if (task->sys_stack != NULL)
		task_stack_bytes += AMD64_SYS_STACK_SIZE;

	/* Releases the registry and restores prior interrupt state. */
	__atomic_store_n(&task_registry_lock, 0U, __ATOMIC_RELEASE);
	if (enabled)
		hal_irq_enable();
}

/* Removes one task from the global accounting registry. */
static void
tasklist_del(
	struct amd64_task *task)
{
	struct amd64_task **link;
	bool enabled;

	/* Acquires the registry with local interrupts disabled. */
	enabled = hal_irq_disable();
	link = &task_list;
	while (__atomic_exchange_n(
	    &task_registry_lock,
	    1U,
	    __ATOMIC_ACQUIRE) != 0) {
		__asm__ volatile("pause");
	}

	/* Searches for the exact task record. */
	while (*link != NULL && *link != task)
		link = &(*link)->next;

	/* Unlinks a registered task and adjusts guarded accounting. */
	if (*link == task) {
		*link = task->next;

		/* Decrements the live-task count without underflow. */
		if (task_count != 0)
			task_count--;

		/* Removes this task's stack bytes from guarded accounting. */
		if (task->sys_stack != NULL &&
		    task_stack_bytes >= AMD64_SYS_STACK_SIZE)
			task_stack_bytes -= AMD64_SYS_STACK_SIZE;
	}

	/* Releases the registry and restores prior interrupt state. */
	__atomic_store_n(&task_registry_lock, 0U, __ATOMIC_RELEASE);
	if (enabled)
		hal_irq_enable();
}

/* Builds the assembly resume stack for one new task. */
static void
build_initial_stack(
	struct amd64_task *task,
	void (*start)(void *),
	void *argument,
	void *user_stack)
{
	uintptr_t *stack;

	/* Starts at the aligned top of the owned kernel stack. */
	stack = (uintptr_t *)((uintptr_t)task->sys_stack +
	    AMD64_SYS_STACK_SIZE);

	/* Builds the architecture wrapper frame for the task type. */
	if (task->space == HAL_SPACE_SYS) {
		*--stack = (uintptr_t)argument;
		*--stack = (uintptr_t)start;
		*--stack = (uintptr_t)amd64_kernel_task_entry;
	} else {
		*--stack = SEG_USER_DATA | 3U;
		*--stack = (uintptr_t)user_stack;
		*--stack = 0x202U;
		*--stack = SEG_USER_CODE | 3U;
		*--stack = (uintptr_t)start;
		*--stack = (uintptr_t)amd64_user_task_entry;
	}

	/*
	 * Builds the register prefix consumed by the dispatch assembly.  The
	 * flags leave interrupts off, so the entry stub can release the task
	 * this CPU departed from before any interrupt could switch again; the
	 * kernel stub enables them, the user stubs return through iretq.
	 */
	*--stack = 0x2U;
	*--stack = 0;
	*--stack = 0;
	*--stack = 0;
	*--stack = 0;
	*--stack = 0;
	*--stack = 0;
	task->resume_rsp = (uintptr_t)stack;
}

/* Reports whether a kernel stack's lowest bytes still hold their fill. */
static int
task_stack_guard_intact(
	const struct amd64_task *task)
{
	const uint64_t *word;
	size_t index;

	/* Compares the guard a word at a time, from the bottom of the stack. */
	word = task->sys_stack;
	for (index = 0; index < AMD64_STACK_GUARD_BYTES / sizeof(*word); index++) {
		if (word[index] != AMD64_STACK_FILL_WORD)
			return 0;
	}

	/* Succeeded: the task has never reached its guard. */
	return 1;
}

/* Measures how many bytes of its kernel stack a task has ever used. */
static size_t
task_stack_depth(
	const struct amd64_task *task)
{
	const uint64_t *word;
	size_t count;
	size_t index;

	/* Finds the lowest word that the task's own frames have overwritten. */
	word = task->sys_stack;
	count = AMD64_SYS_STACK_SIZE / sizeof(*word);
	index = 0;
	while (index < count && word[index] == AMD64_STACK_FILL_WORD)
		index++;

	/* Reports the distance from that word to the top of the stack. */
	return (count - index) * sizeof(*word);
}

/*
 * Checks a dead task's kernel stack and reports a new deepest use.
 *
 * A record past half of the stack would have overflowed the 16 KiB stacks
 * of earlier kernels, so it is worth a line on the console.
 */
static void
task_stack_record_depth(
	const struct amd64_task *task)
{
	size_t depth;
	size_t previous;
	int guard_intact;
	int raised;

	/* Stops at a stack that was overrun after its last switch away. */
	guard_intact = task_stack_guard_intact(task);
	if (!guard_intact)
		HAL_FATAL("amd64 kernel stack overflow");

	/* Raises the boot-wide record when this stack went deeper than any before. */
	depth = task_stack_depth(task);
	previous = __atomic_load_n(&task_stack_high_water, __ATOMIC_RELAXED);
	raised = 0;
	while (depth > previous && !raised) {
		raised = __atomic_compare_exchange_n(
			&task_stack_high_water,
			&previous,
			depth,
			0,
			__ATOMIC_RELAXED,
			__ATOMIC_RELAXED);
	}

	/* Reports a new record deep enough to matter. */
	if (raised && depth > AMD64_SYS_STACK_SIZE / 2U) {
		hal_printf(
			"amd64: kernel stack high water %lu of %lu bytes\n",
			(unsigned long)depth,
			(unsigned long)AMD64_SYS_STACK_SIZE);
	}
}

/*
 * Gives the flags the program of a task sees, from the flags of its live frame.
 */
static uint64_t
task_program_flags(
	const struct amd64_task *task,
	uint64_t flags)
{
	uint64_t program_flags;

	/* Takes out a trap flag that only a tracer's step set. */
	program_flags = amd64_debug_step_program_flags(task->single_step, task->program_trap, flags);

	/* Succeeded: the flags as the program has them. */
	return program_flags;
}

/*
 * Takes the trap flag of a tracer's step out of a copy of a user frame.
 */
static void
task_copy_step_flags(
	struct amd64_interrupt_frame *copy,
	const struct amd64_task *task)
{
	/* The copy keeps only a trap flag the program set itself. */
	copy->rflags = task_program_flags(task, copy->rflags);
}

/*
 * Records whether the program has the trap flag set, and sets it in the live
 * frame while either the program or a tracer's step asks for it.
 */
static void
task_set_program_trap(
	struct amd64_task *task,
	struct amd64_interrupt_frame *frame,
	int trap)
{
	/* Keeps the program's trap flag apart from the one a step adds. */
	if (trap != 0)
		task->program_trap = 1;
	else
		task->program_trap = 0;

	/* Gives the live frame the trap flag while either owner asks for it. */
	frame->rflags = amd64_debug_step_live_flags(task->single_step, task->program_trap, frame->rflags);
}

/*
 * Debugging a task
 */

/*
 * The flag bits a debugger may set.  The rest of the saved flags belong to
 * the kernel: interrupts stay enabled, the privilege level stays at zero,
 * and the reserved bit stays set, whatever was written.
 */
#define AMD64_USER_RFLAGS_MASK		0x0000000000254dd5ULL
#define AMD64_USER_RFLAGS_FIXED		0x0000000000000202ULL

/*
 * A user address the processor will accept in the return frame.  A value
 * outside the low canonical half faults on the way out of the kernel,
 * which would be the kernel's fault rather than the debugger's.
 */
static int
amd64_user_address_valid(
	uint64_t value)
{
	/* Reports whether the address is canonical and below the hole. */
	return (value >> 47) == 0ULL;
}

/*
 * The frame a stopped task returns to user through, or NULL when the task
 * has none to show.
 */
static struct amd64_interrupt_frame *
task_user_frame(
	struct amd64_task *task)
{
	struct amd64_interrupt_frame *frame;

	/* Requires a task. */
	if (task == NULL)
		return NULL;
	frame = task->active_user_frame;

	/* Requires a frame that returns to ring three. */
	if (frame == NULL || (frame->cs & 3U) != 3U)
		return NULL;

	/* Returns the user frame. */
	return frame;
}

/*
 * Reads the user integer registers of a task.
 */
int
hal_task_get_user_gpregs(
	hal_task_t handle,
	struct hal_gpregs *registers)
{
	struct amd64_task *task;
	const struct amd64_interrupt_frame *frame;

	task = handle;

	/* Requires a task with a user frame and somewhere to report. */
	if (registers == NULL)
		return -1;
	frame = task_user_frame(task);
	if (frame == NULL)
		return -1;

	registers->rax = frame->rax;
	registers->rbx = frame->rbx;
	registers->rcx = frame->rcx;
	registers->rdx = frame->rdx;
	registers->rsi = frame->rsi;
	registers->rdi = frame->rdi;
	registers->rbp = frame->rbp;
	registers->rsp = frame->rsp;
	registers->r8 = frame->r8;
	registers->r9 = frame->r9;
	registers->r10 = frame->r10;
	registers->r11 = frame->r11;
	registers->r12 = frame->r12;
	registers->r13 = frame->r13;
	registers->r14 = frame->r14;
	registers->r15 = frame->r15;
	registers->rip = frame->rip;

	/* Shows only a trap flag the program set itself, not a tracer's step. */
	registers->rflags = task_program_flags(task, frame->rflags);

	/* Reports the segment selectors the frame returns with. */
	registers->cs = frame->cs;
	registers->ss = frame->ss;

	/*
	 * The thread pointer lives in the register while its task runs, and
	 * is written back to the task when the task leaves the processor.
	 */
	if (task == current_task)
		registers->fs_base = (uint64_t)asm_read_msr(AMD64_MSR_FS_BASE);
	else
		registers->fs_base = (uint64_t)task->tls;
	registers->gs_base = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the user integer registers of a task.
 */
int
hal_task_set_user_gpregs(
	hal_task_t handle,
	const struct hal_gpregs *registers)
{
	struct amd64_task *task;
	struct amd64_interrupt_frame *frame;

	task = handle;

	/* Requires a task with a user frame and something to write. */
	if (registers == NULL)
		return -1;
	frame = task_user_frame(task);
	if (frame == NULL)
		return -1;

	/*
	 * The instruction and stack pointers are the two the processor
	 * itself reads on the way out, and the thread pointer is written
	 * into its base register when the task runs, so a value it would
	 * refuse is refused here instead of faulting in the kernel.
	 */
	if (!amd64_user_address_valid(registers->rip) ||
	    !amd64_user_address_valid(registers->rsp) ||
	    !amd64_user_address_valid(registers->fs_base))
		return -1;

	frame->rax = registers->rax;
	frame->rbx = registers->rbx;
	frame->rcx = registers->rcx;
	frame->rdx = registers->rdx;
	frame->rsi = registers->rsi;
	frame->rdi = registers->rdi;
	frame->rbp = registers->rbp;
	frame->rsp = registers->rsp;
	frame->r8 = registers->r8;
	frame->r9 = registers->r9;
	frame->r10 = registers->r10;
	frame->r11 = registers->r11;
	frame->r12 = registers->r12;
	frame->r13 = registers->r13;
	frame->r14 = registers->r14;
	frame->r15 = registers->r15;
	frame->rip = registers->rip;

	/*
	 * Returns by IRETQ: SYSRET would replace rcx and r11, which the new
	 * registers set.
	 */
	frame->vector = INT_SYSCALL;

	/* The segment selectors are the kernel's and are not taken. */
	frame->rflags = (frame->rflags & ~AMD64_USER_RFLAGS_MASK) |
	    (registers->rflags & AMD64_USER_RFLAGS_MASK) |
	    AMD64_USER_RFLAGS_FIXED;

	/* The trap flag written is the program's own; a step asked for stays on. */
	task_set_program_trap(task, frame, (registers->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);

	/* The thread pointer follows the running task into the register. */
	if (task == current_task)
		asm_write_msr(AMD64_MSR_FS_BASE, registers->fs_base);
	task->tls = (uintptr_t)registers->fs_base;

	/* Succeeded. */
	return 0;
}

/*
 * The processor writes the x87 and vector state out together, so the
 * calls below read and write parts of one saved area.  A task that is on
 * a processor has the live registers rather than the saved ones, and is
 * written out first.  Until another CPU has finished switching a task
 * away, its area is not final, so the area is only touched once the task
 * is off every CPU.
 */
static void
task_fp_wait_off_cpu(
	struct amd64_task *task)
{
	int run_cpu;

	/* The running task is handled by the caller with interrupts off. */
	if (task == current_task)
		return;

	/* The CPU that is switching the task away saves its state last. */
	run_cpu = __atomic_load_n(&task->run_cpu, __ATOMIC_ACQUIRE);
	while (run_cpu >= 0) {
		__asm__ volatile("pause");
		run_cpu = __atomic_load_n(&task->run_cpu, __ATOMIC_ACQUIRE);
	}
}

/*
 * Takes the first bytes of a task's saved state, with the x87 and SSE
 * state in the legacy region as values.
 *
 * copy holds AMD64_XSTATE_MIN_SIZE bytes.
 */
static void
task_fp_read(
	struct amd64_task *task,
	uint8_t *copy)
{
	const struct amd64_xstate_layout *layout;
	size_t length;
	bool enabled;

	/* Takes the bytes the processor writes: the legacy region alone in FXSAVE mode. */
	layout = amd64_xstate_get_layout();
	if (layout->mode == AMD64_XSTATE_MODE_FXSAVE)
		length = AMD64_XSTATE_LEGACY_SIZE;
	else
		length = AMD64_XSTATE_MIN_SIZE;

	/* A task that is on a processor has its live state written out first. */
	if (task == current_task) {
		/* Keeps a context switch from saving over the copy. */
		enabled = hal_irq_disable();
		amd64_xstate_save(task->fp_area);
		hal_memcpy(copy, task->fp_area, length);

		/* Gives the interrupts back to a caller that had them on. */
		if (enabled)
			hal_irq_enable();
	} else {
		/* Waits until the CPU switching the task away has saved it, then copies. */
		task_fp_wait_off_cpu(task);
		hal_memcpy(copy, task->fp_area, length);
	}

	/* The copy, not the area, is made to hold the values. */
	amd64_xstate_materialize_legacy(layout, copy);
}

/*
 * Starts a change of a task's saved state and returns its area, with the
 * x87 and SSE state in the legacy region as values.
 *
 * The running task keeps interrupts off until task_fp_write_end(), so no
 * context switch saves over the change; *enabled tells the end whether to
 * turn them back on.
 */
static uint8_t *
task_fp_write_begin(
	struct amd64_task *task,
	bool *enabled)
{
	const struct amd64_xstate_layout *layout;
	uint8_t *area;

	/* Starts with the interrupts left as they were. */
	area = task->fp_area;
	*enabled = false;

	/* A task that is on a processor has its live state written out first. */
	if (task == current_task) {
		/* Keeps a context switch from saving over the change. */
		*enabled = hal_irq_disable();
		amd64_xstate_save(area);
	} else {
		/* Waits until the CPU switching the task away has saved it. */
		task_fp_wait_off_cpu(task);
	}

	/* Makes the legacy region hold values the caller may overwrite. */
	layout = amd64_xstate_get_layout();
	amd64_xstate_materialize_legacy(layout, area);

	/* Succeeded: the task's area, ready to be written. */
	return area;
}

/*
 * Ends a change of a task's saved state: checks the area, and returns it
 * to the live registers when the task is on this processor.
 */
static void
task_fp_write_end(
	struct amd64_task *task,
	uint8_t *area,
	bool enabled)
{
	const struct amd64_xstate_layout *layout;
	int valid;

	/* Asks whether the processor would accept the area's header. */
	layout = amd64_xstate_get_layout();
	valid = amd64_xstate_header_valid(layout, area);

	/* A header the processor would refuse is a kernel fault, not user input. */
	if (!valid)
		HAL_FATAL("amd64 xstate header corrupt");

	/* Returns the saved area to the live registers. */
	if (task == current_task) {
		amd64_xstate_restore(area);

		/* Gives the interrupts back to a caller that had them on. */
		if (enabled)
			hal_irq_enable();
	}
}

/*
 * Reads the x87 state of a task.
 */
int
hal_task_get_user_fpregs(
	hal_task_t handle,
	struct hal_fpregs *registers)
{
	struct amd64_task *task;
	uint8_t area[AMD64_XSTATE_MIN_SIZE];

	/* Resolves the task the debugger named. */
	task = handle;

	/* Requires a task and somewhere to report. */
	if (task == NULL || registers == NULL)
		return -1;

	/* Takes a copy of the task's saved state with the x87 values in it. */
	task_fp_read(task, area);

	/* Reports the x87 control, status, pointers and registers. */
	registers->control = (uint16_t)(area[AMD64_FX_FCW] |
	    ((uint16_t)area[AMD64_FX_FCW + 1U] << 8));
	registers->status = (uint16_t)(area[AMD64_FX_FSW] |
	    ((uint16_t)area[AMD64_FX_FSW + 1U] << 8));
	registers->tag = (uint16_t)area[AMD64_FX_FTW];
	registers->opcode = (uint16_t)(area[AMD64_FX_FOP] |
	    ((uint16_t)area[AMD64_FX_FOP + 1U] << 8));
	hal_memcpy(&registers->instruction_pointer, area + AMD64_FX_FIP, 8U);
	hal_memcpy(&registers->data_pointer, area + AMD64_FX_FDP, 8U);
	hal_memcpy(registers->stack, area + AMD64_FX_ST, sizeof(registers->stack));

	/* Succeeded. */
	return 0;
}

/*
 * Writes the x87 state of a task.
 */
int
hal_task_set_user_fpregs(
	hal_task_t handle,
	const struct hal_fpregs *registers)
{
	struct amd64_task *task;
	uint8_t *area;
	bool enabled;

	/* Resolves the task the debugger named. */
	task = handle;

	/* Requires a task and something to write. */
	if (task == NULL || registers == NULL)
		return -1;

	/* Opens the task's saved state for the change. */
	area = task_fp_write_begin(task, &enabled);

	/* Stores the x87 control, status, pointers and registers, then loads them. */
	area[AMD64_FX_FCW] = (uint8_t)(registers->control & 0xffU);
	area[AMD64_FX_FCW + 1U] = (uint8_t)((registers->control >> 8) & 0xffU);
	area[AMD64_FX_FSW] = (uint8_t)(registers->status & 0xffU);
	area[AMD64_FX_FSW + 1U] = (uint8_t)((registers->status >> 8) & 0xffU);
	area[AMD64_FX_FTW] = (uint8_t)(registers->tag & 0xffU);
	area[AMD64_FX_FOP] = (uint8_t)(registers->opcode & 0xffU);
	area[AMD64_FX_FOP + 1U] = (uint8_t)((registers->opcode >> 8) & 0xffU);
	hal_memcpy(area + AMD64_FX_FIP, &registers->instruction_pointer, 8U);
	hal_memcpy(area + AMD64_FX_FDP, &registers->data_pointer, 8U);
	hal_memcpy(area + AMD64_FX_ST, registers->stack, sizeof(registers->stack));
	task_fp_write_end(task, area, enabled);

	/* Succeeded. */
	return 0;
}

/*
 * Reads the vector state of a task.
 */
int
hal_task_get_user_vregs(
	hal_task_t handle,
	struct hal_vregs *registers)
{
	struct amd64_task *task;
	uint8_t area[AMD64_XSTATE_MIN_SIZE];

	/* Resolves the task the debugger named. */
	task = handle;

	/* Requires a task and somewhere to report. */
	if (task == NULL || registers == NULL)
		return -1;

	/* Takes a copy of the task's saved state with the SSE values in it. */
	task_fp_read(task, area);

	/* Reports MXCSR, the mask of its writable bits, and the XMM registers. */
	hal_memcpy(&registers->control, area + AMD64_FX_MXCSR, 4U);
	registers->control_mask = amd64_xstate_mxcsr_mask();
	hal_memcpy(registers->xmm, area + AMD64_FX_XMM, sizeof(registers->xmm));

	/* Succeeded. */
	return 0;
}

/*
 * Writes the vector state of a task.
 */
int
hal_task_set_user_vregs(
	hal_task_t handle,
	const struct hal_vregs *registers)
{
	struct amd64_task *task;
	uint8_t *area;
	uint32_t control;
	bool enabled;

	/* Resolves the task the debugger named. */
	task = handle;

	/* Requires a task and something to write. */
	if (task == NULL || registers == NULL)
		return -1;

	/* Opens the task's saved state for the change. */
	area = task_fp_write_begin(task, &enabled);

	/*
	 * A control word with a bit the processor does not implement makes
	 * the reload fault, so only the bits this processor published as
	 * writable are taken.
	 */
	control = registers->control & amd64_xstate_mxcsr_mask();
	hal_memcpy(area + AMD64_FX_MXCSR, &control, 4U);
	hal_memcpy(area + AMD64_FX_XMM, registers->xmm, sizeof(registers->xmm));
	task_fp_write_end(task, area, enabled);

	/* Succeeded. */
	return 0;
}

/*
 * Asks that a task execute one instruction and then trap.
 */
int
hal_task_set_single_step(
	hal_task_t handle,
	int enable)
{
	struct amd64_task *task;
	struct amd64_interrupt_frame *frame;
	uint64_t flags;

	task = handle;

	/* Requires a task with a user frame. */
	frame = task_user_frame(task);
	if (frame == NULL)
		return -1;

	/* Takes the program's own trap flag while the old mark still tells it from a step's. */
	flags = task_program_flags(task, frame->rflags);

	/* Records the request on the task. */
	if (enable)
		task->single_step = 1;
	else
		task->single_step = 0;

	/* Gives the live frame the trap flag the program or the step asks for. */
	task_set_program_trap(task, frame, (flags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);

	/*
	 * The task may have stopped in a system call entered by SYSCALL.
	 * SYSRET would trap before the next instruction, so it returns by
	 * IRETQ, which lets one instruction run.
	 */
	if (enable)
		frame->vector = INT_SYSCALL;

	/* Succeeded. */
	return 0;
}

/*
 * Reports whether a task was asked to execute one instruction.
 */
int
hal_task_get_single_step(
	hal_task_t handle,
	int *enable)
{
	const struct amd64_task *task;
	const struct amd64_interrupt_frame *frame;

	task = handle;

	/* Requires a task with a user frame and somewhere to report. */
	if (enable == NULL)
		return -1;
	frame = task_user_frame(handle);
	if (frame == NULL)
		return -1;

	/* Reports what was asked for, not the program's own trap flag. */
	*enable = task->single_step;

	/* Succeeded. */
	return 0;
}

/*
 * Hardware debug points
 *
 * Four registers hold an address each, and one control word says for each
 * of them what to watch for and how many bytes.  The same four serve
 * instruction and data points, which is why a set is accepted or refused
 * as a whole.
 */

/* Control word: the local enable of one point, and its field. */
#define AMD64_DR7_LOCAL(index)		(1ULL << (2U * (index)))
#define AMD64_DR7_FIELD(index)		(16U + 4U * (index))
#define AMD64_DR7_RESERVED		0x0000000000000400ULL
#define AMD64_DR7_EXACT			0x0000000000000300ULL

/* What to watch for, as the control word spells it. */
#define AMD64_DR7_RW_EXECUTE		0ULL
#define AMD64_DR7_RW_WRITE		1ULL
#define AMD64_DR7_RW_ACCESS		3ULL

/* Status word: one bit per point, and the one-instruction bit. */
#define AMD64_DR6_POINT(index)		(1ULL << (index))
#define AMD64_DR6_STEP			0x0000000000004000ULL
#define AMD64_DR6_WRITABLE		0x000000000000e00fULL

static uint64_t
read_debug_status(
	void)
{
	uint64_t value;

	__asm__ volatile("movq %%dr6, %0" : "=r"(value));

	/* Returns the status word. */
	return value;
}

static void
write_debug_status(
	uint64_t value)
{
	__asm__ volatile("movq %0, %%dr6" : : "r"(value));
}

/*
 * Writes a task's debug points into the processor.
 */
void
amd64_debug_load(
	struct amd64_task *task)
{
	uintptr_t address[HAL_DEBUG_POINT_MAX];
	unsigned index;

	/* Disables every point before the addresses move under them. */
	__asm__ volatile("movq %0, %%dr7" : : "r"(0ULL));

	/* The control register now holds what this task is to run with. */
	amd64_percpu_current()->debug_disarmed = 0U;

	/* No point of a task is in this CPU's registers now. */
	amd64_percpu_current()->debug_points_loaded = 0U;

	/* Leaves the registers disabled for a task that uses none. */
	if (task == NULL || task->debug_point_count == 0U)
		return;

	/* Process each element required by the operation. */
	for (index = 0; index < HAL_DEBUG_POINT_MAX; index++) {
		address[index] = index < task->debug_point_count
		    ? task->debug_points[index].address : 0;
	}
	__asm__ volatile("movq %0, %%dr0" : : "r"(address[0]));
	__asm__ volatile("movq %0, %%dr1" : : "r"(address[1]));
	__asm__ volatile("movq %0, %%dr2" : : "r"(address[2]));
	__asm__ volatile("movq %0, %%dr3" : : "r"(address[3]));

	/* This CPU holds the points of a task until the next load takes them off. */
	amd64_percpu_current()->debug_points_loaded = 1U;

	/* Publishes the points by enabling them together. */
	__asm__ volatile("movq %0, %%dr7" : : "r"(task->debug_control));
}

/*
 * Reports which of the running task's debug points the processor stopped
 * on, and clears the status so that the next stop is unambiguous.
 */
int
amd64_debug_hit(
	uintptr_t *address,
	int *mode)
{
	uint64_t status;
	unsigned index;

	/*
	 * BLD (bit 11) and RTM (bit 16) read as zero when they have happened,
	 * so once the debug control register enables either of them the value
	 * written back has to set them again.
	 */
	status = read_debug_status();
	write_debug_status(status & ~AMD64_DR6_WRITABLE);

	/* Requires a running task to attribute the stop to. */
	if (current_task == NULL)
		return 0;

	/* Process each element required by the operation. */
	for (index = 0; index < current_task->debug_point_count; index++) {
		/* Handles the status condition. */
		if ((status & AMD64_DR6_POINT(index)) == 0ULL)
			continue;
		if (address != NULL)
			*address = current_task->debug_points[index].address;

		/* Reports the kind the point was watching for. */
		if (mode != NULL) {
			switch (current_task->debug_points[index].kind) {
			case HAL_DEBUG_KIND_EXECUTE:
				*mode = HAL_TRAP_MODE_EXEC;
				break;
			case HAL_DEBUG_KIND_WRITE:
				*mode = HAL_TRAP_MODE_WRITE;
				break;
			default:
				*mode = HAL_TRAP_MODE_READ;
				break;
			}
		}

		/* Reports that a point matched. */
		return 1;
	}

	/* Reports that no point matched; the stop was the step. */
	return 0;
}

/*
 * Takes a debug exception that came in ring 0 and drops it.
 *
 * The kernel never arms a point of its own and its text and stacks lie
 * outside the range a point can name, so the exception is a point or a
 * step the user armed that was held back until the kernel's entry.  It is
 * cleared, and the points are turned off until control goes back to the
 * user, so that it does not come again; it is never reported to the user.
 * This runs on the debug stack, and so calls nothing that takes a lock,
 * sleeps or leaves the stack.
 */
void
amd64_debug_kernel(
	struct amd64_interrupt_frame *frame)
{
	struct amd64_debug_kernel_action action;
	struct amd64_percpu *cpu;
	uintptr_t base;
	uintptr_t top;

	/*
	 * A second exception on the debug stack has overwritten the frame of
	 * the first, so nothing can be resumed.
	 */
	amd64_debug_stack_bounds(&base, &top);
	if (amd64_debug_stack_nested(
	    frame->rsp,
	    frame->rip,
	    (uint64_t)(uintptr_t)amd64_syscall_fast_entry,
	    base,
	    top) != 0)
		HAL_FATAL("nested amd64 debug exception");

	/*
	 * Decides from the status, and clears it.  The status is written back
	 * as it was read, minus the event bits.  BLD (bit 11) and RTM (bit 16)
	 * read as zero when they have happened, so once the debug control
	 * register enables either of them the value written back has to set
	 * them again.
	 */
	amd64_debug_kernel_decide(read_debug_status(), &action);
	write_debug_status(action.status);

	/* Turns the points off until control goes back to the user. */
	cpu = amd64_percpu_current();
	if (action.disarm != 0) {
		__asm__ volatile("movq %0, %%dr7" : : "r"(0ULL));
		cpu->debug_disarmed = 1U;
	}

	/* Stops a single step. */
	frame->rflags &= action.rflags_keep;
}

/*
 * Turns the current task's debug points back on when control goes back to
 * the user after a debug exception in ring 0 turned them off.
 */
void
amd64_debug_user_return(
	void)
{
	struct amd64_percpu *cpu;
	struct amd64_task *task;
	uint64_t control;

	/* Does nothing unless this processor's points were turned off. */
	cpu = amd64_percpu_current();
	if (cpu->debug_disarmed == 0U)
		return;
	cpu->debug_disarmed = 0U;

	/* Takes the control word of the task that is returning. */
	task = current_task;
	control = 0ULL;
	if (task != NULL)
		control = amd64_debug_user_control(task->debug_point_count, task->debug_control);

	/* The addresses were never touched; only the enables went off. */
	__asm__ volatile("movq %0, %%dr7" : : "r"(control));
}

/*
 * Builds the control word one point contributes, or reports that this
 * processor cannot express the point.
 */
static int
debug_point_field(
	const struct hal_debug_point *point,
	unsigned index,
	uint64_t *field)
{
	uint64_t watch;
	uint64_t length;

	/* Rejects a kind this processor does not implement. */
	switch (point->kind) {
	case HAL_DEBUG_KIND_EXECUTE:
		watch = AMD64_DR7_RW_EXECUTE;
		break;
	case HAL_DEBUG_KIND_WRITE:
		watch = AMD64_DR7_RW_WRITE;
		break;
	case HAL_DEBUG_KIND_ACCESS:
		watch = AMD64_DR7_RW_ACCESS;
		break;
	default:
		return -1;
	}

	/*
	 * A point stays in the low canonical half.  The debug registers
	 * match at any privilege level, and a non-canonical address is
	 * not loadable, so an address above that half would trap the
	 * kernel itself.
	 */
	if (!amd64_user_address_valid(point->address))
		return -1;

	/*
	 * An instruction point covers the one instruction at the address.
	 * A data point covers one, two, four or eight bytes, and the
	 * address is a multiple of that length.
	 */
	if (watch == AMD64_DR7_RW_EXECUTE) {
		if (point->length != 1U)
			return -1;
		length = 0ULL;
	} else {
		switch (point->length) {
		case 1U: length = 0ULL; break;
		case 2U: length = 1ULL; break;
		case 8U: length = 2ULL; break;
		case 4U: length = 3ULL; break;
		default: return -1;
		}
		if ((point->address & (uintptr_t)(point->length - 1U)) != 0)
			return -1;
	}
	*field = AMD64_DR7_LOCAL(index) |
	    ((watch | (length << 2)) << AMD64_DR7_FIELD(index));

	/* Succeeded. */
	return 0;
}

/*
 * Gives a task the complete set of debug points it is to run with.
 */
int
hal_task_set_debug_points(
	hal_task_t handle,
	const struct hal_debug_point *points,
	unsigned count)
{
	struct amd64_task *task;
	uint64_t control;
	uint64_t field;
	unsigned index;
	bool enabled;

	task = handle;

	/* Requires a task. */
	if (task == NULL)
		return HAL_ERR_INVALID;

	/* Requires a set this processor has registers for. */
	if (count > HAL_DEBUG_POINT_MAX)
		return HAL_ERR_UNSUPPORTED;

	/* Requires the points a nonempty set names. */
	if (count != 0U && points == NULL)
		return HAL_ERR_INVALID;

	/* Builds the whole control word before any of it is published. */
	control = count != 0U ? (AMD64_DR7_RESERVED | AMD64_DR7_EXACT) : 0ULL;

	/* Process each element required by the operation. */
	for (index = 0; index < count; index++) {
		/* Handles a point this processor cannot express. */
		if (debug_point_field(&points[index], index, &field) != 0)
			return HAL_ERR_UNSUPPORTED;
		control |= field;
	}

	/* Records the accepted set. */
	for (index = 0; index < count; index++)
		task->debug_points[index] = points[index];
	task->debug_point_count = count;
	task->debug_control = control;

	/*
	 * A running task takes them immediately.  Interrupts are off so that
	 * the task stays on one CPU: the registers written and the mark that
	 * says they hold points are of the same CPU.
	 */
	enabled = hal_irq_disable();

	if (task == current_task)
		amd64_debug_load(task);

	if (enabled)
		hal_irq_enable();

	/* Succeeded. */
	return HAL_OK;
}

/*
 * Reports the debug points a task runs with.
 */
int
hal_task_get_debug_points(
	hal_task_t handle,
	struct hal_debug_point *points,
	unsigned capacity,
	unsigned *count)
{
	struct amd64_task *task;
	unsigned index;

	task = handle;

	/* Requires a task and somewhere to report the number. */
	if (task == NULL || count == NULL)
		return HAL_ERR_INVALID;

	/* Requires room for every point the task has. */
	if (task->debug_point_count > capacity)
		return HAL_ERR_INVALID;

	/* Requires somewhere to report the points a nonempty set holds. */
	if (task->debug_point_count != 0U && points == NULL)
		return HAL_ERR_INVALID;

	/* Process each element required by the operation. */
	for (index = 0; index < task->debug_point_count; index++)
		points[index] = task->debug_points[index];
	*count = task->debug_point_count;

	/* Succeeded. */
	return HAL_OK;
}
