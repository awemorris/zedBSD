/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the interrupt depth of the kernel on the host (a thread is
 * switched only at depth 0).
 *
 * The kernel source src/kern/dev/irq.c is included into this file, so the
 * trampoline, the records and the depth run as they are built, over a stub of
 * the HAL.  tests/kern-irq-depth-host-test.sh cuts these out of other sources
 * and includes them as well:
 *  - "clock-entries.inc": kernel_timer_handler() and
 *    kernel_cpu_notify_handler() of src/kern/clock.c;
 *  - "sched-switch.inc": sched_switch_deferred() and its enum,
 *    sched_context_switch() and sched_switch_act() of src/kern/sched/sched.c.
 * Their neighbours (the scheduler's decisions, the clock's timers) are stubs
 * that record the interrupt depth they are called at.
 *
 * It checks that
 *  - the depth is a number for each CPU, entered and left in pairs, nested,
 *    and kern_in_interrupt() reads the CPU it is on;
 *  - a driver's handler runs through the trampoline at depth 1 (2 when
 *    nested), gets its interrupt, acknowledgement and argument, and the depth
 *    is back after it;
 *  - the HAL gets the trampoline and a record, never the handler;
 *  - a removed registration's record stays: a trampoline of it that is still
 *    running does not call the handler, ends the interrupt, and the same
 *    (irq, handler, argument) registered again uses the record again, while
 *    another argument is a new record;
 *  - a message-signalled registration is found by its vector's number, its
 *    removal with kern_irq_unregister_msi() keeps the record, and
 *    kern_irq_detach_msi_sync() (the HAL waited) frees it;
 *  - a refused registration leaves its record invalid, and one that another
 *    registration owns valid; a failing allocation reports ENOMEM;
 *  - after 4096 records one line is written to the log;
 *  - the timer and the notification entries run the decision inside the
 *    depth, give the depth back, and only then call sched_switch_act(); an
 *    entry inside an outer handler calls it at that handler's depth;
 *  - sched_switch_act() makes the switch each action names, and a spill that
 *    found no place yields;
 *  - sched_switch_deferred() puts off at a depth other than 0 with the mark of
 *    its kind, and never at depth 0;
 *  - sched_context_switch() takes the depth off the CPU for the switch and gives
 *    it to the CPU the thread runs on again, also when that is another CPU;
 *    a switch at depth 0 changes nothing; a debug build (CONFIG_VM_COMMIT_VERIFY)
 *    stops on a depth other than 0, and on an exit of the depth below 0.
 *
 * Build and run through tests/kern-irq-depth-host-test.sh.  The last line is
 * "kern-irq-depth-host-test: PASS".
 */

/*
 * The host C library has a sched_yield() of its own, which the sanitizers call;
 * the scheduler's one is renamed here so the two do not meet.
 */
#define sched_yield kern_test_sched_yield

#include "../src/kern/dev/irq.c"

#include "kern/clock.h"
#include "kern/process-timer.h"
#include "kern/random.h"
#include "kern/panic.h"
#include "kern/sched.h"
#include "kern/thread.h"

int printf(const char *, ...);
int strcmp(const char *, const char *);
void abort(void);
int fork(void);
int waitpid(int, int *, int);
void _exit(int);
void *malloc(unsigned long);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define FATAL_MATCHED	42

/* A child of the test sets fatal_message to the message it must stop with. */
static const char *fatal_message;

void
hal_fatal(const char *file, int line, const char *message)
{
	const char *left;
	const char *right;

	if (fatal_message != NULL) {
		left = message;
		right = fatal_message;
		while (*left != '\0' && *left == *right) {
			left++;
			right++;
		}
		if (*left == *right)
			_exit(FATAL_MATCHED);
	}
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

/* The CPU the test runs on, and whether interrupts are on. */
static hal_cpu_id_t current_cpu;
static bool irq_enabled = true;

hal_cpu_id_t
hal_cpu_current(void)
{
	return current_cpu;
}

bool
hal_irq_disable(void)
{
	bool was;

	was = irq_enabled;
	irq_enabled = false;
	return was;
}

void
hal_irq_enable(void)
{
	irq_enabled = true;
}

/* Memory: the number of live blocks, and a countdown to a failure. */
static long live_blocks;
static long frees;
static void *last_freed;
static long fail_after = -1;

/* A call another thread makes while kern_malloc() runs (set by a test). */
static void (*hook_malloc)(void);

void *
kern_malloc(size_t size)
{
	if (hook_malloc != NULL) {
		void (*hook)(void) = hook_malloc;

		hook_malloc = NULL;
		hook();
	}
	if (fail_after == 0)
		return NULL;
	if (fail_after > 0)
		fail_after--;
	live_blocks++;
	return malloc(size);
}

void
kern_free(void *pointer)
{
	if (pointer == NULL)
		return;
	live_blocks--;
	frees++;
	last_freed = pointer;
	free(pointer);
}

/* The log. */
static unsigned log_lines;

void
kern_logf(const char *format, ...)
{
	(void)format;
	log_lines++;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long flags)
{
	(void)lock;
	(void)flags;
}

/* The HAL's interrupt registrations: what the kernel gave it. */
struct hal_registration {
	int irq;
	hal_irq_handler_t handler;
	void *argument;
	int used;
};

#define HAL_SLOTS	8192
static struct hal_registration hal_slots[HAL_SLOTS];
static unsigned hal_used;
static int hal_status;		/* what the next HAL call returns */
static int hal_next_msi = 100;	/* the vector the next MSI gets */
static int hal_eoi_count;
static hal_irq_ack_t hal_eoi_last;
static int hal_detach_status;

/* A call another thread makes while the HAL is inside a call (set by a test). */
static void (*hook_register)(void);
static void (*hook_unregister)(void);
static void (*hook_unregister_msi)(int);
static void (*hook_unregister_msi_first)(int);
static void (*hook_attach)(void);
static void (*hook_detach)(void);

/*
 * When not 0, a registration or attach of a number the HAL already holds is
 * refused as busy, as every port but i386 does.
 */
static int hal_busy_on_taken;

static struct hal_registration *
hal_find(int irq)
{
	unsigned index;

	for (index = 0; index < hal_used; index++)
		if (hal_slots[index].used && hal_slots[index].irq == irq)
			return &hal_slots[index];
	return NULL;
}

static struct hal_registration *
hal_take(int irq, hal_irq_handler_t handler, void *argument)
{
	struct hal_registration *slot;

	CHECK(hal_used < HAL_SLOTS);
	slot = &hal_slots[hal_used++];
	slot->irq = irq;
	slot->handler = handler;
	slot->argument = argument;
	slot->used = 1;
	return slot;
}

int
hal_irq_register(int irq, hal_irq_handler_t func, void *argument)
{
	if (hook_register != NULL) {
		void (*hook)(void) = hook_register;

		hook_register = NULL;
		hook();
	}
	if (hal_status != HAL_OK)
		return hal_status;
	if (hal_busy_on_taken && hal_find(irq) != NULL)
		return HAL_ERR_BUSY;
	(void)hal_take(irq, func, argument);
	return HAL_OK;
}

int
hal_irq_unregister(int irq, hal_irq_handler_t func, void *argument)
{
	struct hal_registration *slot;

	if (hook_unregister != NULL) {
		void (*hook)(void) = hook_unregister;

		hook_unregister = NULL;
		hook();
	}
	if (hal_status != HAL_OK)
		return hal_status;
	slot = hal_find(irq);
	if (slot == NULL || slot->handler != func || slot->argument != argument)
		return HAL_ERR_INVALID;
	slot->used = 0;
	return HAL_OK;
}

int
hal_irq_register_msi(const char *source, hal_irq_handler_t handler,
    void *argument, int *mapped_irq, hal_physaddr_t *mapped_addr,
    uint32_t *mapped_event)
{
	(void)source;
	if (hal_status != HAL_OK)
		return hal_status;
	*mapped_irq = hal_next_msi++;
	*mapped_addr = 0xfee00000;
	*mapped_event = 7;
	(void)hal_take(*mapped_irq, handler, argument);
	return HAL_OK;
}

int
hal_irq_unregister_msi(int mapped_irq)
{
	struct hal_registration *slot;

	if (hook_unregister_msi_first != NULL) {
		void (*hook)(int) = hook_unregister_msi_first;

		hook_unregister_msi_first = NULL;
		hook(mapped_irq);
	}
	if (hal_status != HAL_OK)
		return hal_status;
	slot = hal_find(mapped_irq);
	if (slot == NULL)
		return HAL_ERR_INVALID;
	slot->used = 0;
	if (hook_unregister_msi != NULL) {
		void (*hook)(int) = hook_unregister_msi;

		hook_unregister_msi = NULL;
		hook(mapped_irq);
	}
	return HAL_OK;
}

int
hal_irq_alloc_msi(const char *source, int *mapped_irq,
    hal_physaddr_t *mapped_addr, uint32_t *mapped_event)
{
	(void)source;
	*mapped_irq = hal_next_msi++;
	*mapped_addr = 0xfee00000;
	*mapped_event = 9;
	return HAL_OK;
}

int
hal_irq_attach_msi(int mapped_irq, hal_irq_handler_t handler, void *argument)
{
	if (hook_attach != NULL) {
		void (*hook)(void) = hook_attach;

		hook_attach = NULL;
		hook();
	}
	if (hal_status != HAL_OK)
		return hal_status;
	if (hal_busy_on_taken && hal_find(mapped_irq) != NULL)
		return HAL_ERR_BUSY;
	(void)hal_take(mapped_irq, handler, argument);
	return HAL_OK;
}

int
hal_irq_detach_msi_sync(int mapped_irq, hal_irq_handler_t handler,
    void *argument)
{
	struct hal_registration *slot;

	if (hal_detach_status != HAL_OK)
		return hal_detach_status;
	if (hook_detach != NULL) {
		void (*hook)(void) = hook_detach;

		hook_detach = NULL;
		hook();
	}
	slot = hal_find(mapped_irq);
	if (slot == NULL || slot->handler != handler || slot->argument != argument)
		return HAL_ERR_INVALID;
	slot->used = 0;
	return HAL_OK;
}

int
hal_irq_free_msi(int mapped_irq)
{
	(void)mapped_irq;
	return HAL_OK;
}

int
hal_irq_set_mode(int irq, int trigger, int polarity)
{
	(void)irq; (void)trigger; (void)polarity;
	return HAL_OK;
}

int
hal_irq_set_wake(int irq, bool armed)
{
	(void)irq; (void)armed;
	return HAL_OK;
}

void
hal_irq_mask(int irq)
{
	(void)irq;
}

void
hal_irq_unmask(int irq)
{
	(void)irq;
}

int
hal_irq_get_affinity(int irq, struct hal_cpu_mask *requested,
    struct hal_cpu_mask *effective)
{
	(void)irq;
	(void)requested;
	(void)effective;
	return HAL_ERR_UNSUPPORTED;
}

/*
 * The trace of the clock entries and of the switches: what was called, and at
 * what depth the CPU was.
 */
#define TRACE_MAX 256
static struct {
	const char *what;
	unsigned depth;
} trace[TRACE_MAX];
static unsigned trace_count;

static unsigned
depth_here(void)
{
	return irq_depth[current_cpu];
}

static void
trace_add(const char *what)
{
	CHECK(trace_count < TRACE_MAX);
	trace[trace_count].what = what;
	trace[trace_count].depth = depth_here();
	trace_count++;
}

static void
trace_reset(void)
{
	trace_count = 0;
}

/* The index of the first event named what, or -1. */
static int
trace_find(const char *what)
{
	unsigned index;

	for (index = 0; index < trace_count; index++)
		if (strcmp(trace[index].what, what) == 0)
			return (int)index;
	return -1;
}

void
hal_irq_send_eoi(hal_irq_ack_t acknowledge)
{
	hal_eoi_count++;
	hal_eoi_last = acknowledge;
	if (trace_count < TRACE_MAX)
		trace_add("eoi");
}

/* Stubs of what the clock entries call. */
static enum sched_switch_action decision = SCHED_SWITCH_NONE;

void kern_panic_check_stop(void) { trace_add("panic_check"); }
static void tick_cpu0(void) { trace_add("tick_cpu0"); }
static uint64_t global_next_swap(uint64_t value) { (void)value; return 0; }
uint64_t clock_ticks(void) { return 1000; }
uint64_t process_timer_tick(uint64_t now) { (void)now; return 0; }
void kern_clock_timer_due(uint64_t deadline) { (void)deadline; }
void kern_random_tick(kern_cpu_id_t cpu) { (void)cpu; trace_add("random"); }
static volatile uint64_t cpu_tick_count[HAL_CPU_MAX];
static volatile uint32_t cpu_notify_count[HAL_CPU_MAX];

void
kern_clock_local_irq_counts(uint64_t *tick_total, uint64_t *notify_total)
{
	uint64_t ticks;
	uint64_t notifies;
	unsigned cpu;

	ticks = 0ULL;
	notifies = 0ULL;
	for (cpu = 0U; cpu < HAL_CPU_MAX; cpu++) {
		ticks += atomic_u64_load_acquire(&cpu_tick_count[cpu]);
		notifies += (uint64_t)atomic_raw_load_acquire(
		    &cpu_notify_count[cpu]);
	}
	if (tick_total != NULL)
		*tick_total = ticks;
	if (notify_total != NULL)
		*notify_total = notifies;
}

enum sched_switch_action
sched_clock_cpu(kern_cpu_id_t cpu, uint64_t now)
{
	(void)cpu;
	(void)now;
	trace_add("decide");
	return decision;
}

enum sched_switch_action
sched_cpu_notify(kern_cpu_id_t cpu)
{
	(void)cpu;
	trace_add("decide");
	return decision;
}

/* The scheduler's switch functions the action calls. */
static int spill_moves;

void sched_yield(void) { trace_add("yield"); }
static void sched_preempt(void) { trace_add("preempt"); }
static int place_spill(void) { trace_add("spill"); return spill_moves; }
#if CONFIG_KERN_DESKTOP_BALANCER
static void hint_handoff(void) { trace_add("handoff"); }
#endif

/* The HAL's switch: what the depth was, and where the thread comes back. */
static hal_cpu_id_t resume_cpu;
static unsigned switch_depth;
static unsigned switch_saved;
static int switch_in_interrupt;
static struct thread *switch_thread;

void
hal_task_context_switch(hal_task_t task)
{
	(void)task;
	switch_depth = depth_here();
	switch_in_interrupt = kern_in_interrupt();
	switch_saved = switch_thread != NULL ? switch_thread->irq_depth_saved : 0;
	current_cpu = resume_cpu;
}

#include "clock-entries.inc"

struct sched_cpu {
	unsigned need_resched;
	unsigned preempt;
	unsigned yield_due;
};

#include "sched-switch.inc"

/* A handler of the tests: what it saw. */
static int handler_calls;
static int handler_irq;
static kern_irq_ack_t handler_ack;
static void *handler_arg;
static unsigned handler_depth;
static int handler_in_interrupt;
static void (*handler_inner)(void);

static void
handler_a(int irq, kern_irq_ack_t acknowledge, void *argument)
{
	handler_calls++;
	handler_irq = irq;
	handler_ack = acknowledge;
	handler_arg = argument;
	handler_depth = depth_here();
	handler_in_interrupt = kern_in_interrupt();
	if (handler_inner != NULL)
		handler_inner();
	kern_irq_send_eoi(acknowledge);
}

static void
handler_b(int irq, kern_irq_ack_t acknowledge, void *argument)
{
	(void)irq;
	(void)argument;
	kern_irq_send_eoi(acknowledge);
}

static void
reset_depths(void)
{
	unsigned cpu;

	for (cpu = 0; cpu < HAL_CPU_MAX; cpu++)
		irq_depth[cpu] = 0;
	current_cpu = 0;
	irq_enabled = true;
}

/* Runs the registration the HAL holds for irq, as the HAL does on an interrupt. */
static void
deliver(int irq, hal_irq_ack_t acknowledge)
{
	struct hal_registration *slot;

	slot = hal_find(irq);
	CHECK(slot != NULL);
	slot->handler(irq, acknowledge, slot->argument);
}

/* The depth by itself. */
static void
test_depth(void)
{
	reset_depths();
	CHECK(!kern_in_interrupt());

	/* One level in, two, back. */
	kern_irq_enter();
	CHECK(kern_in_interrupt());
	CHECK(irq_depth[0] == 1);
	kern_irq_enter();
	CHECK(irq_depth[0] == 2);
	kern_irq_exit();
	CHECK(kern_in_interrupt());
	kern_irq_exit();
	CHECK(!kern_in_interrupt());
	CHECK(irq_depth[0] == 0);

	/* The number is of one CPU: another CPU reads its own. */
	kern_irq_enter();
	current_cpu = 1;
	CHECK(!kern_in_interrupt());
	kern_irq_enter();
	CHECK(kern_in_interrupt());
	kern_irq_exit();
	current_cpu = 0;
	CHECK(kern_in_interrupt());
	kern_irq_exit();
	CHECK(irq_depth[0] == 0 && irq_depth[1] == 0);

	/* The read holds interrupts off and restores them as they were. */
	irq_enabled = true;
	(void)kern_in_interrupt();
	CHECK(irq_enabled);
	irq_enabled = false;
	(void)kern_in_interrupt();
	CHECK(!irq_enabled);
	irq_enabled = true;
}

/* An exit without an enter. */
static void
test_underflow(void)
{
	reset_depths();
#ifdef CONFIG_VM_COMMIT_VERIFY
	{
		int status;
		int child;

		fflush(NULL);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			fatal_message = "interrupt depth below zero";
			kern_irq_exit();
			_exit(0);
		}
		CHECK(waitpid(child, &status, 0) == child);
		CHECK(((status >> 8) & 0xff) == FATAL_MATCHED);
	}
#else
	/* Another build leaves the depth at 0. */
	kern_irq_exit();
	CHECK(irq_depth[0] == 0);
#endif
}

/* The inner delivery of the nesting test: the handler of 5 is interrupted by 6. */
static void
deliver_six(void)
{
	handler_inner = NULL;
	deliver(6, 2);
}

/* A driver's handler through the trampoline. */
static void
test_trampoline(void)
{
	unsigned records;
	void *first_argument;
	static int marker;
	static int arg_six;
	static int arg_other;

	reset_depths();
	records = kern_irq_trampoline_records();

	/* The HAL is given the trampoline and a record, not the handler. */
	CHECK(kern_irq_register(5, handler_a, &marker) == 0);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(hal_find(5) != NULL);
	CHECK(hal_find(5)->handler == irq_trampoline);
	CHECK(hal_find(5)->argument != (void *)&marker);
	first_argument = hal_find(5)->argument;

	/* The handler sees its interrupt, token and argument, at depth 1. */
	handler_calls = 0;
	handler_inner = NULL;
	deliver(5, 0x1234);
	CHECK(handler_calls == 1);
	CHECK(handler_irq == 5);
	CHECK(handler_ack == 0x1234);
	CHECK(handler_arg == &marker);
	CHECK(handler_depth == 1);
	CHECK(handler_in_interrupt);
	CHECK(irq_depth[0] == 0);
	CHECK(!kern_in_interrupt());

	/* Nested: a handler that is interrupted by another one runs at depth 2. */
	CHECK(kern_irq_register(6, handler_a, &arg_six) == 0);
	handler_calls = 0;
	handler_inner = deliver_six;
	deliver(5, 1);
	CHECK(handler_calls == 2);
	CHECK(handler_depth == 2);
	CHECK(irq_depth[0] == 0);

	/* The same registration again (a driver's mistake) shares the record. */
	CHECK(kern_irq_trampoline_records() == records + 2);

	/* Unregistering ends it: a run in flight does not call the handler, but ends the interrupt. */
	{
		struct hal_registration saved = *hal_find(5);
		int eoi;

		CHECK(kern_irq_unregister(5, handler_a, &marker) == 0);
		CHECK(hal_find(5) == NULL);
		handler_calls = 0;
		eoi = hal_eoi_count;
		saved.handler(5, 0x77, saved.argument);
		CHECK(handler_calls == 0);
		CHECK(hal_eoi_count == eoi + 1);
		CHECK(hal_eoi_last == 0x77);
		CHECK(irq_depth[0] == 0);

		/* The record was not freed. */
		CHECK(frees == 0);

		/* The same registration again uses the record again. */
		CHECK(kern_irq_register(5, handler_a, &marker) == 0);
		CHECK(hal_find(5)->argument == first_argument);
		CHECK(kern_irq_trampoline_records() == records + 2);
		deliver(5, 3);
		CHECK(handler_calls == 1);

		/* The old trampoline of the record that was reused runs the handler now. */
		handler_calls = 0;
		saved.handler(5, 0x78, saved.argument);
		CHECK(handler_calls == 1);
	}

	/* Another argument, or another handler, is a new record. */
	CHECK(kern_irq_unregister(5, handler_a, &marker) == 0);
	CHECK(kern_irq_register(5, handler_a, &arg_other) == 0);
	CHECK(kern_irq_trampoline_records() == records + 3);
	CHECK(kern_irq_unregister(5, handler_a, &arg_other) == 0);
	CHECK(kern_irq_register(5, handler_b, &marker) == 0);
	CHECK(kern_irq_trampoline_records() == records + 4);
	CHECK(kern_irq_unregister(5, handler_b, &marker) == 0);

	/* Unregistering what was never registered. */
	CHECK(kern_irq_unregister(9, handler_a, &marker) == EINVAL);
	CHECK(kern_irq_unregister(5, handler_b, &arg_other) == EINVAL);

	CHECK(kern_irq_unregister(6, handler_a, &arg_six) == 0);
	CHECK(frees == 0);
	CHECK(irq_depth[0] == 0);
}

/* A refused registration, and memory that runs out. */
static void
test_refused(void)
{
	static int marker;
	struct hal_registration saved;
	unsigned records;
	long blocks;

	reset_depths();
	handler_inner = NULL;

	/* The HAL says no to a new registration: the record it never held is given back. */
	blocks = live_blocks;
	records = kern_irq_trampoline_records();
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_register(20, handler_a, &marker) == EBUSY);
	hal_status = HAL_OK;
	CHECK(hal_find(20) == NULL);
	CHECK(irq_record_find_locked(20, handler_a, &marker) == NULL);
	CHECK(live_blocks == blocks);
	CHECK(kern_irq_trampoline_records() == records);

	/* A later registration with the same names works. */
	handler_calls = 0;
	CHECK(kern_irq_register(20, handler_a, &marker) == 0);
	deliver(20, 1);
	CHECK(handler_calls == 1);

	/* An ended registration's record, refused again, stays invalid. */
	saved.handler = irq_trampoline;
	saved.argument = hal_find(20)->argument;
	CHECK(kern_irq_unregister(20, handler_a, &marker) == 0);
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_register(20, handler_a, &marker) == EBUSY);
	hal_status = HAL_OK;
	CHECK(irq_record_find_locked(20, handler_a, &marker) == saved.argument);
	CHECK(((struct irq_record *)saved.argument)->valid == 0);
	saved.handler(20, 1, saved.argument);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_register(20, handler_a, &marker) == 0);
	deliver(20, 1);
	CHECK(handler_calls == 2);

	/* A second registration of the same thing, refused, does not end the first. */
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_register(20, handler_a, &marker) == EBUSY);
	hal_status = HAL_OK;
	deliver(20, 1);
	CHECK(handler_calls == 3);
	CHECK(kern_irq_unregister(20, handler_a, &marker) == 0);

	/* No memory for a record (arguments no registration has used). */
	{
		static int fresh[3];
		int number;
		uint64_t address;
		uint32_t event;

		blocks = live_blocks;
		fail_after = 0;
		CHECK(kern_irq_register(21, handler_a, &fresh[0]) == ENOMEM);
		CHECK(kern_irq_register_msi("PCI 0000:00:01.0", handler_a,
		    &fresh[1], &number, &address, &event) == ENOMEM);
		CHECK(kern_irq_attach_msi(22, handler_a, &fresh[2]) == ENOMEM);
		fail_after = -1;
		CHECK(live_blocks == blocks);
		CHECK(hal_find(21) == NULL);
		CHECK(hal_find(22) == NULL);
	}
}

/* Message-signalled interrupts. */
static void
test_msi(void)
{
	static int marker;
	static int attach_arg;
	int number;
	int number2;
	uint64_t address;
	uint32_t event;
	unsigned records;
	long freed;
	struct hal_registration saved;

	reset_depths();
	handler_inner = NULL;
	records = kern_irq_trampoline_records();

	/* Registered with the vector: the HAL gets the trampoline. */
	CHECK(kern_irq_register_msi("PCI 0000:00:02.0", handler_a, &marker,
	    &number, &address, &event) == 0);
	CHECK(number >= 100);
	CHECK(address == 0xfee00000 && event == 7);
	CHECK(hal_find(number) != NULL);
	CHECK(hal_find(number)->handler == irq_trampoline);
	CHECK(kern_irq_trampoline_records() == records + 1);
	handler_calls = 0;
	deliver(number, 5);
	CHECK(handler_calls == 1);
	CHECK(handler_depth == 1);
	CHECK(handler_arg == &marker);
	saved = *hal_find(number);

	/* Unregistered by its number: the record stays, and the run in flight ends only the interrupt. */
	freed = frees;
	CHECK(kern_irq_unregister_msi(number) == 0);
	CHECK(frees == freed);
	handler_calls = 0;
	saved.handler(number, 6, saved.argument);
	CHECK(handler_calls == 0);

	/* The same names again use the record again, under the new number. */
	CHECK(kern_irq_register_msi("PCI 0000:00:02.0", handler_a, &marker,
	    &number2, &address, &event) == 0);
	CHECK(number2 != number);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(hal_find(number2)->argument == saved.argument);
	handler_calls = 0;
	deliver(number2, 5);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_unregister_msi(number2) == 0);

	/* A refused registration leaves a record that is free for the next one. */
	hal_status = HAL_ERR_NOMEM;
	CHECK(kern_irq_register_msi("PCI 0000:00:02.0", handler_a, &marker,
	    &number, &address, &event) == ENOMEM);
	hal_status = HAL_OK;
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(kern_irq_unregister_msi(9999) == EINVAL);

	/* Allocated, then attached: a record of the vector's number. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:03.0", &number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(number, handler_a, &attach_arg) == 0);
	CHECK(kern_irq_trampoline_records() == records + 2);
	CHECK(hal_find(number)->handler == irq_trampoline);
	handler_calls = 0;
	deliver(number, 8);
	CHECK(handler_calls == 1);
	CHECK(handler_depth == 1);
	saved = *hal_find(number);

	/* Detaching with the HAL's wait frees the record: nothing runs it any more. */
	hal_detach_status = HAL_ERR_BUSY;
	freed = frees;
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &attach_arg) == EBUSY);
	CHECK(frees == freed);
	CHECK(kern_irq_trampoline_records() == records + 2);
	hal_detach_status = HAL_OK;
	CHECK(kern_irq_detach_msi_sync(number + 1, handler_a, &attach_arg) == EINVAL);
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &attach_arg) == 0);
	CHECK(frees == freed + 1);
	CHECK(last_freed == saved.argument);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(irq_record_find_locked(number, handler_a, &attach_arg) == NULL);
	CHECK(kern_irq_free_msi(number) == 0);

	/* Attached again: a new record. */
	CHECK(kern_irq_attach_msi(number, handler_a, &attach_arg) == 0);
	CHECK(kern_irq_trampoline_records() == records + 2);
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &attach_arg) == 0);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(irq_depth[0] == 0);
}

/* A call that must be refused before anything is made. */
static void
test_arguments(void)
{
	static int arg;
	int number;
	uint64_t address;
	uint32_t event;
	unsigned records;
	long blocks;
	unsigned slots;

	reset_depths();
	records = kern_irq_trampoline_records();
	blocks = live_blocks;
	slots = hal_used;

	/* A handler that is NULL is refused by all three, with no record and no HAL call. */
	CHECK(kern_irq_register(30, NULL, &arg) == EINVAL);
	CHECK(kern_irq_attach_msi(31, NULL, &arg) == EINVAL);
	CHECK(kern_irq_register_msi("PCI 0000:00:04.0", NULL, &arg, &number,
	    &address, &event) == EINVAL);
	CHECK(kern_irq_trampoline_records() == records);
	CHECK(live_blocks == blocks);
	CHECK(hal_used == slots);

	/* A vector without a place for its number is refused too. */
	CHECK(kern_irq_register_msi("PCI 0000:00:04.0", handler_a, &arg, NULL,
	    &address, &event) == EINVAL);
	CHECK(kern_irq_trampoline_records() == records);
	CHECK(live_blocks == blocks);
	CHECK(hal_used == slots);

	/* A new MSI registration the HAL refuses gives its record back. */
	hal_status = HAL_ERR_NOMEM;
	CHECK(kern_irq_register_msi("PCI 0000:00:04.0", handler_a, &arg,
	    &number, &address, &event) == ENOMEM);
	hal_status = HAL_OK;
	CHECK(kern_irq_trampoline_records() == records);
	CHECK(live_blocks == blocks);

	/* So does a new attach. */
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_attach_msi(32, handler_a, &arg) == EBUSY);
	hal_status = HAL_OK;
	CHECK(kern_irq_trampoline_records() == records);
	CHECK(live_blocks == blocks);
}

/* Another thread's registration of the same vector number meanwhile. */
static int race_irq;
static void *race_argument;
static int race_value;

static void
race_register_msi(int mapped_irq)
{
	/* The HAL has released the vector; another driver gets its number at once. */
	race_irq = mapped_irq;
	hal_next_msi = mapped_irq;
	CHECK(kern_irq_attach_msi(mapped_irq, handler_a, &race_value) == 0);
	race_argument = hal_find(mapped_irq)->argument;
}

static void
race_register(void)
{
	/* The registration has ended before the HAL is asked: a delivery now only ends the interrupt. */
	handler_calls = 0;
	deliver(race_irq, 1);
	CHECK(handler_calls == 0);
	CHECK(kern_irq_register(race_irq, handler_a, &race_value) == EBUSY);
}

static void
race_attach(void)
{
	race_argument = NULL;
	CHECK(kern_irq_attach_msi(race_irq, handler_a, &race_value) == 0);
}

static void
test_races(void)
{
	static int first_arg;
	int number;
	uint64_t address;
	uint32_t event;
	struct irq_record *record;
	struct hal_registration *slot;
	long freed;

	reset_depths();
	handler_inner = NULL;

	/* A vector's number reused while kern_irq_unregister_msi() runs keeps the new registration. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:05.0", &number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(number, handler_a, &first_arg) == 0);
	hook_unregister_msi = race_register_msi;
	CHECK(kern_irq_unregister_msi(number) == 0);
	CHECK(race_irq == number);
	record = irq_record_find_locked(number, handler_a, &first_arg);
	CHECK(record != NULL && record->valid == 0 && record->retiring == 0);
	record = irq_record_find_locked(number, handler_a, &race_value);
	CHECK(record != NULL && record->valid == 1 && record->retiring == 0);
	handler_calls = 0;
	deliver(number, 4);
	CHECK(handler_calls == 1);
	CHECK(handler_arg == &race_value);
	CHECK(kern_irq_unregister_msi(number) == 0);
	CHECK(record->valid == 0);

	/* A refusal of the HAL leaves the registrations as they were. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:05.0", &number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(number, handler_a, &first_arg) == 0);
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_unregister_msi(number) == EBUSY);
	hal_status = HAL_OK;
	record = irq_record_find_locked(number, handler_a, &first_arg);
	CHECK(record != NULL && record->valid == 1 && record->retiring == 0);
	handler_calls = 0;
	deliver(number, 4);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_unregister_msi(number) == 0);

	/* A registration of the same names while kern_irq_unregister() waits for the HAL is refused. */
	race_irq = 40;
	CHECK(kern_irq_register(40, handler_a, &race_value) == 0);
	record = irq_record_find_locked(40, handler_a, &race_value);
	hook_unregister = race_register;
	CHECK(kern_irq_unregister(40, handler_a, &race_value) == 0);
	CHECK(record->valid == 0 && record->busy == 0);
	slot = hal_find(40);
	CHECK(slot == NULL);

	/* A refused unregister keeps the registration. */
	CHECK(kern_irq_register(41, handler_a, &race_value) == 0);
	record = irq_record_find_locked(41, handler_a, &race_value);
	hal_status = HAL_ERR_BUSY;
	CHECK(kern_irq_unregister(41, handler_a, &race_value) == EBUSY);
	hal_status = HAL_OK;
	CHECK(record->valid == 1);
	CHECK(kern_irq_unregister(41, handler_a, &race_value) == 0);

	/* An attach of the same names while kern_irq_detach_msi_sync() waits makes a record of its own. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:06.0", &number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(number, handler_a, &first_arg) == 0);
	record = irq_record_find_locked(number, handler_a, &first_arg);
	race_irq = number;
	hook_detach = race_attach;
	freed = frees;
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &first_arg) == 0);
	CHECK(frees == freed + 1);
	CHECK(last_freed == record);
	{
		struct irq_record *other;

		other = irq_record_find_locked(number, handler_a, &race_value);
		CHECK(other != NULL && other != record && other->valid == 1);
	}
	CHECK(kern_irq_unregister_msi(number) == 0);

	/* A detach the HAL refuses puts the record back where it was found. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:07.0", &number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(number, handler_a, &first_arg) == 0);
	record = irq_record_find_locked(number, handler_a, &first_arg);
	hal_detach_status = HAL_ERR_BUSY;
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &first_arg) == EBUSY);
	hal_detach_status = HAL_OK;
	CHECK(irq_record_find_locked(number, handler_a, &first_arg) == record);
	CHECK(record->valid == 1);
	CHECK(kern_irq_detach_msi_sync(number, handler_a, &first_arg) == 0);
	(void)race_argument;
}

/*
 * Calls for the same (irq, handler, argument) while another one is inside
 * the HAL: the later one is refused with EBUSY, and the record is neither
 * freed nor left invalid under a HAL slot.
 */
static int busy_value;
static int busy_value5;	/* only T5 uses it, so no other idle record matches */
static int busy_inner;
static struct irq_record *busy_held;
static unsigned busy_held_was_valid;
static int busy_held_created;
static int busy_number;
static int busy_msi_number;

static void
busy_register_50(void)
{
	busy_inner = kern_irq_register(50, handler_a, &busy_value);
}

static void
busy_unregister_60(void)
{
	busy_inner = kern_irq_unregister(60, handler_a, &busy_value);
}

static void
busy_unregister_61_refused(void)
{
	busy_inner = kern_irq_unregister(61, handler_a, &busy_value);
	hal_status = HAL_ERR_BUSY;	/* the outer registration's HAL call */
}

static void
busy_detach(void)
{
	busy_inner = kern_irq_detach_msi_sync(busy_number, handler_a, &busy_value);
}

static void
busy_register_msi(void)
{
	uint64_t address;
	uint32_t event;

	busy_inner = kern_irq_register_msi("PCI 0000:00:08.0", handler_a,
	    &busy_value5, &busy_msi_number, &address, &event);
}

static void
busy_register_msi_refused(void)
{
	busy_register_msi();
	hal_status = HAL_ERR_BUSY;	/* the outer unregister's HAL call */
}

static void
busy_acquire_63(void)
{
	CHECK(irq_record_acquire(63, handler_a, &busy_value, &busy_held,
	    &busy_held_was_valid, &busy_held_created) == 0);
	CHECK(busy_held_created == 1 && busy_held->busy == 1);
}

static void
test_busy(void)
{
	struct irq_record *record;
	struct hal_registration *slot;
	unsigned records;
	long blocks;
	long freed;
	int outer;
	uint64_t address;
	uint32_t event;

	reset_depths();
	handler_inner = NULL;
	hal_busy_on_taken = 1;

	/* T1: two first registrations at once: the later one is refused, nothing is freed. */
	freed = frees;
	hook_register = busy_register_50;
	outer = kern_irq_register(50, handler_a, &busy_value);
	CHECK(busy_inner == EBUSY);
	CHECK(outer == 0);
	CHECK(frees == freed);
	record = irq_record_find_locked(50, handler_a, &busy_value);
	slot = hal_find(50);
	CHECK(record != NULL && slot != NULL && slot->argument == record);
	CHECK(record->valid == 1 && record->busy == 0);
	handler_calls = 0;
	deliver(50, 1);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_unregister(50, handler_a, &busy_value) == 0);

	/* T2: an unregister inside a second registration's HAL call is refused; the first stands. */
	CHECK(kern_irq_register(60, handler_a, &busy_value) == 0);
	record = irq_record_find_locked(60, handler_a, &busy_value);
	hook_register = busy_unregister_60;
	outer = kern_irq_register(60, handler_a, &busy_value);
	CHECK(busy_inner == EBUSY);
	CHECK(outer == EBUSY);
	slot = hal_find(60);
	CHECK(slot != NULL && slot->argument == record);
	CHECK(record->valid == 1 && record->busy == 0);
	handler_calls = 0;
	deliver(60, 1);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_unregister(60, handler_a, &busy_value) == 0);

	/* T3: an unregister inside a new registration's HAL call is refused; the refused record goes. */
	blocks = live_blocks;
	records = kern_irq_trampoline_records();
	hook_register = busy_unregister_61_refused;
	outer = kern_irq_register(61, handler_a, &busy_value);
	hal_status = HAL_OK;
	CHECK(busy_inner == EBUSY);
	CHECK(outer == EBUSY);
	CHECK(irq_record_find_locked(61, handler_a, &busy_value) == NULL);
	CHECK(hal_find(61) == NULL);
	CHECK(live_blocks == blocks);
	CHECK(kern_irq_trampoline_records() == records);

	/* T4: a detach inside a second attach's HAL call is refused; nothing is freed. */
	CHECK(kern_irq_alloc_msi("PCI 0000:00:09.0", &busy_number, &address, &event) == 0);
	CHECK(kern_irq_attach_msi(busy_number, handler_a, &busy_value) == 0);
	record = irq_record_find_locked(busy_number, handler_a, &busy_value);
	freed = frees;
	hook_attach = busy_detach;
	outer = kern_irq_attach_msi(busy_number, handler_a, &busy_value);
	CHECK(busy_inner == EBUSY);
	CHECK(outer == EBUSY);
	CHECK(frees == freed);
	CHECK(irq_record_find_locked(busy_number, handler_a, &busy_value) == record);
	slot = hal_find(busy_number);
	CHECK(slot != NULL && slot->argument == record);
	CHECK(record->valid == 1 && record->busy == 0);
	handler_calls = 0;
	deliver(busy_number, 1);
	CHECK(handler_calls == 1);
	CHECK(kern_irq_detach_msi_sync(busy_number, handler_a, &busy_value) == 0);
	CHECK(frees == freed + 1);
	CHECK(kern_irq_free_msi(busy_number) == 0);

	/* T5: kern_irq_register_msi() inside an unregister's HAL call does not take the busy record. */
	CHECK(kern_irq_register(62, handler_a, &busy_value5) == 0);
	record = irq_record_find_locked(62, handler_a, &busy_value5);
	records = kern_irq_trampoline_records();
	hook_unregister = busy_register_msi;
	CHECK(kern_irq_unregister(62, handler_a, &busy_value5) == 0);
	CHECK(busy_inner == 0);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(hal_find(busy_msi_number)->argument != record);
	CHECK(irq_record_find_locked(62, handler_a, &busy_value5) == record);
	CHECK(record->valid == 0 && record->busy == 0);
	CHECK(kern_irq_unregister_msi(busy_msi_number) == 0);

	/* T5b: the same, with the unregister refused: the INTx registration stays where it was. */
	CHECK(kern_irq_register(62, handler_a, &busy_value5) == 0);
	CHECK(irq_record_find_locked(62, handler_a, &busy_value5) == record);
	hook_unregister = busy_register_msi_refused;
	outer = kern_irq_unregister(62, handler_a, &busy_value5);
	hal_status = HAL_OK;
	CHECK(outer == EBUSY);
	CHECK(busy_inner == 0);
	CHECK(hal_find(busy_msi_number)->argument != record);
	CHECK(irq_record_find_locked(62, handler_a, &busy_value5) == record);
	CHECK(record->valid == 1 && record->busy == 0);
	CHECK(kern_irq_unregister(62, handler_a, &busy_value5) == 0);
	CHECK(kern_irq_unregister_msi(busy_msi_number) == 0);

	/* T6: a record made meanwhile by a call still inside the HAL: refused, and the new one given back. */
	blocks = live_blocks;
	records = kern_irq_trampoline_records();
	hook_malloc = busy_acquire_63;
	CHECK(kern_irq_register(63, handler_a, &busy_value) == EBUSY);
	CHECK(live_blocks == blocks + 1);
	CHECK(kern_irq_trampoline_records() == records + 1);
	CHECK(irq_record_find_locked(63, handler_a, &busy_value) == busy_held);
	irq_record_finish(busy_held, HAL_ERR_BUSY, busy_held_was_valid,
	    busy_held_created);
	CHECK(live_blocks == blocks);
	CHECK(kern_irq_trampoline_records() == records);
	CHECK(irq_record_find_locked(63, handler_a, &busy_value) == NULL);

	hal_busy_on_taken = 0;
	CHECK(irq_depth[0] == 0);
}

/* Two vectors of one bucket released at once: each release ends its own registrations only. */
static int u1_inner;
static int u1_second;

static void
u1_unregister_second(int mapped_irq)
{
	(void)mapped_irq;
	u1_inner = kern_irq_unregister_msi(u1_second);
}

static void
u1_unregister_second_then_refuse(int mapped_irq)
{
	(void)mapped_irq;
	u1_inner = kern_irq_unregister_msi(u1_second);
	hal_status = HAL_ERR_BUSY;	/* the outer release's HAL call */
}

static void
test_unregister_msi_bucket(void)
{
	static int arg1;
	static int arg2;
	struct irq_record *first;
	struct irq_record *second;
	int number;
	uint64_t address;
	uint32_t event;

	reset_depths();
	CHECK(kern_irq_register_msi("PCI 0000:00:0a.0", handler_a, &arg1,
	    &number, &address, &event) == 0);
	hal_next_msi = number + (int)IRQ_BUCKETS;
	CHECK(kern_irq_register_msi("PCI 0000:00:0b.0", handler_a, &arg2,
	    &u1_second, &address, &event) == 0);
	CHECK(irq_bucket(number) == irq_bucket(u1_second));
	first = irq_record_find_locked(number, handler_a, &arg1);
	second = irq_record_find_locked(u1_second, handler_a, &arg2);
	CHECK(first != NULL && second != NULL);
	hook_unregister_msi = u1_unregister_second;
	CHECK(kern_irq_unregister_msi(number) == 0);
	CHECK(u1_inner == 0);
	CHECK(first->valid == 0 && first->retiring == 0);
	CHECK(second->valid == 0 && second->retiring == 0);

	/* U1b: the release of the other vector does not end the first while its own release is refused. */
	CHECK(kern_irq_register_msi("PCI 0000:00:0a.0", handler_a, &arg1,
	    &number, &address, &event) == 0);
	hal_next_msi = number + (int)IRQ_BUCKETS;
	CHECK(kern_irq_register_msi("PCI 0000:00:0b.0", handler_a, &arg2,
	    &u1_second, &address, &event) == 0);
	first = irq_record_find_locked(number, handler_a, &arg1);
	second = irq_record_find_locked(u1_second, handler_a, &arg2);
	hook_unregister_msi_first = u1_unregister_second_then_refuse;
	CHECK(kern_irq_unregister_msi(number) == EBUSY);
	hal_status = HAL_OK;
	CHECK(u1_inner == 0);
	CHECK(first->valid == 1 && first->retiring == 0);
	CHECK(second->valid == 0 && second->retiring == 0);
	CHECK(kern_irq_unregister_msi(number) == 0);
	CHECK(first->valid == 0);
}

/* The notice at 4096 records. */
static void
test_notice(void)
{
	unsigned index;
	unsigned lines;
	static int arguments[IRQ_RECORDS_NOTICE + 8];

	reset_depths();
	lines = log_lines;
	for (index = 0; index < IRQ_RECORDS_NOTICE + 8; index++)
		CHECK(kern_irq_register(200 + (int)(index % 7), handler_b,
		    &arguments[index]) == 0);
	CHECK(kern_irq_trampoline_records() > IRQ_RECORDS_NOTICE);
	CHECK(log_lines == lines + 1);
}

/* What the timer and the notification entries do around the decision. */
static void
test_entries(void)
{
	unsigned base;
	int at;

	reset_depths();

	/* The tick: eoi, the decision and the random pool inside depth 1; the switch at 0. */
	trace_reset();
	decision = SCHED_SWITCH_YIELD;
	kernel_timer_handler(0, 0x55);
	CHECK(!kern_in_interrupt());
	CHECK(hal_eoi_last == 0x55);
	CHECK(trace[trace_find("eoi")].depth == 1);
	CHECK(trace[trace_find("decide")].depth == 1);
	CHECK(trace[trace_find("random")].depth == 1);
	CHECK(trace[trace_find("tick_cpu0")].depth == 1);
	at = trace_find("yield");
	CHECK(at >= 0);
	CHECK(trace[at].depth == 0);
	CHECK(at == (int)trace_count - 1);
	CHECK(at > trace_find("random"));
	CHECK(at > trace_find("decide"));

	/* The notification: the same. */
	trace_reset();
	decision = SCHED_SWITCH_PREEMPT;
	kernel_cpu_notify_handler(0, 0x56);
	CHECK(!kern_in_interrupt());
	CHECK(hal_eoi_last == 0x56);
	CHECK(trace[trace_find("eoi")].depth == 1);
	CHECK(trace[trace_find("decide")].depth == 1);
	at = trace_find("preempt");
	CHECK(at == (int)trace_count - 1);
	CHECK(trace[at].depth == 0);
	CHECK(at > trace_find("decide"));

	/* No decision: nothing is switched. */
	trace_reset();
	decision = SCHED_SWITCH_NONE;
	kernel_timer_handler(0, 0x57);
	CHECK(trace_find("yield") < 0);
	CHECK(trace_find("preempt") < 0);
	CHECK(trace_find("spill") < 0);
	CHECK(irq_depth[0] == 0);

	/* Inside an outer handler the switch is asked for at that handler's depth. */
	trace_reset();
	decision = SCHED_SWITCH_YIELD;
	kern_irq_enter();
	base = depth_here();
	kernel_timer_handler(0, 0x58);
	CHECK(depth_here() == base);
	at = trace_find("yield");
	CHECK(at >= 0);
	CHECK(trace[at].depth == base);
	CHECK(trace[trace_find("decide")].depth == base + 1);
	kern_irq_exit();
	CHECK(irq_depth[0] == 0);

	/* A CPU other than 0 does not run CPU 0's work. */
	trace_reset();
	decision = SCHED_SWITCH_NONE;
	current_cpu = 2;
	kernel_timer_handler(2, 0x59);
	CHECK(trace_find("tick_cpu0") < 0);
	CHECK(irq_depth[2] == 0);
	current_cpu = 0;
}

/* What sched_switch_act() calls for each action. */
static void
test_act(void)
{
	reset_depths();

	trace_reset();
	sched_switch_act(SCHED_SWITCH_NONE);
	CHECK(trace_count == 0);

	trace_reset();
	sched_switch_act(SCHED_SWITCH_YIELD);
	CHECK(trace_count == 1 && trace[0].what[0] == 'y');

	trace_reset();
	sched_switch_act(SCHED_SWITCH_PREEMPT);
	CHECK(trace_count == 1 && trace[0].what[0] == 'p' && trace[0].what[1] == 'r');

	/* A spill that moved the thread is done; one that found no place yields. */
	trace_reset();
	spill_moves = 1;
	sched_switch_act(SCHED_SWITCH_SPILL);
	CHECK(trace_count == 1 && trace[0].what[0] == 's');
	trace_reset();
	spill_moves = 0;
	sched_switch_act(SCHED_SWITCH_SPILL);
	CHECK(trace_count == 2 && trace[0].what[0] == 's' && trace[1].what[0] == 'y');
}

/* The put-off of a switch asked for inside an interrupt. */
static void
test_deferred(void)
{
	struct sched_cpu cpu;

	reset_depths();

	/* At depth 0 nothing is put off and no mark is made. */
	cpu.need_resched = cpu.preempt = cpu.yield_due = 0;
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_YIELD) == 0);
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_PREEMPT) == 0);
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_MOVE) == 0);
	CHECK(cpu.need_resched == 0 && cpu.preempt == 0 && cpu.yield_due == 0);

	/* Inside an interrupt: put off, with the mark of the kind. */
	kern_irq_enter();
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_YIELD) == 1);
	CHECK(cpu.yield_due == 1 && cpu.need_resched == 1 && cpu.preempt == 0);
	cpu.need_resched = cpu.preempt = cpu.yield_due = 0;
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_PREEMPT) == 1);
	CHECK(cpu.preempt == 1 && cpu.yield_due == 0 && cpu.need_resched == 0);
	cpu.need_resched = cpu.preempt = cpu.yield_due = 0;
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_MOVE) == 1);
	CHECK(cpu.need_resched == 0 && cpu.preempt == 0 && cpu.yield_due == 0);

	/* Another CPU at depth 0 is not put off by this one's depth. */
	current_cpu = 1;
	CHECK(sched_switch_deferred(&cpu, SCHED_DEFER_YIELD) == 0);
	current_cpu = 0;
	kern_irq_exit();
}

/* The depth around one switch. */
static void
test_context_switch(void)
{
	struct thread from;
	struct thread to;
	unsigned log_before;

	reset_depths();
	log_before = 0;
	(void)log_before;
	from.irq_depth_saved = 0;
	to.task = NULL;
	switch_thread = &from;
	resume_cpu = 0;
	switch_depth = 99;

	/* At depth 0 nothing is saved and nothing changes. */
	sched_context_switch(&from, &to);
	CHECK(switch_depth == 0);
	CHECK(!switch_in_interrupt);
	CHECK(switch_saved == 0);
	CHECK(from.irq_depth_saved == 0);
	CHECK(kern_irq_depth_switches() == 0);

	/* Without a current thread (the boot) it switches too. */
	sched_context_switch(NULL, &to);
	CHECK(switch_depth == 0);

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* The debug build stops on a switch at a depth other than 0. */
	{
		int status;
		int child;

		kern_irq_enter();
		fflush(NULL);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			fatal_message = "thread switch inside an interrupt";
			sched_context_switch(&from, &to);
			_exit(0);
		}
		CHECK(waitpid(child, &status, 0) == child);
		CHECK(((status >> 8) & 0xff) == FATAL_MATCHED);
		kern_irq_exit();
	}
#else
	/* Another build moves the depth to the thread, and gives it back where it runs. */
	log_before = log_lines;
	kern_irq_enter();
	kern_irq_enter();
	resume_cpu = 3;
	sched_context_switch(&from, &to);

	/* The switch writes nothing to the log. */
	CHECK(log_lines == log_before);
	CHECK(switch_depth == 0);
	CHECK(!switch_in_interrupt);
	CHECK(switch_saved == 2);
	CHECK(from.irq_depth_saved == 0);
	CHECK(kern_irq_depth_switches() == 1);
	CHECK(current_cpu == 3);
	CHECK(irq_depth[3] == 2);
	CHECK(irq_depth[0] == 0);
	CHECK(kern_in_interrupt());

	/* The handler goes on and counts itself out on that CPU. */
	kern_irq_exit();
	CHECK(log_lines == log_before);
	kern_irq_exit();
	CHECK(!kern_in_interrupt());
	CHECK(irq_depth[3] == 0);

	/* The line is written when the handler counts itself out, once. */
	CHECK(log_lines == log_before + 1);
	{
		unsigned lines = log_lines;

		current_cpu = 0;
		kern_irq_enter();
		resume_cpu = 0;
		sched_context_switch(&from, &to);
		CHECK(log_lines == lines);
		CHECK(kern_irq_depth_switches() == 2);
		kern_irq_exit();
	}

	/* A thread that does not come back (an exit) takes its depth with it. */
	kern_irq_enter();
	resume_cpu = 1;
	sched_context_switch(NULL, &to);
	CHECK(irq_depth[0] == 0);
	CHECK(kern_irq_depth_switches() == 3);
	current_cpu = 0;
#endif
	switch_thread = NULL;
}

int
main(void)
{
	test_depth();
	test_underflow();
	test_trampoline();
	test_refused();
	test_msi();
	test_arguments();
	test_races();
	test_busy();
	test_unregister_msi_bucket();
	test_notice();
	test_entries();
	test_act();
	test_deferred();
	test_context_switch();
	printf("kern-irq-depth-host-test: PASS\n");
	return 0;
}
