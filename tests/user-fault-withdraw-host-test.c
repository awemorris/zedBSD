/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's user fault handler on the host for the traps of a step or
 * a watched point whose tracer has let go.
 *
 * The kernel source src/kern/fault.c is included into this file, so the
 * handler runs as it is built.  Taking the tracer's settings back is a model
 * that answers whether the thread was marked and spends the mark; the signal
 * the handler sends is recorded.
 *
 * It checks that a single-step or debug-point trap of a marked thread is
 * handled with no signal, that the same trap of an unmarked thread makes a
 * SIGTRAP, and that a breakpoint instruction makes a SIGTRAP also when the
 * thread is marked, with the mark left for the return to user mode.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -Iinclude -Iinclude/libc -Isrc -no-pie \
 *      -Wl,--unresolved-symbols=ignore-all \
 *      tests/user-fault-withdraw-host-test.c \
 *      -o build/tmp/user-fault-withdraw-host-test
 *   build/tmp/user-fault-withdraw-host-test
 *
 * The last line is "user-fault-withdraw-host-test: PASS".
 */

#include "../src/kern/fault.c"

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

volatile struct user_fault_probe user_fault_probe;

static struct process process;
static struct thread thread;

/* The IRQ state, the mark, and what the handler did with them. */
static int irq_on;
static int marked;
static unsigned take_backs;
static unsigned signals_sent;
static int sent_signo;
static int sent_code;

struct thread *
thread_current(void)
{
	return &thread;
}

bool
hal_irq_disable(void)
{
	bool was;

	was = irq_on != 0;
	irq_on = 0;
	return was;
}

void hal_irq_enable(void) { irq_on = 1; }
void sched_accounting_kernel_enter(void) { }
void sched_accounting_kernel_leave(void) { }

int
process_trace_withdraw_current(void)
{
	take_backs++;
	if (marked == 0)
		return 0;
	marked = 0;
	return 1;
}

int
signal_send_fault_info(struct thread *target, int signo,
    const struct signal_info *info)
{
	CHECK(target == &thread);
	signals_sent++;
	sent_signo = signo;
	sent_code = info->code;
	return 0;
}

/* Takes one trap of a user-mode thread, marked or not. */
static int
trap(enum hal_trap_cause cause, int mark)
{
	int result;

	thread.proc = &process;
	irq_on = 0;
	marked = mark;
	take_backs = 0;
	signals_sent = 0;
	sent_signo = 0;
	sent_code = 0;
	result = kernel_user_fault_handler(cause, HAL_TRAP_MODE_NONE,
	    0x1000U, 0x2000U, 1U, 0U);
	CHECK(irq_on == 0);
	return result;
}

/* A marked step or watched-point trap makes no signal and spends the mark. */
static void
test_marked(void)
{
	static const enum hal_trap_cause causes[] = {
		HAL_TRAP_CAUSE_SINGLE_STEP, HAL_TRAP_CAUSE_DEBUG_POINT
	};
	unsigned index;

	for (index = 0; index < 2; index++) {
		CHECK(trap(causes[index], 1) == HAL_TRAP_RET_SUCCESS);
		CHECK(signals_sent == 0 && marked == 0);
	}
}

/* With no mark, the same traps are the program's own SIGTRAP. */
static void
test_unmarked(void)
{
	CHECK(trap(HAL_TRAP_CAUSE_SINGLE_STEP, 0) == HAL_TRAP_RET_SUCCESS);
	CHECK(signals_sent == 1 && sent_signo == SIGTRAP && sent_code == TRAP_TRACE);
	CHECK(trap(HAL_TRAP_CAUSE_DEBUG_POINT, 0) == HAL_TRAP_RET_SUCCESS);
	CHECK(signals_sent == 1 && sent_signo == SIGTRAP && sent_code == TRAP_HWBKPT);
}

/* A breakpoint instruction is the program's own, also for a marked thread. */
static void
test_breakpoint(void)
{
	CHECK(trap(HAL_TRAP_CAUSE_BREAKPOINT, 1) == HAL_TRAP_RET_SUCCESS);
	CHECK(signals_sent == 1 && sent_signo == SIGTRAP && sent_code == TRAP_BRKPT);
	CHECK(take_backs == 0 && marked == 1);
}

int
main(void)
{
	test_marked();
	test_unmarked();
	test_breakpoint();
	printf("user-fault-withdraw-host-test: PASS\n");
	return 0;
}
