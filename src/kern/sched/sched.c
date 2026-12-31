/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The per-CPU run queue scheduler.
 *
 * Each CPU owns priority-ordered run queues, a sleep queue for timed
 * sleeps, an idle thread, and a lock.  A thread runs on the CPU whose
 * queue holds it, and threads move freely: an idle CPU takes a waiting
 * thread from a busy CPU's queue.  Only a thread that sched_set_cpu()
 * bound to its CPU stays there.  A thread sleeps by publishing
 * its sleeping state under the CPU lock and switching away without
 * enqueueing itself; wakeups and interrupts move it back to a run
 * queue.  The clock tick expires timed sleeps, accounts CPU time and
 * interval timers, and preempts an exhausted quantum.
 */

#include "kern/sleep.h"
#include "kern/sched.h"
#include "sched_private.h"
#include "kern/atomic.h"
#include "kern/irq.h"
#include "kern/thread.h"
#include "kern/process.h"
#include "kern/resource-limit.h"
#include "kern/signal.h"
#include "kern/lock.h"
#include "kern/kmem.h"
#include "kern/klog.h"
#include "kern/clock.h"
#include "kern/vm-lock.h"
#include <kern/boot.h>
#include <kern/kcrt.h>
#include <kern/platform.h>
#include <kern/sched-place.h>

#include <uapi/errno.h>
#include <hal/hal.h>

#if SCHED_WAKE_LATENCY
#include "kern/clock.h"
#include "kern/klog.h"

/* Diagnostic: wake-to-run latency buckets (<0.1 ms, <1 ms, <5 ms, <12 ms, more), same CPU and cross CPU. */
static struct {
	uint64_t count[2][5];
	uint64_t total_ns[2];
	uint64_t max_ns[2];
	/* Wakeups whose CPU was running another thread, and of those, the ones made while some other CPU was idle. */
	uint64_t busy_home;
	uint64_t busy_home_idle_other;
} wake_latency;

static uint64_t
wake_latency_now(void)
{
	uint64_t counter;
	uint64_t frequency;

	if (!kern_rtc_read_counter(&counter, &frequency) || frequency == 0U)
		return 0U;
	return (counter / frequency) * 1000000000ULL + ((counter % frequency) * 1000000000ULL) / frequency;
}

static void
wake_latency_account(struct thread *next)
{
	uint64_t now;
	uint64_t latency;
	unsigned bucket;
	unsigned kind;

	if (next->sched.woken_at == 0U)
		return;
	now = wake_latency_now();
	latency = now - next->sched.woken_at;
	next->sched.woken_at = 0U;
	kind = next->sched.woken_same_cpu ? 0U : 1U;
	if (latency < 100000ULL)
		bucket = 0U;
	else if (latency < 1000000ULL)
		bucket = 1U;
	else if (latency < 5000000ULL)
		bucket = 2U;
	else if (latency < 12000000ULL)
		bucket = 3U;
	else
		bucket = 4U;
	wake_latency.count[kind][bucket]++;
	wake_latency.total_ns[kind] += latency;
	if (latency > wake_latency.max_ns[kind])
		wake_latency.max_ns[kind] = latency;
}

void
sched_wake_latency_report(void)
{
	unsigned kind;
	uint64_t n;

	for (kind = 0U; kind < 2U; kind++) {
		n = wake_latency.count[kind][0] + wake_latency.count[kind][1] + wake_latency.count[kind][2] +
		    wake_latency.count[kind][3] + wake_latency.count[kind][4];
		kern_logf("sched: wake latency %s: n=%llu avg=%llu us max=%llu us | <0.1ms %llu <1ms %llu <5ms %llu <12ms %llu more %llu\n",
		    kind == 0U ? "same-cpu" : "cross-cpu",
		    (unsigned long long)n,
		    (unsigned long long)(n ? wake_latency.total_ns[kind] / n / 1000U : 0U),
		    (unsigned long long)(wake_latency.max_ns[kind] / 1000U),
		    (unsigned long long)wake_latency.count[kind][0],
		    (unsigned long long)wake_latency.count[kind][1],
		    (unsigned long long)wake_latency.count[kind][2],
		    (unsigned long long)wake_latency.count[kind][3],
		    (unsigned long long)wake_latency.count[kind][4]);
	}
	kern_logf("sched: wake onto a busy CPU %llu, while another CPU was idle %llu\n",
	    (unsigned long long)wake_latency.busy_home,
	    (unsigned long long)wake_latency.busy_home_idle_other);
	kern_memset(&wake_latency, 0, sizeof(wake_latency));
}
#endif

#define SCHED_MIGRATING 0x00000001U
#define SCHED_WAKE_PENDING 0x00000002U
#define SCHED_SLEEP_SWITCHING 0x00000004U
#define SCHED_ONLINE_TIMEOUT 10000000U

/*
 * How long a CPU's core stays in use for placing threads after the CPU left
 * its thread for idle, in milliseconds: long enough to span the short waits
 * of a thread that works in bursts (a frame, a reply), so that its sibling
 * does not take the core for free in between, and well under a quantum.
 */
#define SCHED_PLACE_SETTLE_MS	4U

#if CONFIG_KERN_DESKTOP_BALANCER
/* Where a thread's user streak stops growing instead of wrapping to zero. */
#define SCHED_HINT_STREAK_MAX	0xffffffffU

/* The hint counters of a CPU, in the order of struct sched_hint_counters. */
#define SCHED_HINT_COUNT_HINTS		0U
#define SCHED_HINT_COUNT_MOVES		1U
#define SCHED_HINT_COUNT_REFUSED	2U
#define SCHED_HINT_COUNT_HANDOFFS	3U
#define SCHED_HINT_COUNT_RETRIES	4U
#define SCHED_HINT_COUNT_FAILURES	5U
#define SCHED_HINT_COUNT_STARVED	6U
#define SCHED_HINT_COUNT_KERNEL_HELD	7U
#define SCHED_HINT_COUNTS		8U
#endif

/* What a CPU's tick is charged to (struct sched_cpu's times, hw.cputimes). */
#define SCHED_TIME_USER		0U
#define SCHED_TIME_SYSTEM	1U
#define SCHED_TIME_IDLE		2U
#define SCHED_TIME_OTHER	3U
#define SCHED_TIMES		4U

/*
 * The latency diagnostic: the boot token that turns it on,
 * how often it reports, and why a thread's wait to run is being measured
 * (struct sched's perf_runnable_kind).  A preempted thread is one a wakeup
 * took the CPU from (sched_preempt()); a quantum that ran out is not
 * measured.
 */
#define SCHED_PERF_TOKEN		"kern.perf=1"
#define SCHED_PERF_COMMAND_LINE		"boot.command-line"
#define SCHED_PERF_REPORT_MS		2000U
#define SCHED_PERF_NONE			0U
#define SCHED_PERF_WOKEN		1U
#define SCHED_PERF_PREEMPTED		2U

/*
 * The lockup detector.
 *
 * Each CPU's lockup thread runs every SCHED_LOCKUP_PERIOD_MS and looks at
 * the other CPUs.  A CPU whose clock interrupt has not come for
 * SCHED_LOCKUP_HARD_MS runs with its interrupts off (a spinlock, a wait for
 * another CPU, a bus access that does not end); one whose interrupts come
 * but whose lockup thread has not run for SCHED_LOCKUP_SOFT_MS does not
 * schedule.  A pass that comes more than SCHED_LOCKUP_GAP_MS after the
 * previous one of the same thread finds its own CPU was stopped (a paused
 * virtual machine) and judges nothing.  Both limits stay well under the
 * shortest time the TCO watchdog takes to reset the machine, so the report
 * is in the log first.
 */
#define SCHED_LOCKUP_PERIOD_MS		1000U
#define SCHED_LOCKUP_HARD_MS		10000U
#define SCHED_LOCKUP_SOFT_MS		20000U
#define SCHED_LOCKUP_GAP_MS		3000U

/* The states of the lockup detector (lockup_state). */
#define SCHED_LOCKUP_OFF		0U
#define SCHED_LOCKUP_RUNNING		1U
#define SCHED_LOCKUP_PAUSED		2U

/* What was reported of one CPU and is not over yet (struct sched_cpu's lockup_reported). */
#define SCHED_LOCKUP_NONE		0U
#define SCHED_LOCKUP_HARD		1U
#define SCHED_LOCKUP_SOFT		2U

/* The longest line of a lockup report, and the longest command it shows. */
#define SCHED_LOCKUP_LINE_BYTES		256U
#define SCHED_LOCKUP_COMMAND_BYTES	24U

/*
 * The longest wait to run of one kind in a window of the latency
 * diagnostic.
 *
 * It holds how long the thread waited in counter counts, the uptime in
 * milliseconds when it ran, which thread it was, and how many other
 * threads its CPU switched to first (-1 when another CPU took it).  An
 * empty one has zero counts.
 */
struct sched_perf_longest {
	uint64_t counts;
	uint64_t end_ms;
	struct sched_perf_thread who;
	int ahead;
};

/*
 * One CPU's part of a window of the latency diagnostic.
 *
 * It counts the switches to another thread, the woken and the preempted
 * threads that ran, and the switches that left a woken thread of at least
 * the new thread's priority waiting after the mark asking for its turn was
 * cleared; and keeps the longest wait of each kind.  The CPU lock guards
 * it, and the report empties it.
 */
struct sched_perf_window {
	uint64_t switches;
	uint64_t woken;
	uint64_t preempted;
	uint64_t dropped;
	struct sched_perf_longest woken_longest;
	struct sched_perf_longest preempted_longest;
};

struct sched_cpu {
	struct spinlock lock;
	struct sched_queue run[SCHED_PRIOR_LEVELS];
	/*
	 * Threads woken to run before the thread they found running, in the
	 * order they woke.  Each level is served before the run queue of the
	 * same priority, so a preempted thread put back at the front of its
	 * run queue waits behind every thread woken to preempt it.
	 */
	struct sched_queue woken[SCHED_PRIOR_LEVELS];
	struct sched_queue sleep;
	struct thread *idle;
	struct thread *retired;
	struct thread *current;   /* the thread running on this CPU */
	unsigned need_resched;
	unsigned preempt;         /* a wakeup asked to run before the current thread */
	unsigned yield_due;       /* a quantum ended while preemption was held off */
	unsigned online;
	unsigned preempt_count;   /* kern_preempt_disable() nesting depth */

	/*
	 * The CPU's ticks by what it was doing (SCHED_TIME_*, hw.cputimes).
	 * Only the CPU's own tick adds to them; readers on other CPUs load
	 * them atomically (a u64 is not one access on i386).
	 */
	volatile uint64_t times[SCHED_TIMES];

	/*
	 * The time the CPU's ticks were last charged up to, in ticks.  A tick
	 * charges the time since, which is one tick at the busy rate and more
	 * at the idle one.  Under the lock.
	 */
	uint64_t tick_last;

	/*
	 * Until when the CPU's core counts as in use for placing threads, in
	 * ticks: UINT64_MAX while the CPU runs a thread, the settling time
	 * after it last left one for its idle thread (that thread is likely to
	 * come back here), and 0 before it ran one or while no table of places
	 * is published.  Written by the CPU itself under its lock when it
	 * switches between a thread and idle; read by any CPU without a lock.
	 */
	volatile uint64_t busy_until;

	/*
	 * The latency diagnostic's window, and the CPU's switches to another
	 * thread since boot, which a waiting thread's stamp is compared with
	 * to tell how many ran before it.  Both only with the diagnostic on.
	 */
	struct sched_perf_window perf;
	uint64_t perf_switch_count;

	/*
	 * A running thread being handed to another CPU: by the balancer, to a
	 * CPU of the kind its hint asks for, or at the end of its quantum, from
	 * a core a sibling uses to a whole free one.  It switched away
	 * marked migrating without being queued, and the next thread to run
	 * here, or the next tick, moves its stopped task to handoff_target and
	 * queues it there.  There is one seat: while it is taken no other
	 * handoff starts here.  handoff_retried says the move was refused once,
	 * so that the next refusal hands the thread back to this CPU.  Under
	 * the lock.
	 */
	struct thread *handoff;
	struct thread *sleep_switching;
	hal_cpu_id_t handoff_target;
	unsigned handoff_retried;

	/*
	 * The lockup detector's view of the CPU, in ticks: when its clock
	 * interrupt last came (written by the CPU's own tick), when its
	 * lockup thread last ran (written by that thread), and when that
	 * thread last looked at the other CPUs (only by that thread).  Zero
	 * until the detector starts.  Other CPUs read them without a lock.
	 */
	volatile uint64_t lockup_tick;
	volatile uint64_t lockup_touched;
	uint64_t lockup_checked;

	/*
	 * The program counter the CPU's last clock interrupt interrupted, or
	 * zero where the HAL does not give it.  Written by the CPU's tick.
	 */
	volatile uintptr_t lockup_pc;

	/*
	 * The spinlock the CPU has been waiting for, and since when, once a
	 * wait in spin_lock() lasted past its first look; NULL while it waits
	 * for none.  Written only by the CPU itself, read by any.
	 * lockup_spin_reported says the CPU reported this wait itself.
	 */
	const struct spinlock *volatile lockup_spinning;
	volatile uint64_t lockup_spin_since;
	unsigned lockup_spin_reported;

	/*
	 * The kind of lockup reported of this CPU and not over yet
	 * (SCHED_LOCKUP_NONE, _HARD or _SOFT).  The CPU that changes it with
	 * a compare-and-swap writes the report, so two CPUs never report the
	 * same lockup.
	 */
	volatile unsigned lockup_reported;
#if CONFIG_KERN_DESKTOP_BALANCER

	/*
	 * What was done with the hints on this CPU (SCHED_HINT_COUNT_*).  Each
	 * only grows, added atomically by whoever acts here, and the counters
	 * of all CPUs are summed when read.
	 */
	volatile uint64_t hint_counts[SCHED_HINT_COUNTS];
#endif
};

static struct sched_cpu *scheduler_cpus;
static unsigned scheduler_cpu_count;
static struct hal_cpu_mask scheduler_online_mask;
static volatile unsigned scheduler_round_robin;

/*
 * The CPUs halted in their idle loop with nothing queued.
 *
 * A CPU sets its bit before it halts and clears it when it leaves the idle
 * thread.  A CPU whose tick finds more runnable threads than it can run
 * notifies one of these so that it steals, and a new thread goes to one
 * when its creator's CPU already has work queued.  Read without a lock:
 * a stale bit costs one notification that finds nothing to take.
 */
static struct hal_cpu_mask scheduler_idle_mask;

/*
 * The two tables of the CPUs' places (their cores and speeds), allocated
 * with the first table published and kept for the kernel's life.  The
 * publisher fills the one not published and then publishes it, so a
 * chooser takes one table whole; one slow enough to still read the older
 * table while it is refilled makes one choice from mixed entries, which
 * costs one less good place and nothing else: every entry of either table
 * is valid on its own and a walk of the siblings is bounded.
 */
static struct kern_cpu_place *place_tables[2];

/*
 * Which table of places is published: 0 while none is, so that every CPU
 * counts as its own core of one speed; 1 or 2 for place_tables[0] or [1].
 * The one publisher writes it with release and the choosers read it with
 * acquire.
 */
static volatile unsigned place_table_published;

/*
 * How long a CPU's core stays in use after the CPU left its thread for
 * idle (SCHED_PLACE_SETTLE_MS), in ticks, set by sched_init() before
 * another thread runs and never changed.
 */
static uint64_t place_settle_ticks;

/*
 * Whether the latency diagnostic is on (kern.perf=1), set once by
 * sched_init() before another thread runs and read without a lock.
 */
int sched_perf_active;

/*
 * The frequency of the counter the latency diagnostic measures with, read
 * once when it is turned on.  Zero keeps the diagnostic off.
 */
static uint64_t sched_perf_frequency;

/*
 * The global tick of the last report of the latency diagnostic.  The
 * thread that moves it forward with a compare-and-swap writes the report,
 * so two CPUs never write the same window.
 */
static volatile uint64_t sched_perf_report_tick;

/*
 * The counter at the last report, which measures the window's length.
 * Only the thread that won the report writes it.
 */
static uint64_t sched_perf_report_counter;

/*
 * How long the last report took to write, in counter units, from gathering
 * the windows to the end of its lines; the next report prints it.  The
 * report is written synchronously by whichever thread is returning to user
 * mode, so this is the time that thread lost to the diagnostic, including
 * any time it was preempted meanwhile.  Zero before the first report.
 */
static volatile uint64_t sched_perf_report_cost;

#if CONFIG_KERN_DESKTOP_BALANCER
/*
 * The hints' levels are the scheduler's: the highest a hint gives is the
 * kernel's default and the lowest the scheduler's lowest.
 */
typedef char sched_hint_levels_match[(SCHED_HINT_LEVEL_HIGHEST == SCHED_PRIORITY_DEFAULT &&
    SCHED_HINT_LEVEL_LOWEST == SCHED_PRIOR_LOW) ? 1 : -1];

/*
 * The two tables of the CPUs' kinds, allocated with the first table the
 * balancer publishes and kept for the kernel's life.  The balancer fills
 * the one not published and then publishes it, so a chooser takes one
 * table whole; one slow enough to still read the older table while it is
 * refilled makes one choice from mixed entries, which costs one missed
 * preference and nothing else.
 */
static struct sched_cpu_class *hint_tables[2];

/*
 * Which table is published: 0 while none is, so that no core preference
 * applies (no table yet, or one that does not name both kinds); 1 or 2 for
 * hint_tables[0] or [1].  The one publisher writes it with release and the
 * choosers read it with acquire.
 */
static volatile unsigned hint_table_published;

/*
 * The starvation limit in ticks (SCHED_HINT_STARVE_MS), set by sched_init()
 * before another thread runs and never changed.
 */
static uint64_t hint_starve_ticks;
#endif

/*
 * Whether the lockup detector runs (SCHED_LOCKUP_*): off until
 * sched_lockup_start() has started every CPU's thread, paused while the
 * system sleeps, when no clock interrupt comes.  Read without a lock.
 */
static volatile unsigned lockup_state;

/*
 * The detector's limits in ticks (SCHED_LOCKUP_*_MS), set by
 * sched_lockup_start() before the state says it runs, and never changed.
 */
static uint64_t lockup_period_ticks;
static uint64_t lockup_hard_ticks;
static uint64_t lockup_soft_ticks;
static uint64_t lockup_gap_ticks;

static void send_itimer_signal(struct process *process, int signo);
static struct sched_cpu *sched_cpu_state(hal_cpu_id_t cpu);
static void queue_append(struct sched_queue *queue, struct thread *thread, unsigned kind);
static void queue_remove(struct sched_queue *queue, struct thread *thread) __attribute__((noinline));
static void queue_report_underflow(const struct sched_queue *queue, const struct thread *thread, void *caller);
static void refuse_idle_sleep(const struct thread *thread, const char *entry, void *caller);
static void queue_remove_thread(struct sched_cpu *cpu, struct thread *thread);
static struct thread *pick_next_locked(struct sched_cpu *cpu);
static void complete_retired(struct sched_cpu *cpu);
static int cpu_online(hal_cpu_id_t cpu);
static hal_cpu_id_t choose_cpu(void);
static void notify_cpu(hal_cpu_id_t cpu);
static void switch_without_enqueue(void);
static void queue_prepend(struct sched_queue *queue, struct thread *thread, unsigned kind);
static void wake_enqueue_locked(struct sched_cpu *cpu, struct thread *thread);
static int best_priority_locked(struct sched_cpu *cpu);
static void sched_preempt(void);
static int cpu_has_backlog(const struct sched_cpu *cpu);
static hal_cpu_id_t choose_idle_cpu(hal_cpu_id_t except);
static const struct kern_cpu_place *place_table(void);
static void place_idle_snapshot(uint64_t *idle);
static void place_quiet_snapshot(uint64_t *quiet);
static void place_note_current_locked(struct sched_cpu *cpu, struct thread *next);
static hal_cpu_id_t wake_target_locked(struct sched_cpu *cpu, const struct thread *thread, hal_cpu_id_t id);
static void wake_move(struct thread *thread, struct sched_cpu *old_cpu, hal_cpu_id_t old, hal_cpu_id_t target);
static hal_cpu_id_t place_spill_target_locked(struct sched_cpu *cpu, const struct thread *thread);
static int place_spill(void);
static void complete_handoff(struct sched_cpu *cpu);
static void complete_sleep_switch(struct sched_cpu *cpu);
static void sleep_arm_locked(struct sched_cpu *cpu, struct thread *thread, uint64_t timeout_tick);
static void handoff_back_locked(struct sched_cpu *cpu, struct thread *thread);
static int place_table_valid(const struct kern_cpu_place *places, unsigned count);
static int steal_deferred(hal_cpu_id_t self);
static void idle_mask_set(hal_cpu_id_t cpu);
static void idle_mask_clear(hal_cpu_id_t cpu);
static void leave_idle(struct sched_cpu *cpu, const struct thread *current, hal_cpu_id_t id);
static uint64_t next_deadline(hal_cpu_id_t id);
static int set_affinity_in_place(struct sched_cpu *cpu, struct thread *thread, hal_cpu_id_t id, enum sched_cpu_affinity affinity);
static struct thread *take_stealable_locked(struct sched_cpu *victim);
static struct thread *first_free_thread(struct thread *head);
static int steal_runnable(hal_cpu_id_t self);
static void retarget_migrating(struct thread *thread, struct sched_cpu *old_cpu, hal_cpu_id_t target);
static void charge_cpu_time(struct sched_cpu *cpu, const struct thread *thread, uint64_t ticks);
static void perf_init(void);
static void perf_mark_runnable_locked(struct sched_cpu *cpu, struct thread *thread, unsigned kind);
static void perf_switch_locked(struct sched_cpu *cpu, struct thread *current, struct thread *next);
static void cpu_time_switch(struct thread *current, struct thread *next);
static void perf_note_longest(struct sched_perf_longest *longest, uint64_t counts, const struct thread *thread, int ahead);
static void perf_merge_longest(struct sched_perf_longest *total, const struct sched_perf_longest *longest);
static void perf_report_if_due(void);
static void perf_report(void);
static void lockup_thread_main(void *argument);
static void lockup_check(hal_cpu_id_t self, uint64_t now);
static void lockup_report(const char *headline, uint64_t now);
static void lockup_describe(hal_cpu_id_t id, uint64_t now, char *line, size_t size);
static void lockup_reset(uint64_t now);
#if CONFIG_KERN_DESKTOP_BALANCER
static void hint_charge_tick_locked(struct thread *thread, uint64_t ticks, int kernel);
static void hint_note_wakeup_locked(struct thread *thread);
static void hint_count(struct sched_cpu *cpu, unsigned counter);
static int hint_user_thread(const struct thread *thread);
static int hint_valid(const struct sched_hint *hint);
static int hint_refused_state(const struct thread *thread);
static void queue_level_locked(struct sched_cpu *cpu, struct thread *thread);
static void queue_level_preempted_locked(struct sched_cpu *cpu, struct thread *thread);
static const struct sched_cpu_class *hint_classes(void);
static unsigned hint_cpu_core(hal_cpu_id_t cpu);
static hal_cpu_id_t hint_choose(unsigned core, unsigned mode);
static struct sched_cpu *hint_lock_thread_cpu(struct thread *thread, unsigned long *irq, hal_cpu_id_t *id);
static void hint_inherit(struct thread *thread);
static hal_cpu_id_t hint_place_new(const struct thread *thread);
static unsigned hint_waiting_core_locked(struct sched_cpu *cpu);
static hal_cpu_id_t hint_helper_cpu(unsigned core, hal_cpu_id_t except);
static struct thread *hint_take_stealable_locked(struct sched_cpu *victim, hal_cpu_id_t self);
static int hint_stealable(const struct thread *thread, unsigned self_core, uint64_t now, int *preferred);
static void hint_starve_locked(struct sched_cpu *cpu, const struct thread *running, uint64_t now);
static int hint_movable_locked(const struct thread *thread, hal_cpu_id_t id);
static int hint_move(struct thread *thread, hal_cpu_id_t old, hal_cpu_id_t target);
static int hint_handoff_due_locked(const struct sched_cpu *cpu, const struct thread *thread);
static void hint_handoff(void);
#endif

/*
 * Marks the current user thread as executing in the kernel for accounting.
 */
void
sched_accounting_kernel_enter(
	void)
{
	struct thread *thread;

	/* Only user threads are accounted. */
	thread = curthread;
	if (thread == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->proc == NULL ||
	    thread->proc == &process0)
		return;

	/* Nests the kernel entries. */
	if (thread->accounting_kernel_depth == (unsigned)-1)
		HAL_FATAL("kernel accounting depth overflow");
	thread->accounting_kernel_depth++;
}

/*
 * Marks the current user thread as leaving the kernel for accounting.
 */
void
sched_accounting_kernel_leave(
	void)
{
	struct thread *thread;

	/* Only user threads are accounted. */
	thread = curthread;
	if (thread == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->proc == NULL ||
	    thread->proc == &process0)
		return;

	/* Unnests the kernel entries. */
	if (thread->accounting_kernel_depth == 0)
		HAL_FATAL("kernel accounting depth underflow");
	thread->accounting_kernel_depth--;
}

/*
 * Initializes the scheduler on the boot CPU with thread0 as its idle thread.
 */
void
sched_init(
	void)
{
	unsigned count;
	unsigned cpu;

	/* The scheduler starts on the boot thread. */
	if (curthread == NULL || curthread != &thread0)
		HAL_FATAL("scheduler before process0");

	/*
	 * Allocates one state per CPU.  The count is published last: a timer
	 * tick can already arrive here (sched_clock_cpu), and it must see
	 * either no CPUs or every CPU's state.
	 */
	count = hal_cpu_count();
	if (count == 0 || count > HAL_CPU_MAX)
		HAL_FATAL("invalid scheduler CPU count");
	scheduler_cpus = kern_calloc(count, sizeof(*scheduler_cpus));
	if (scheduler_cpus == NULL)
		HAL_FATAL("scheduler allocation failed");
	for (cpu = 0; cpu < count; cpu++)
		spin_init(&scheduler_cpus[cpu].lock, LOCK_RANK_SCHEDULER,
		    "scheduler CPU");
	atomic_raw_store_release(&scheduler_cpu_count, count);

	/* Brings the boot CPU online with thread0 idling on it. */
	hal_cpu_mask_zero(&scheduler_online_mask);
	scheduler_cpus[0].idle = &thread0;
	scheduler_cpus[0].current = &thread0;
	atomic_raw_store_release(&scheduler_cpus[0].online, 1U);
	hal_cpu_mask_set(&scheduler_online_mask, 0);
	thread0.state = THREAD_RUNNING;
	thread0.sched.cpu = 0;
	thread0.sched.last_cpu = 0;
	thread0.sched.quantum = SCHED_QUANTUM_TICKS;
	scheduler_cpus[0].tick_last = clock_ticks();

	/* Converts how long a left core stays in use to ticks once. */
	place_settle_ticks = kern_ms_to_ticks(SCHED_PLACE_SETTLE_MS);
#if CONFIG_KERN_DESKTOP_BALANCER

	/* Converts the hints' starvation limit to ticks once. */
	hint_starve_ticks = kern_ms_to_ticks(SCHED_HINT_STARVE_MS);
#endif

	/* Turns the latency diagnostic on when the boot line asks for it. */
	perf_init();
}

/*
 * Assigns a new thread to a CPU and moves its task there.
 */
int
sched_prepare_thread(
	struct thread *thread)
{
	hal_cpu_id_t cpu;
#if CONFIG_KERN_DESKTOP_BALANCER
	hal_cpu_id_t placed;
#endif
	int error;
	int usable;

	/* Only a new thread with a task can be prepared. */
	if (thread == NULL ||
	    thread->task == NULL ||
	    thread->state != THREAD_NEW)
		return EINVAL;

	/*
	 * Places the thread where its creator runs when nothing waits there:
	 * a child its parent waits for then runs on a warm cache without an
	 * interrupt to another CPU.  With work already queued there an idle
	 * CPU takes it, and failing that the round-robin choice does.
	 */
	cpu = hal_cpu_current();
	usable = 0;
	if (cpu < scheduler_cpu_count)
		usable = cpu_online(cpu);
	if (usable)
		usable = !cpu_has_backlog(sched_cpu_state(cpu));
	if (!usable)
		cpu = choose_idle_cpu(HAL_CPU_MAX);
#if CONFIG_KERN_DESKTOP_BALANCER

	/* A new user thread starts with its creator's hint and level. */
	hint_inherit(thread);

	/* With work waiting here, an idle CPU of the kind it asks for comes first. */
	if (!usable) {
		placed = hint_place_new(thread);
		if (placed != HAL_CPU_MAX)
			cpu = placed;
	}
#endif
	if (cpu == HAL_CPU_MAX)
		cpu = choose_cpu();
	if (cpu == HAL_CPU_MAX)
		return EAGAIN;
	error = hal_task_transfer(thread->task, cpu);
	if (error != HAL_OK) {
		if (error == HAL_ERR_NOMEM)
			return ENOMEM;
		return EBUSY;
	}

	thread->sched.cpu = cpu;
	thread->sched.last_cpu = cpu;

	/* Reports the prepared thread. */
	return 0;
}

/*
 * Makes a new or sleeping thread runnable on its CPU.
 */
void
sched_add(
	struct thread *thread)
{
	struct sched_cpu *cpu;
	unsigned long irq;

	/* The thread must be unqueued with a valid CPU and priority. */
	if (thread == NULL ||
	    thread->sched.cpu >= scheduler_cpu_count ||
	    thread->sched.queue_kind != SCHED_QUEUE_NONE ||
	    thread->sched.priority < SCHED_PRIOR_HIGH ||
	    thread->sched.priority > SCHED_PRIOR_LOW ||
	    (thread->state != THREAD_NEW && thread->state != THREAD_SLEEPING))
		HAL_FATAL("invalid sched_add");

	/* Queues the thread with a fresh quantum and pokes its CPU. */
	cpu = sched_cpu_state(thread->sched.cpu);
	irq = spin_lock_irqsave(&cpu->lock);

	thread->state = THREAD_RUNNABLE;
	thread->sched.quantum = SCHED_QUANTUM_TICKS;
#if CONFIG_KERN_DESKTOP_BALANCER
	queue_level_locked(cpu, thread);
#endif
	queue_append(&cpu->run[thread->sched.priority], thread,
	    SCHED_QUEUE_RUN);
	cpu->need_resched = 1;

	/* A new or added thread's first run is not a measured wait. */
	perf_mark_runnable_locked(cpu, thread, SCHED_PERF_NONE);

	spin_unlock_irqrestore(&cpu->lock, irq);

	notify_cpu(thread->sched.cpu);
}

/*
 * Removes a thread from whatever queue of its CPU it is on.
 */
void
sched_unlink(
	struct thread *thread)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	hal_cpu_id_t id;

	/* Ignores a missing thread. */
	if (thread == NULL)
		return;

	/* Locks the CPU the thread is on, re-reading it under the lock. */
	for (;;) {
		id = (hal_cpu_id_t)atomic_raw_load_acquire(
		    (volatile unsigned *)&thread->sched.cpu);
		if (id >= scheduler_cpu_count)
			return;
		cpu = sched_cpu_state(id);
		irq = spin_lock_irqsave(&cpu->lock);
		if (id == thread->sched.cpu)
			break;
		spin_unlock_irqrestore(&cpu->lock, irq);
	}

	queue_remove_thread(cpu, thread);

	spin_unlock_irqrestore(&cpu->lock, irq);
}

/*
 * Wakes a sleeping thread.
 *
 * A thread in the middle of a migration remembers the wakeup for its
 * arrival; a thread that is not sleeping is left alone.
 */
void
sched_wakeup(
	struct thread *thread)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	hal_cpu_id_t id;
	hal_cpu_id_t target;

	/* Ignores a missing thread. */
	if (thread == NULL)
		return;

	/* Locks the CPU the thread is on, re-reading it under the lock. */
	for (;;) {
		id = (hal_cpu_id_t)atomic_raw_load_acquire(
		    (volatile unsigned *)&thread->sched.cpu);
		if (id >= scheduler_cpu_count)
			return;
		cpu = sched_cpu_state(id);
		irq = spin_lock_irqsave(&cpu->lock);
		if (id == thread->sched.cpu)
			break;
		spin_unlock_irqrestore(&cpu->lock, irq);
	}

	/* A migrating or mid-switch thread takes the wakeup with it. */
	if ((thread->sched.need_migrate & (SCHED_MIGRATING | SCHED_SLEEP_SWITCHING)) != 0) {
		thread->sched.need_migrate |= SCHED_WAKE_PENDING;
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	/* Only a sleeping thread is woken. */
	if (thread->state != THREAD_SLEEPING) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	/* Moves the thread to its run queue and pokes the CPU. */
	queue_remove_thread(cpu, thread);
	thread->state = THREAD_RUNNABLE;
	thread->sched.wakeup_tick = 0;
#if SCHED_WAKE_LATENCY
	thread->sched.woken_at = wake_latency_now();
	thread->sched.woken_same_cpu = (id == hal_cpu_current());
	if (cpu->current != NULL && (cpu->current->flags & THREAD_FLAG_IDLE) == 0) {
		wake_latency.busy_home++;
		if (choose_idle_cpu(id) != HAL_CPU_MAX)
			wake_latency.busy_home_idle_other++;
	}
#endif

	/*
	 * A thread whose core a sibling uses wakes on a whole free core instead,
	 * leaving runnable and in transit as a stolen thread does.  Interrupts
	 * stay off until it is queued there, so that the waker is not switched
	 * away with the thread in its hands.
	 */
	target = wake_target_locked(cpu, thread, id);
	if (target != HAL_CPU_MAX) {
		thread->sched.need_migrate = SCHED_MIGRATING;
		spin_unlock(&cpu->lock);
		wake_move(thread, cpu, id, target);
		if (irq != 0)
			hal_irq_enable();
		return;
	}
	wake_enqueue_locked(cpu, thread);

	spin_unlock_irqrestore(&cpu->lock, irq);

	notify_cpu(id);
}

/*
 * Wakes a thread from a sleep; the same as sched_wakeup().
 */
void
sched_awake_from_sleep(
	struct thread *thread)
{
	sched_wakeup(thread);
}

/*
 * Interrupts a thread so that it notices a signal or request soon.
 *
 * A sleeping thread is woken; a running one is notified so that it
 * reaches a return-to-user safe point.
 */
void
sched_interrupt(
	struct thread *thread)
{
	hal_cpu_id_t cpu;

	/* Ignores a missing thread. */
	if (thread == NULL)
		return;

	/*
	 * Publishes the interrupt before inspecting scheduler state.  A
	 * target which is still RUNNING can subsequently register a wait;
	 * the generation check in sched_sleep_locked_interruptible() closes
	 * that otherwise lost wakeup.
	 */
	(void)atomic_u64_fetch_add_release(&thread->interrupt_generation, 1U);

	/*
	 * sched_wakeup() is deliberately a no-op for RUNNING/RUNNABLE tasks.
	 * The explicit CPU notification below is what gives those tasks a
	 * prompt return-to-user safe point.  A duplicate notification after
	 * a real wake is harmless and keeps the migration race contained in
	 * the scheduler.
	 */
	sched_wakeup(thread);
	cpu = (hal_cpu_id_t)atomic_raw_load_acquire(
	    (volatile unsigned *)&thread->sched.cpu);
	if (cpu < scheduler_cpu_count && cpu_online(cpu))
		notify_cpu(cpu);
}

/*
 * What a switch that is put off asks the CPU to do later.
 */
enum sched_defer_kind {
	SCHED_DEFER_YIELD,
	SCHED_DEFER_PREEMPT,
	SCHED_DEFER_MOVE
};

/*
 * Puts off a thread switch that was asked for inside an interrupt.
 *
 * The caller holds cpu->lock with interrupts off and calls this before it
 * takes anything off the run queue, so that a put-off switch changes
 * nothing.  Returns 1 when the CPU is inside an interrupt (its interrupt
 * depth is not 0): the switch is not made now, and the CPU keeps a mark for
 * it, which the timer entry (sched_switch_act) or the next preemption point
 * acts on, at most a tick later.  Returns 0 at depth 0.
 *
 * A move to another CPU (a spill or a handoff) leaves no mark: the next
 * tick decides it again.
 *
 * Every entry that queues the running thread and picks another calls this
 * first (sched_yield, sched_preempt, place_spill, hint_handoff); the
 * depth check in sched_context_switch() catches the one that does not.
 */
static int
sched_switch_deferred(
	struct sched_cpu *cpu,
	enum sched_defer_kind kind)
{
	/* Nothing is put off outside an interrupt. */
	if (!kern_in_interrupt())
		return 0;

	/* A yield and a preemption stay due. */
	if (kind == SCHED_DEFER_YIELD) {
		cpu->yield_due = 1;
		cpu->need_resched = 1;
	} else if (kind == SCHED_DEFER_PREEMPT) {
		cpu->preempt = 1;
	}
	return 1;
}

/*
 * Switches from the running thread to the next one: the one place the
 * kernel switches the CPU to another task (the HAL call).
 *
 * The CPU's interrupt depth must be 0 here; the caller has interrupts off.
 * The depth is taken off the CPU for the switch, and given back when this
 * thread runs again (kern_irq_depth_park(): a debug build stops on a depth
 * other than 0; another build moves it to the thread, so the CPU is not left
 * "inside an interrupt" for the threads that run on it next).  A thread that
 * exits does not run again, so its depth is dropped.
 */
static void
sched_context_switch(
	struct thread *current,
	struct thread *next)
{
	unsigned depth;

	/* Takes the depth off the CPU. */
	depth = kern_irq_depth_park();
	if (current != NULL)
		current->irq_depth_saved = depth;

	/* Switches; the thread returns here when it runs again. */
	hal_task_context_switch(next->task);

	/* Resumed, perhaps on another CPU: the depth goes back to that CPU. */
	if (current != NULL) {
		depth = current->irq_depth_saved;
		current->irq_depth_saved = 0;
		kern_irq_depth_unpark(depth);
	}
}

/*
 * Switches to the next runnable thread without requeueing the current one.
 */
void
sched_switch(
	void)
{
	switch_without_enqueue();
}

/*
 * Gives up the CPU to the next runnable thread, requeueing the current one.
 */
void
kern_preempt_disable(void)
{
	struct sched_cpu *cpu;
	bool enabled;

	/* Names the CPU with interrupts off, so the caller cannot move. */
	enabled = hal_irq_disable();
	cpu = sched_cpu_state(hal_cpu_current());
	if (cpu != NULL) {
		spin_lock(&cpu->lock);
		cpu->preempt_count++;
		spin_unlock(&cpu->lock);
	}

	/* Restores the caller's interrupt state. */
	if (enabled)
		hal_irq_enable();
}

void
kern_preempt_enable(void)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	int yield = 0;
	bool enabled;

	/* Names the CPU with interrupts off, so the caller cannot move. */
	enabled = hal_irq_disable();
	cpu = sched_cpu_state(hal_cpu_current());
	if (cpu == NULL) {
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* Leaves one level, noting a switch that waited for the last one. */
	irq = spin_lock_irqsave(&cpu->lock);
	if (cpu->preempt_count > 0u)
		cpu->preempt_count--;
	if (cpu->preempt_count == 0u && cpu->yield_due != 0u) {
		cpu->yield_due = 0;
		yield = 1;
	} else if (cpu->preempt_count == 0u && cpu->preempt != 0u) {
		yield = 2;
	}
	spin_unlock_irqrestore(&cpu->lock, irq);
	if (enabled)
		hal_irq_enable();

	/* A quantum that ended goes to the back; a wakeup that asked goes first. */
	if (yield == 1)
		sched_yield();
	else if (yield == 2)
		sched_preempt();
}

/*
 * Reports the number of the CPU the caller runs on.
 */
unsigned
kern_cpu_current(void)
{
	unsigned cpu;

	/* Asks the HAL, which numbers the CPUs. */
	cpu = (unsigned)hal_cpu_current();

	/* Reports the CPU the caller runs on. */
	return cpu;
}

/*
 * Reports how many CPUs the kernel runs on.
 */
unsigned
kern_cpu_count(void)
{
	/* The kernel runs on every CPU the platform brought up. */
	return hal_cpu_count();
}

/* Test-only: read the current CPU's preempt nesting depth. */
unsigned
sched_test_preempt_count(void)
{
	struct sched_cpu *cpu;
	unsigned n;
	bool enabled;

	/* Names the CPU with interrupts off, so the caller cannot move. */
	enabled = hal_irq_disable();
	n = 0u;
	cpu = sched_cpu_state(hal_cpu_current());
	if (cpu != NULL) {
		spin_lock(&cpu->lock);
		n = cpu->preempt_count;
		spin_unlock(&cpu->lock);
	}

	/* Restores the caller's interrupt state. */
	if (enabled)
		hal_irq_enable();
	return n;
}

void
sched_yield(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	unsigned long ignored;
	bool enabled;

	/* Enters this CPU's run queue with interrupts disabled. */
	enabled = hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;

	/* Inside an interrupt the switch waits, before anything is requeued. */
	if (sched_switch_deferred(cpu, SCHED_DEFER_YIELD)) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* An idle thread giving up the CPU takes the CPU off the idle mask. */
	leave_idle(cpu, current, id);

	/* Requeues a running non-idle thread behind its peers. */
	if (current != NULL &&
	    current->state == THREAD_RUNNING &&
	    (current->flags & THREAD_FLAG_IDLE) == 0) {
		if (current->sched.cpu != id)
			HAL_FATAL("running thread on wrong scheduler CPU");
		current->state = THREAD_RUNNABLE;
		current->sched.quantum = SCHED_QUANTUM_TICKS;
#if CONFIG_KERN_DESKTOP_BALANCER
		queue_level_locked(cpu, current);
#endif
		queue_append(&cpu->run[current->sched.priority], current,
		    SCHED_QUEUE_RUN);
	}

	/* Picks the next thread, falling back to the current one or idle. */
	next = pick_next_locked(cpu);
	if (next == NULL) {
		if (current != NULL && current->state == THREAD_RUNNING)
			next = current;
		else
			next = cpu->idle;
	}

	if (next == NULL)
		HAL_FATAL("yield without idle thread");
	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	if (next->sched.quantum == 0)
		next->sched.quantum = SCHED_QUANTUM_TICKS;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	cpu->preempt = 0;
	spin_unlock(&cpu->lock);

	/* Switches, then retires the thread that exited before us. */
	if (next != current)
		sched_context_switch(current, next);

	/*
	 * Resumed, perhaps on another CPU which stole this thread: the CPU
	 * state is taken afresh, and it is that CPU's retired thread which is
	 * completed.
	 */
	complete_retired(sched_cpu_state(hal_cpu_current()));
	complete_handoff(sched_cpu_state(hal_cpu_current()));
	if (enabled)
		hal_irq_enable();
}

/*
 * Switches to the thread a wakeup put at the front of the run queue.
 *
 * The running thread goes back to the front of its own run queue with
 * the rest of its quantum, behind the woken queue of its priority, so a
 * thread that keeps the CPU busy loses only the time the woken ones run
 * and not its place among its peers.  If nothing of at least its priority
 * is waiting, nothing changes.  The idle thread, or a thread no longer running, takes the
 * ordinary yield.
 */
static void
sched_preempt(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	unsigned long ignored;
	int priority;
	bool enabled;

	/* Enters this CPU's run queue with interrupts disabled. */
	enabled = hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;

	/* Inside an interrupt the switch waits, before anything is taken. */
	if (sched_switch_deferred(cpu, SCHED_DEFER_PREEMPT)) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}
	cpu->preempt = 0;

	/* The idle thread and a thread on its way to sleep yield as usual. */
	if (current == NULL ||
	    current->state != THREAD_RUNNING ||
	    (current->flags & THREAD_FLAG_IDLE) != 0) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		sched_yield();
		return;
	}
	if (current->sched.cpu != id)
		HAL_FATAL("running thread on wrong scheduler CPU");

	/* Keeps the CPU when nothing of at least its priority is waiting. */
	next = NULL;
	priority = best_priority_locked(cpu);
	if (priority >= 0 && priority <= current->sched.priority)
		next = pick_next_locked(cpu);
	if (next == NULL) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* Puts the running thread back at the front with the rest of its quantum. */
	current->state = THREAD_RUNNABLE;
#if CONFIG_KERN_DESKTOP_BALANCER
	queue_level_preempted_locked(cpu, current);
#endif
	queue_prepend(&cpu->run[current->sched.priority], current,
	    SCHED_QUEUE_RUN);
	perf_mark_runnable_locked(cpu, current, SCHED_PERF_PREEMPTED);

	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	if (next->sched.quantum == 0)
		next->sched.quantum = SCHED_QUANTUM_TICKS;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	spin_unlock(&cpu->lock);

	/* Switches, then retires the thread that exited before us. */
	sched_context_switch(current, next);

	/* Resumed, perhaps on another CPU: completes that CPU's retired thread. */
	complete_retired(sched_cpu_state(hal_cpu_current()));
	complete_handoff(sched_cpu_state(hal_cpu_current()));
	if (enabled)
		hal_irq_enable();
}

/*
 * Acts on a wakeup that asked to run before the current thread.
 *
 * The mark is read without the lock: a mark set just after the read is
 * acted on at the next point or tick, and one read as set is checked
 * again under the lock.
 */
void
sched_preempt_point(
	void)
{
	struct sched_cpu *cpu;

	/*
	 * Writes the latency diagnostic's report when one is due.  The way
	 * back to user mode is where a busy CPU's threads come with nothing
	 * held and may sleep.
	 */
	if (sched_perf_active)
		perf_report_if_due();

	cpu = sched_cpu_state(hal_cpu_current());
	if (cpu == NULL ||
	    atomic_raw_load_acquire((volatile unsigned *)&cpu->preempt) == 0U ||
	    cpu->preempt_count != 0u)
		return;
	sched_preempt();
}

/*
 * Retires the current thread and switches away for good.
 *
 * The thread becomes the CPU's retirement candidate, which the next
 * thread to run completes.
 */
void
sched_exit_current(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	unsigned long ignored;

	/* Names the CPU with interrupts off, so the caller cannot move. */
	(void)hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);

	/* Only a non-idle thread on its own CPU can exit. */
	if (current == NULL ||
	    (current->flags & THREAD_FLAG_IDLE) != 0 ||
	    current->sched.cpu != id)
		HAL_FATAL("invalid scheduler exit");

	/*
	 * A newly started task does not return through the previous task's
	 * context switch call.  Retire that predecessor before
	 * this task is allowed to become the next retirement candidate.
	 */
	complete_retired(cpu);
	complete_handoff(cpu);

	/* Marks the thread exiting and picks its successor. */
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;
	if (current->state != THREAD_RUNNING || cpu->retired != NULL)
		HAL_FATAL("invalid scheduler retirement");
	queue_remove_thread(cpu, current);
	current->state = THREAD_EXITING;
	next = pick_next_locked(cpu);
	if (next == NULL)
		next = cpu->idle;
	if (next == NULL || next == current)
		HAL_FATAL("scheduler exit without idle thread");
	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	if (next->sched.quantum == 0)
		next->sched.quantum = SCHED_QUANTUM_TICKS;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	cpu->preempt = 0;
	cpu->retired = current;
	spin_unlock(&cpu->lock);

	/* Switches away; the successor retires us. */
	sched_context_switch(current, next);
	complete_retired(cpu);
	HAL_FATAL("retired thread resumed");
	__builtin_unreachable();
}

/*
 * Handles the clock tick on a CPU.
 *
 * Timed sleeps that expired become runnable, the running user thread is
 * charged the ticks since the last one as CPU time and its interval timers
 * advanced, and an exhausted quantum yields.  CPU 0 also advances the
 * real-time interval timers and reports their nearest expiry.
 *
 * It does not switch threads: it reports what the tick decided, for the
 * entry to act on with sched_switch_act() once the interrupt depth is back.
 */
enum sched_switch_action
sched_clock_cpu(
	hal_cpu_id_t id,
	uint64_t now)
{
	struct sched_cpu *cpu;
	struct thread *thread;
	struct thread *next;
	struct process *expired_process;
	struct process *accounted_process;
	uint64_t accounted_ticks;
	uint64_t elapsed;
	unsigned expired_signals;
	unsigned long irq;
	hal_cpu_id_t helper;
	hal_cpu_id_t spill_target;
#if CONFIG_KERN_DESKTOP_BALANCER
	hal_cpu_id_t preferred;
	unsigned helper_core;
	int handoff;
#endif
	int preempt;
	int wanted;
	int kernel;
	int backlog;
	int waiting;
	int spill;
	int itimer_expired;
	uint64_t real_deadline;
	enum sched_switch_action action;

	expired_process = NULL;
	accounted_process = NULL;
	accounted_ticks = 0;
	expired_signals = 0;
	preempt = 0;

	/* Only the CPU itself handles its tick, and only once online. */
	if (id != hal_cpu_current() || !cpu_online(id))
		return SCHED_SWITCH_NONE;

	/* Finishes a handoff that no successor finished, such as one a new task followed. */
	complete_handoff(sched_cpu_state(id));

	/* Tells the lockup detector that this CPU's clock interrupt came. */
	cpu = sched_cpu_state(id);
	atomic_u64_store_release(&cpu->lockup_tick, now);

	/* Wakes the timed sleepers whose deadline passed. */
	irq = spin_lock_irqsave(&cpu->lock);

	/* The ticks since the last charge: one at the busy rate, more at the idle one. */
	elapsed = 0U;
	if (now > cpu->tick_last)
		elapsed = now - cpu->tick_last;
	cpu->tick_last = now;

	thread = cpu->sleep.head;
	while (thread != NULL) {
		next = thread->sched.next;
		if (thread->sched.wakeup_tick != 0 &&
		    thread->sched.wakeup_tick <= now) {
			queue_remove(&cpu->sleep, thread);
			thread->state = THREAD_RUNNABLE;
			thread->sched.wakeup_tick = 0;
			wake_enqueue_locked(cpu, thread);
		}

		thread = next;
	}

	/* Charges the ticks to what the CPU was doing (hw.cputimes). */
	thread = curthread;
	charge_cpu_time(cpu, thread, elapsed);

	/* Charges the running thread and decides on preemption. */
	if (thread != NULL && thread->state == THREAD_RUNNING) {
		if ((thread->flags & THREAD_FLAG_IDLE) == 0 &&
		    thread->proc != NULL &&
		    thread->proc != &process0) {
			kernel = thread->accounting_kernel_depth != 0;
#if CONFIG_KERN_DESKTOP_BALANCER

			/* Counts the thread's own run time and user streak for the balancer. */
			hint_charge_tick_locked(thread, elapsed, kernel);
#endif

			accounted_ticks = atomic_u64_fetch_add_relaxed(
			    &thread->proc->cpu_ticks, elapsed) + elapsed;
			if (kernel)
				(void)atomic_u64_fetch_add_relaxed(
				    &thread->proc->system_ticks, elapsed);
			else
				(void)atomic_u64_fetch_add_relaxed(
				    &thread->proc->user_ticks, elapsed);
			accounted_process = thread->proc;

			/*
			 * ITIMER_VIRTUAL advances in user mode only.
			 * ITIMER_PROF measures the complete user+system CPU
			 * time of the process.
			 */
			if (!kernel) {
				itimer_expired = process_itimer_tick(thread->proc, 1, elapsed);
				if (itimer_expired)
					expired_signals |= 1U << 1;
			}
			itimer_expired = process_itimer_tick(thread->proc, 2, elapsed);
			if (itimer_expired)
				expired_signals |= 1U << 2;
			if (expired_signals != 0)
				expired_process = thread->proc;
		}

		/* The idle thread yields to any work; others when their quantum ends. */
		if ((thread->flags & THREAD_FLAG_IDLE) != 0) {
			preempt = cpu->need_resched != 0;
		} else if (thread->sched.quantum != 0) {
			if (thread->sched.quantum <= elapsed)
				thread->sched.quantum = 0;
			else
				thread->sched.quantum -= (uint32_t)elapsed;
			if (thread->sched.quantum == 0)
				preempt = 1;
		}
	}

	/*
	 * A yield that was put off inside an interrupt (or while preemption
	 * was held, and nothing took it up) is due now.
	 */
	if (cpu->yield_due != 0u && cpu->preempt_count == 0u) {
		cpu->yield_due = 0;
		if (thread != NULL && thread->state == THREAD_RUNNING)
			preempt = 1;
	}

	/* Honour kern_preempt_disable(): defer the switch while preemption is off. */
	if (preempt && cpu->preempt_count != 0u) {
		cpu->need_resched = 1;
		cpu->yield_due = 1;
		preempt = 0;
	}

#if CONFIG_KERN_DESKTOP_BALANCER

	/* Lets one user thread that waited too long behind this one run a quantum. */
	if (thread != NULL &&
	    thread->state == THREAD_RUNNING &&
	    (thread->flags & THREAD_FLAG_IDLE) == 0)
		hint_starve_locked(cpu, thread, now);
#endif

	/*
	 * A wakeup that asked to run first and was not acted on since (the
	 * current thread has not been back to user mode) is acted on now.
	 */
	wanted = !preempt &&
	    cpu->preempt != 0u &&
	    cpu->preempt_count == 0u &&
	    thread != NULL &&
	    (thread->flags & THREAD_FLAG_IDLE) == 0;

	/*
	 * A busy CPU with threads still waiting behind the running one hands
	 * one of them to an idle CPU, which steals it from the queue.  Once
	 * a tick is soon enough: a thread placed here for a parent that
	 * blocks at once is gone before the tick, and only a parent that
	 * keeps running leaves its child waiting this long.
	 */
	backlog = 0;
	if (thread != NULL && (thread->flags & THREAD_FLAG_IDLE) == 0) {
		waiting = best_priority_locked(cpu);
		if (waiting >= 0)
			backlog = 1;
	}

	/* A quantum that ended with nothing waiting here may hand its thread to a better core. */
	spill = 0;
	if (preempt && !backlog) {
		spill_target = place_spill_target_locked(cpu, thread);
		if (spill_target != HAL_CPU_MAX)
			spill = 1;
	}
#if CONFIG_KERN_DESKTOP_BALANCER

	/* The kind of core the first waiting thread asks for, for the helper. */
	helper_core = SCHED_HINT_CORE_ANY;
	if (backlog)
		helper_core = hint_waiting_core_locked(cpu);

	/* A running thread marked for a handoff goes when nothing else switches now. */
	handoff = 0;
	if (!preempt && !wanted)
		handoff = hint_handoff_due_locked(cpu, thread);
#endif

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Wakes one idle CPU to take a waiting thread. */
	if (backlog) {
		helper = choose_idle_cpu(id);
#if CONFIG_KERN_DESKTOP_BALANCER

		/* An idle CPU of the kind the first waiting thread asks for comes first. */
		preferred = hint_helper_cpu(helper_core, id);
		if (preferred != HAL_CPU_MAX)
			helper = preferred;
#endif
		if (helper != HAL_CPU_MAX)
			notify_cpu(helper);
	}

	/* Applies the CPU limit and sends the expired interval timer signals. */
	if (accounted_process != NULL)
		resource_limit_cpu_tick(accounted_process, accounted_ticks);
	if (expired_process != NULL) {
		if (expired_signals & 2U)
			send_itimer_signal(expired_process, SIGVTALRM);
		if (expired_signals & 4U)
			send_itimer_signal(expired_process, SIGPROF);
	}

	/*
	 * ITIMER_REAL is wall-clock based, so CPU 0 advances all armed state
	 * in one registry pass rather than repeatedly searching by PID.
	 */
	if (id == 0) {
		real_deadline = process_itimer_real_tick_all(now);
		kern_clock_timer_due(real_deadline);
	}
	action = SCHED_SWITCH_NONE;
	if (spill)
		action = SCHED_SWITCH_SPILL;
	else if (preempt)
		action = SCHED_SWITCH_YIELD;
	else if (wanted)
		action = SCHED_SWITCH_PREEMPT;
#if CONFIG_KERN_DESKTOP_BALANCER
	else if (handoff)
		action = SCHED_SWITCH_HANDOFF;
#endif
	return action;
}

/*
 * Acts on what a timer tick or a notification decided.
 *
 * The entry calls it after the interrupt depth is back.  Inside an outer
 * interrupt (a handler that enabled interrupts) the depth is not 0 yet, and
 * each switch below puts itself off by itself.
 */
void
sched_switch_act(
	enum sched_switch_action action)
{
	int moved;

	switch (action) {
	case SCHED_SWITCH_SPILL:
		/* Hands the thread over, or ends its quantum here when the place was taken meanwhile. */
		moved = place_spill();
		if (!moved)
			sched_yield();
		break;
	case SCHED_SWITCH_YIELD:
		sched_yield();
		break;
	case SCHED_SWITCH_PREEMPT:
		sched_preempt();
		break;
	case SCHED_SWITCH_HANDOFF:
#if CONFIG_KERN_DESKTOP_BALANCER
		hint_handoff();
#endif
		break;
	case SCHED_SWITCH_NONE:
	default:
		break;
	}
}

/*
 * Yields the CPU on behalf of the HAL.
 */
void
kernel_yield_task(
	void)
{
	sched_yield();
}

/*
 * Sleeps the current thread until a task notification arrives.
 *
 * A notification that arrived before the wait returns at once.
 */
void
sched_wait_task(
	void)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	unsigned long ignored;
	bool enabled;
	int recorded;

	enabled = hal_irq_disable();

	/* Only a non-idle thread on its own CPU can wait. */
	thread = curthread;
	if (thread == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->sched.cpu != hal_cpu_current())
		HAL_FATAL("invalid task wait");

	/* Consumes an earlier notification without sleeping. */
	cpu = sched_cpu_state(thread->sched.cpu);
	if (cpu->sleep_switching != NULL)
		complete_sleep_switch(cpu);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;
	if (thread->notify_pending != 0) {
		thread->notify_pending = 0;
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* Sleeps without a deadline. */
	if (thread->state != THREAD_RUNNING)
		HAL_FATAL("waiting task is not running");
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		"task",
		0U);
	sleep_arm_locked(cpu, thread, 0);
	spin_unlock(&cpu->lock);
	switch_without_enqueue();
	thread_wait_end(thread, recorded);
	if (enabled)
		hal_irq_enable();
}

/*
 * Notifies a task: wakes it from a task wait, or remembers the notification.
 */
void
sched_notify_task(
	hal_task_t task)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	unsigned long irq;
	hal_cpu_id_t id;
	int runnable;

	runnable = 0;

	/* Ignores a missing task or one without a thread. */
	if (task == NULL)
		return;
	thread = hal_task_get_private(task);
	if (thread == NULL)
		return;

	/* Locks the CPU the thread is on, re-reading it under the lock. */
	for (;;) {
		id = (hal_cpu_id_t)atomic_raw_load_acquire(
		    (volatile unsigned *)&thread->sched.cpu);
		if (id >= scheduler_cpu_count)
			return;
		cpu = sched_cpu_state(id);
		irq = spin_lock_irqsave(&cpu->lock);
		if (id == thread->sched.cpu)
			break;
		spin_unlock_irqrestore(&cpu->lock, irq);
	}

	/* Wakes a sleeper; otherwise remembers the notification. */
	if ((thread->sched.need_migrate & (SCHED_MIGRATING | SCHED_SLEEP_SWITCHING)) != 0) {
		thread->sched.need_migrate |= SCHED_WAKE_PENDING;
		thread->notify_pending = 1;
	} else if (thread->state == THREAD_SLEEPING) {
		queue_remove_thread(cpu, thread);
		thread->state = THREAD_RUNNABLE;
		thread->sched.wakeup_tick = 0;
		wake_enqueue_locked(cpu, thread);
		runnable = 1;
	} else if (thread->state == THREAD_RUNNING ||
	    thread->state == THREAD_RUNNABLE) {
		/* Preserves a notification delivered before sched_wait_task(). */
		thread->notify_pending = 1;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	if (runnable)
		notify_cpu(id);
}

/*
 * Waits for a task notification on behalf of the HAL.
 */
void
kernel_wait_task(
	void)
{
	sched_wait_task();
}

/*
 * Notifies a task on behalf of the HAL.
 */
void
kernel_notify_task(
	hal_task_t task)
{
	sched_notify_task(task);
}

/*
 * Sleeps the current thread until a wakeup or a tick deadline.
 *
 * A zero deadline sleeps until woken.
 */
void
sched_sleep(
	uint64_t timeout_tick)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	unsigned long ignored;
	bool enabled;
	int recorded;

	enabled = hal_irq_disable();

	/* Only a thread on its own CPU can sleep. */
	thread = curthread;
	if (thread == NULL || thread->sched.cpu != hal_cpu_current())
		HAL_FATAL("invalid scheduler sleep");

	/* Not the idle thread, which has nothing to switch to and would stay on the sleep queue. */
	refuse_idle_sleep(thread, "sched_sleep", __builtin_return_address(0));

	/* Publishes the sleep, with the deadline on the sleep queue. */
	cpu = sched_cpu_state(thread->sched.cpu);
	if (cpu->sleep_switching != NULL)
		complete_sleep_switch(cpu);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		NULL,
		0U);
	sleep_arm_locked(cpu, thread, timeout_tick);
	spin_unlock(&cpu->lock);
	switch_without_enqueue();
	thread_wait_end(thread, recorded);
	if (enabled)
		hal_irq_enable();
}

/*
 * Sleeps the current thread, releasing a condition lock while it sleeps.
 *
 * The lock is held again on return, and the caller's interrupt state is
 * restored: the context switch preserves RFLAGS, so without this a thread
 * would resume with interrupts disabled and keep running that way until its
 * next sleep -- on the BSP that starves the global tick (kernel_ticks) and
 * every tick-deadline sleep in the system.
 */
void
sched_sleep_locked(
	uint64_t timeout_tick,
	struct spinlock *condition_lock)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	bool enabled;
	int recorded;

	thread = curthread;

	enabled = hal_irq_disable();

	/* Only a thread on its own CPU can sleep, and it needs a lock. */
	if (thread == NULL ||
	    condition_lock == NULL ||
	    thread->sched.cpu != hal_cpu_current())
		HAL_FATAL("invalid locked sleep");

	/* Not the idle thread, which has nothing to switch to and would stay on the sleep queue. */
	refuse_idle_sleep(thread, "sched_sleep_locked", __builtin_return_address(0));

	/* Publishes the sleep before dropping the condition lock. */
	cpu = sched_cpu_state(thread->sched.cpu);
	if (cpu->sleep_switching != NULL)
		complete_sleep_switch(cpu);
	spin_lock(&cpu->lock);
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		NULL,
		0U);
	sleep_arm_locked(cpu, thread, timeout_tick);
	spin_unlock(condition_lock);
	spin_unlock(&cpu->lock);
	switch_without_enqueue();
	thread_wait_end(thread, recorded);
	spin_lock(condition_lock);
	if (enabled)
		hal_irq_enable();
}

/*
 * Sleeps like sched_sleep_locked() unless an interrupt arrived meanwhile.
 *
 * The caller passes the interrupt generation it observed before deciding
 * to sleep; a newer generation refuses the sleep and returns 1.
 */
int
sched_sleep_locked_interruptible(
	uint64_t timeout_tick,
	struct spinlock *condition_lock,
	uint64_t observed_generation)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	bool enabled;
	int recorded;

	thread = curthread;

	enabled = hal_irq_disable();

	/* Only a thread on its own CPU can sleep, and it needs a lock. */
	if (thread == NULL ||
	    condition_lock == NULL ||
	    thread->sched.cpu != hal_cpu_current())
		HAL_FATAL("invalid interruptible locked sleep");

	/* Not the idle thread, which has nothing to switch to and would stay on the sleep queue. */
	refuse_idle_sleep(thread, "sched_sleep_locked_interruptible", __builtin_return_address(0));
	cpu = sched_cpu_state(thread->sched.cpu);
	if (cpu->sleep_switching != NULL)
		complete_sleep_switch(cpu);
	spin_lock(&cpu->lock);

	/*
	 * sched_interrupt() advances the latch before attempting
	 * sched_wakeup().  Holding the scheduler lock makes this comparison
	 * and publication of the sleeping state one atomic handoff from the
	 * waker's point of view.
	 */
	if (atomic_u64_load_acquire(&thread->interrupt_generation) !=
	    observed_generation) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return 1;
	}

	/* Publishes the sleep before dropping the condition lock. */
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		NULL,
		1U);
	sleep_arm_locked(cpu, thread, timeout_tick);
	spin_unlock(condition_lock);
	spin_unlock(&cpu->lock);
	switch_without_enqueue();
	thread_wait_end(thread, recorded);
	spin_lock(condition_lock);
	if (enabled)
		hal_irq_enable();

	/* Reports a completed sleep. */
	return 0;
}

/*
 * Sleeps like sched_sleep_locked(), calling a notifier once asleep.
 */
void
sched_sleep_locked_notify(
	uint64_t timeout_tick,
	struct spinlock *condition_lock,
	void (*notify)(void *),
	void *argument)
{
	struct thread *thread;
	struct sched_cpu *cpu;
	bool enabled;
	int recorded;

	thread = curthread;

	enabled = hal_irq_disable();

	/* Only a thread on its own CPU can sleep, and it needs a lock and notifier. */
	if (thread == NULL ||
	    condition_lock == NULL ||
	    notify == NULL ||
	    thread->sched.cpu != hal_cpu_current())
		HAL_FATAL("invalid notifying locked sleep");

	/* Not the idle thread, which has nothing to switch to and would stay on the sleep queue. */
	refuse_idle_sleep(thread, "sched_sleep_locked_notify", __builtin_return_address(0));

	/* Publishes the sleep before dropping the condition lock. */
	cpu = sched_cpu_state(thread->sched.cpu);
	if (cpu->sleep_switching != NULL)
		complete_sleep_switch(cpu);
	spin_lock(&cpu->lock);
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		NULL,
		0U);
	sleep_arm_locked(cpu, thread, timeout_tick);
	spin_unlock(condition_lock);
	spin_unlock(&cpu->lock);

	/*
	 * The scheduler already regards this task as sleeping, so an
	 * observer cannot see the notification while the final user thread
	 * is runnable.  This callback only publishes that fact; it must not
	 * wake thread itself, because switch_without_enqueue() still owns
	 * the pending context switch.
	 */
	notify(argument);
	switch_without_enqueue();
	thread_wait_end(thread, recorded);
	spin_lock(condition_lock);
	if (enabled)
		hal_irq_enable();
}

/*
 * Reads the global tick count.
 */
uint64_t
sched_ticks(
	void)
{
	uint64_t ticks;

	/* The clock's time, read now. */
	ticks = clock_ticks();

	/* Reports the tick count. */
	return ticks;
}

/*
 * Reads one CPU's ticks since boot by what it was doing (hw.cputimes).
 *
 * A CPU that never came online reads all zero.  Returns 0, or ENOENT for a
 * CPU the scheduler does not have.
 */
int
sched_cpu_time(
	hal_cpu_id_t cpu,
	struct sched_cpu_time *time)
{
	struct sched_cpu *state;
	unsigned count;

	/* A CPU the scheduler does not have (or none yet, before it starts). */
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	if (scheduler_cpus == NULL || cpu >= count)
		return ENOENT;

	/* Each count, loaded whole. */
	state = &scheduler_cpus[cpu];
	time->user = atomic_u64_load_acquire(&state->times[SCHED_TIME_USER]);
	time->system = atomic_u64_load_acquire(&state->times[SCHED_TIME_SYSTEM]);
	time->idle = atomic_u64_load_acquire(&state->times[SCHED_TIME_IDLE]);
	time->other = atomic_u64_load_acquire(&state->times[SCHED_TIME_OTHER]);

	/* Succeeded: the CPU's ticks. */
	return 0;
}

/*
 * Tests whether the current CPU has a runnable thread queued.
 */
int
sched_has_runnable(
	void)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	int priority;
	int found;

	found = 0;

	/* Checks every priority level under the CPU lock. */
	cpu = sched_cpu_state(hal_cpu_current());
	irq = spin_lock_irqsave(&cpu->lock);

	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW;
	     priority++) {
		if (cpu->woken[priority].head != NULL ||
		    cpu->run[priority].head != NULL) {
			found = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Reports whether a thread is queued. */
	return found;
}

/*
 * Runs the idle loop of the current CPU forever.
 */
void
sched_idle(
	void)
{
	struct thread *idle;
	hal_cpu_id_t cpu;
	uint64_t deadline;
	int stolen;

	idle = curthread;
	stolen = 0;

	/* Only the CPU's idle thread idles. */
	cpu = hal_cpu_current();
	if (idle == NULL ||
	    (idle->flags & THREAD_FLAG_IDLE) == 0 ||
	    idle->sched.cpu != cpu)
		HAL_FATAL("invalid idle context");

	/* Runs queued work, then halts until the next interrupt. */
	for (;;) {
		(void)hal_irq_disable();
		complete_handoff(sched_cpu_state(cpu));
		if (sched_has_runnable())
			sched_switch();
		if (curthread != idle)
			HAL_FATAL("idle resumed on foreign task");

		/* Takes waiting work from a busier CPU rather than halting. */
		stolen = steal_runnable(cpu);
		if (stolen) {
			sched_switch();
			continue;
		}

		/*
		 * Halts as a CPU that others may hand work to (suspended to idle
		 * during a system sleep), its tick slowed down while no deadline
		 * it watches is near.
		 */
		idle_mask_set(cpu);
		deadline = next_deadline(cpu);
		kern_clock_tick_idle(cpu, deadline);
		kern_sleep_idle(cpu);
		idle_mask_clear(cpu);
		sched_switch();
	}
}

/*
 * Brings a secondary CPU online with the current thread as its idle thread.
 */
void
sched_secondary_init(
	hal_cpu_id_t id)
{
	struct sched_cpu *cpu;
	struct thread *idle;

	/* Only a secondary CPU's own idle thread may enter. */
	idle = curthread;
	if (id == 0 ||
	    id != hal_cpu_current() ||
	    id >= scheduler_cpu_count ||
	    idle == NULL ||
	    (idle->flags & THREAD_FLAG_IDLE) == 0 ||
	    idle->sched.cpu != id)
		HAL_FATAL("invalid secondary scheduler entry");

	/* Publishes the CPU as online. */
	cpu = sched_cpu_state(id);
	spin_lock(&cpu->lock);
	if (cpu->idle != NULL || cpu->online)
		HAL_FATAL("secondary scheduler initialized twice");
	cpu->idle = idle;
	cpu->current = idle;
	cpu->tick_last = clock_ticks();
	atomic_raw_store_release(&cpu->online, 1U);
	(void)atomic_u64_fetch_or_release(
	    &scheduler_online_mask.bits[id / 64U],
	    (uint64_t)1U << (id % 64U));
	spin_unlock(&cpu->lock);

	/* Idles from now on. */
	hal_irq_enable();
	sched_idle();
}

/*
 * Waits until every CPU the HAL reports ready is online in the scheduler.
 */
int
sched_wait_others_online(
	void)
{
	struct hal_cpu_mask ready;
	unsigned timeout;
	hal_cpu_id_t cpu;

	/* Polls the online mask against the ready mask for a bounded time. */
	hal_cpu_ready_mask(&ready);
	for (timeout = 0; timeout < SCHED_ONLINE_TIMEOUT; timeout++) {
		for (cpu = 0; cpu < scheduler_cpu_count; cpu++) {
			if (hal_cpu_mask_test(&ready, cpu) &&
			    !hal_cpu_mask_test(&scheduler_online_mask, cpu))
				break;
		}

		if (cpu == scheduler_cpu_count)
			return 0;
		hal_compiler_barrier();
	}

	/* Reports a CPU that never came online. */
	return ETIMEDOUT;
}

/*
 * Publishes the description of every CPU for placing threads.
 *
 * The table is copied, so the caller may change or free its own.  A table
 * that does not describe the scheduler's CPUs, names a rank above the
 * fastest, or whose siblings do not form rings withdraws the published
 * one: every CPU is then its own core of one speed, as before any table.
 */
void
sched_cpu_places_set(
	const struct kern_cpu_place *places,
	unsigned count)
{
	struct kern_cpu_place *tables;
	unsigned published;
	unsigned slot;
	int valid;

	/* A table that does not describe every CPU withdraws the places. */
	if (places == NULL || count == 0U || count != scheduler_cpu_count) {
		atomic_raw_store_release(&place_table_published, 0U);
		return;
	}

	/* A table with a rank out of range, or siblings that do not close into rings, withdraws them too. */
	valid = place_table_valid(places, count);
	if (!valid) {
		kern_logf("sched: the CPU places do not form cores; placing by number\n");
		atomic_raw_store_release(&place_table_published, 0U);
		return;
	}

	/* Allocates the two tables with the first table published. */
	if (place_tables[0] == NULL) {
		tables = kern_calloc(2U * scheduler_cpu_count, sizeof(*tables));
		if (tables == NULL) {
			kern_logf("sched: no memory for the table of CPU places\n");
			return;
		}

		/* The first half is the table published first; the second is filled for the next. */
		place_tables[0] = tables;
		place_tables[1] = tables + scheduler_cpu_count;
	}

	/* Fills the table not published, then publishes it whole. */
	published = atomic_raw_load_acquire(&place_table_published);
	slot = 0U;
	if (published == 1U)
		slot = 1U;
	kern_memcpy(place_tables[slot], places, count * sizeof(*places));
	atomic_raw_store_release(&place_table_published, slot + 1U);
}

/*
 * Publishes the description of every CPU for placing threads, for a driver.
 *
 * It is the scheduler's own sched_cpu_places_set(): the table is copied and
 * an unusable one withdraws the published description.
 */
void
kern_cpu_places_set(
	const struct kern_cpu_place *places,
	unsigned count)
{
	/* Hands the table to the scheduler, which owns the rules. */
	sched_cpu_places_set(places, count);
}

/*
 * Migrates a thread that is not running to another CPU, and sets whether
 * it stays there.
 *
 * A wakeup that arrives during the migration is applied on the new CPU,
 * or on the old one when the task transfer fails.  The affinity changes
 * under the lock of the CPU that ends up holding the thread, the lock
 * under which an idle CPU looks for a thread to take, so a bound thread
 * is never taken.  A failure leaves the affinity as it was.
 */
int
sched_set_cpu(
	struct thread *thread,
	hal_cpu_id_t target,
	enum sched_cpu_affinity affinity)
{
	struct sched_cpu *old_cpu;
	struct sched_cpu *new_cpu;
	hal_cpu_id_t old;
	unsigned old_kind;
	unsigned pending;
	unsigned long irq;
	int timed;
	int error;

	/* Only a non-running live thread can move to an online CPU. */
	if (thread == NULL ||
	    thread->task == NULL ||
	    !cpu_online(target) ||
	    thread->state == THREAD_RUNNING ||
	    thread->state == THREAD_ZOMBIE ||
	    thread->state == THREAD_DEAD)
		return EINVAL;

	/* Only the two affinities are known. */
	if (affinity != SCHED_CPU_FREE && affinity != SCHED_CPU_BOUND)
		return EINVAL;

	/* The thread must be on a CPU of the scheduler. */
	old = thread->sched.cpu;
	if (old >= scheduler_cpu_count)
		return EINVAL;
	old_cpu = sched_cpu_state(old);

	/* A thread already on the CPU only has its affinity set. */
	if (old == target) {
		error = set_affinity_in_place(old_cpu, thread, old, affinity);
		if (error != 0)
			return error;

		/* Succeeded: the thread stays and has the affinity. */
		return 0;
	}

	/* Takes the thread off its old CPU's queues and marks it migrating. */
	irq = spin_lock_irqsave(&old_cpu->lock);

	if (thread->sched.cpu != old || thread->sched.need_migrate != 0) {
		spin_unlock_irqrestore(&old_cpu->lock, irq);
		return EBUSY;
	}

	old_kind = thread->sched.queue_kind;
	if (old_kind == SCHED_QUEUE_WOKEN)
		old_kind = SCHED_QUEUE_RUN;
	queue_remove_thread(old_cpu, thread);
	thread->sched.need_migrate = SCHED_MIGRATING;

	spin_unlock_irqrestore(&old_cpu->lock, irq);

	/* Moves the task; a failure puts the thread back on the old CPU. */
	error = hal_task_transfer(thread->task, target);
	if (error != HAL_OK) {
		irq = spin_lock_irqsave(&old_cpu->lock);
		pending = thread->sched.need_migrate & SCHED_WAKE_PENDING;
		thread->sched.need_migrate = 0;
		if (pending && thread->state == THREAD_SLEEPING) {
			old_kind = SCHED_QUEUE_RUN;
#if CONFIG_KERN_DESKTOP_BALANCER

			/* Counts the wakeup the move carried for the balancer. */
			hint_note_wakeup_locked(thread);
#endif
		}
		if (old_kind == SCHED_QUEUE_RUN) {
			thread->state = THREAD_RUNNABLE;
#if CONFIG_KERN_DESKTOP_BALANCER
			queue_level_locked(old_cpu, thread);
#endif
			queue_append(&old_cpu->run[thread->sched.priority], thread,
			    SCHED_QUEUE_RUN);
		} else if (old_kind == SCHED_QUEUE_SLEEP) {
			queue_append(&old_cpu->sleep, thread, SCHED_QUEUE_SLEEP);
		}

		/* A sleeper with a deadline needs the old CPU's idle tick to watch it. */
		timed = old_kind == SCHED_QUEUE_SLEEP && thread->sched.wakeup_tick != 0;

		spin_unlock_irqrestore(&old_cpu->lock, irq);

		/* The deadline is back on a CPU whose idle tick may have slowed down without it. */
		if (timed)
			notify_cpu(old);
		if (error == HAL_ERR_BUSY)
			return EBUSY;
		return EIO;
	}

	/* Sends later wakers to the new CPU, under the lock they now take. */
	retarget_migrating(thread, old_cpu, target);

	/* Queues the thread on the new CPU, applying a pending wakeup. */
	new_cpu = sched_cpu_state(target);
	irq = spin_lock_irqsave(&new_cpu->lock);

	pending = thread->sched.need_migrate & SCHED_WAKE_PENDING;
	thread->sched.last_cpu = old;
	thread->sched.affinity = affinity;
	thread->sched.need_migrate = 0;
	if (pending && thread->state == THREAD_SLEEPING) {
		old_kind = SCHED_QUEUE_RUN;
#if CONFIG_KERN_DESKTOP_BALANCER

		/* Counts the wakeup the move carried for the balancer. */
		hint_note_wakeup_locked(thread);
#endif
	}
	if (old_kind == SCHED_QUEUE_RUN) {
		thread->state = THREAD_RUNNABLE;
#if CONFIG_KERN_DESKTOP_BALANCER
		queue_level_locked(new_cpu, thread);
#endif
		queue_append(&new_cpu->run[thread->sched.priority], thread,
		    SCHED_QUEUE_RUN);
		new_cpu->need_resched = 1;
	} else if (old_kind == SCHED_QUEUE_SLEEP) {
		queue_append(&new_cpu->sleep, thread, SCHED_QUEUE_SLEEP);
	}

	/* A sleeper with a deadline needs the new CPU's idle tick to watch it. */
	timed = old_kind == SCHED_QUEUE_SLEEP && thread->sched.wakeup_tick != 0;

	spin_unlock_irqrestore(&new_cpu->lock, irq);

	/* A runnable thread, or a deadline the new CPU's idle tick may not be watching, wakes it. */
	if (old_kind == SCHED_QUEUE_RUN || timed)
		notify_cpu(target);

	/* Reports the migrated thread. */
	return 0;
}

/*
 * Handles a scheduler notification on the current CPU: reports whether a
 * thread switch is needed, for the entry to act on with sched_switch_act().
 */
enum sched_switch_action
sched_cpu_notify(
	hal_cpu_id_t id)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	int runnable;
#if CONFIG_KERN_DESKTOP_BALANCER
	int handoff;
#endif

	/* Only the CPU itself handles its notification, and only once online. */
	if (id != hal_cpu_current() || !cpu_online(id))
		return SCHED_SWITCH_NONE;

	/*
	 * A wakeup that asked to run first preempts; otherwise only the idle
	 * thread gives way to new work.
	 */
	cpu = sched_cpu_state(id);
	irq = spin_lock_irqsave(&cpu->lock);

	runnable = 0;
	if (cpu->preempt != 0 && cpu->preempt_count == 0u)
		runnable = 2;
	else if (cpu->need_resched != 0 && cpu->current == cpu->idle)
		runnable = 1;
#if CONFIG_KERN_DESKTOP_BALANCER

	/* Otherwise a running thread marked for a handoff goes now. */
	handoff = 0;
	if (runnable == 0)
		handoff = hint_handoff_due_locked(cpu, cpu->current);
#endif

	spin_unlock_irqrestore(&cpu->lock, irq);

	if (runnable == 2)
		return SCHED_SWITCH_PREEMPT;
	if (runnable == 1)
		return SCHED_SWITCH_YIELD;
#if CONFIG_KERN_DESKTOP_BALANCER
	if (handoff)
		return SCHED_SWITCH_HANDOFF;
#endif
	return SCHED_SWITCH_NONE;
}

/*
 * Reads the counter the latency diagnostic measures with.
 *
 * Reports zero without a counter; the diagnostic is then never on, so no
 * caller compares a zero reading.
 */
uint64_t
sched_perf_counter(
	void)
{
	uint64_t counter;
	uint64_t frequency;
	bool available;

	/* Asks the platform for the monotonic counter. */
	available = kern_rtc_read_counter(&counter, &frequency);
	if (!available)
		return 0;

	/* Reports the reading. */
	return counter;
}

/*
 * Converts a difference of sched_perf_counter() readings to microseconds.
 *
 * Whole seconds and the remainder are scaled apart, so a long difference
 * does not overflow on a counter of several gigahertz.
 */
uint64_t
sched_perf_counts_to_us(
	uint64_t counts)
{
	uint64_t frequency;
	uint64_t seconds;
	uint64_t remainder;

	/* Without a frequency there is nothing to convert. */
	frequency = sched_perf_frequency;
	if (frequency == 0)
		return 0;

	/* Scales the whole seconds and the part of a second separately. */
	seconds = counts / frequency;
	remainder = counts % frequency;

	/* Reports the microseconds. */
	return seconds * 1000000ULL + (remainder * 1000000ULL) / frequency;
}

/*
 * Names a thread for a sample of the latency diagnostic.
 *
 * The command is read without the process lock: a title changed at the
 * same moment can only garble the diagnostic's own line.
 */
void
sched_perf_identify(
	const struct thread *thread,
	struct sched_perf_thread *who)
{
	const struct process *process;

	/* Starts as nobody. */
	kern_memset(who, 0, sizeof(*who));
	who->pid = -1;
	who->tid = -1;
	if (thread == NULL)
		return;

	/* The thread id, and the process id; a kernel thread belongs to process 0. */
	who->tid = (int)thread->tid;
	process = thread->proc;
	if (process == NULL)
		return;
	who->pid = (int)process->pid;

	/* The start of the command, always terminated. */
	kern_memcpy(who->name, process->command, sizeof(who->name) - 1U);
	who->name[sizeof(who->name) - 1U] = '\0';
}

#ifdef KERN_SCHED_TEST
/*
 * Brings a CPU online under test with a fake idle thread.
 */
int
sched_test_cpu_online(
	hal_cpu_id_t id,
	struct thread *idle)
{
	struct sched_cpu *cpu;

	/* Rejects the boot CPU, a CPU out of range, or a missing idle thread. */
	if (id == 0 || id >= scheduler_cpu_count || idle == NULL)
		return EINVAL;

	/* Installs the idle thread and marks the CPU online. */
	cpu = sched_cpu_state(id);
	cpu->idle = idle;
	idle->flags |= THREAD_FLAG_IDLE;
	idle->sched.cpu = id;
	idle->sched.last_cpu = id;
	idle->state = THREAD_RUNNING;
	atomic_raw_store_release(&cpu->online, 1U);
	(void)atomic_u64_fetch_or_release(
	    &scheduler_online_mask.bits[id / 64U],
	    (uint64_t)1U << (id % 64U));

	/* Reports the online CPU. */
	return 0;
}
#endif

#if CONFIG_KERN_DESKTOP_BALANCER
/*
 * Reads a thread's counters and where it is.
 */
void
sched_hint_activity(
	const struct thread *thread,
	struct sched_hint_activity *activity)
{
	const struct sched_hint_state *state;

	/* Loads each counter; the writers never wait for a reader. */
	state = &thread->sched.hint;
	activity->run_ticks = atomic_u64_load_acquire(&state->run_ticks);
	activity->user_streak = atomic_raw_load_relaxed(&state->user_streak);
	activity->syscalls = atomic_raw_load_relaxed(&state->syscalls);
	activity->wakeups = atomic_raw_load_relaxed(&state->wakeups);

	/* Reads where the thread is and whether it was running then. */
	activity->cpu = (kern_cpu_id_t)atomic_raw_load_acquire(
	    (const volatile unsigned *)&thread->sched.cpu);
	activity->running = 0;
	if (thread->state == THREAD_RUNNING)
		activity->running = 1;
}

/*
 * Counts a system call of the current thread and ends its user streak.
 */
void
sched_note_syscall(
	void)
{
	struct thread *thread;

	/* Only user threads are counted, as the tick counts only them. */
	thread = curthread;
	if (thread == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->proc == NULL ||
	    thread->proc == &process0)
		return;

	/*
	 * A system call is what tells a thread that computes without asking
	 * the kernel for anything from one that keeps talking to it: the
	 * streak starts again from zero, and the count lets the balancer
	 * see calls made between two of its looks.
	 */
	atomic_raw_store_relaxed(&thread->sched.hint.user_streak, 0U);
	(void)atomic_raw_fetch_add_relaxed(&thread->sched.hint.syscalls, 1U);
}

/*
 * Publishes the kind of every CPU.
 *
 * The table is copied, so the caller may change or free its own.  A table
 * that does not describe the scheduler's CPUs, or names only one kind,
 * withdraws the published one: the levels of the hints still apply, the
 * kinds of core do not.
 */
void
sched_cpu_classes_set(
	const struct sched_cpu_class *classes,
	unsigned count)
{
	struct sched_cpu_class *tables;
	unsigned published;
	unsigned index;
	unsigned slot;
	int fast;
	int efficient;

	/* Allocates the two tables with the first table published. */
	if (hint_tables[0] == NULL) {
		tables = kern_calloc(2U * scheduler_cpu_count, sizeof(*tables));
		if (tables == NULL) {
			kern_logf("sched: no memory for the table of CPU kinds\n");
			return;
		}

		/* The first half is the table published first; the second is filled for the next. */
		hint_tables[0] = tables;
		hint_tables[1] = tables + scheduler_cpu_count;
	}

	/* A table that does not describe every CPU withdraws the kinds. */
	if (classes == NULL || count != scheduler_cpu_count) {
		atomic_raw_store_release(&hint_table_published, 0U);
		return;
	}

	/* Looks for both kinds; one kind alone gives nothing to prefer. */
	fast = 0;
	efficient = 0;
	for (index = 0U; index < count; index++) {
		if (classes[index].core == SCHED_HINT_CORE_FAST)
			fast = 1;
		else if (classes[index].core == SCHED_HINT_CORE_EFFICIENT)
			efficient = 1;
	}

	/* One kind alone withdraws the published table. */
	if (!fast || !efficient) {
		atomic_raw_store_release(&hint_table_published, 0U);
		return;
	}

	/* Fills the table not published, then publishes it whole. */
	published = atomic_raw_load_acquire(&hint_table_published);
	slot = 0U;
	if (published == 1U)
		slot = 1U;
	kern_memcpy(hint_tables[slot], classes, count * sizeof(*classes));
	atomic_raw_store_release(&hint_table_published, slot + 1U);
}

/*
 * Copies the published kind of every CPU.
 */
int
sched_cpu_classes_get(
	struct sched_cpu_class *classes,
	unsigned count)
{
	const struct sched_cpu_class *published;

	/* Nothing to copy into, or a table of another length. */
	if (classes == NULL || count != scheduler_cpu_count)
		return 0;

	/* No table names both kinds. */
	published = hint_classes();
	if (published == NULL)
		return 0;

	/*
	 * Copies the table last published.  A publish that comes while it is
	 * copied fills the other table, so the copy is one whole table unless
	 * two publishes come meanwhile.
	 */
	kern_memcpy(classes, published, count * sizeof(*classes));

	/* Succeeded: the table is the caller's. */
	return 1;
}

/*
 * Stores a user thread's hint and gives it the hint's level.
 */
int
sched_hint_set(
	struct thread *thread,
	const struct sched_hint *hint)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	hal_cpu_id_t id;
	unsigned kind;
	int raised;
	int valid;
	int user;
	int refused;
	int in_kernel;
	int waiting;
	int notify;

	/* Refuses a missing thread or a value out of range. */
	if (thread == NULL || hint == NULL)
		return EINVAL;
	valid = hint_valid(hint);
	if (!valid)
		return EINVAL;

	/* The kernel's own threads and the idle threads take no hints. */
	user = hint_user_thread(thread);
	if (!user)
		return ESRCH;

	/* Stores the hint under the lock of the CPU that holds the thread. */
	cpu = hint_lock_thread_cpu(thread, &irq, &id);
	if (cpu == NULL)
		return ESRCH;

	/* A thread not yet started, leaving, or bound to its CPU keeps what it has. */
	refused = hint_refused_state(thread);
	if (refused) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return ESRCH;
	}

	/* The same hint again changes nothing. */
	if (thread->sched.hint.hint.core == hint->core &&
	    thread->sched.hint.hint.strength == hint->strength &&
	    thread->sched.hint.hint.flags == hint->flags &&
	    thread->sched.hint.base_priority == hint->priority) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return 0;
	}

	/* The hint, and the level the thread returns to whenever it is queued. */
	thread->sched.hint.hint = *hint;
	thread->sched.hint.base_priority = hint->priority;
	hint_count(cpu, SCHED_HINT_COUNT_HINTS);

	/*
	 * A thread raised for one quantum keeps the raise until it is queued
	 * again.  A waiting one moves to its new level in the same kind of
	 * queue; a sleeping one stays on the sleep queue, which has no levels,
	 * so that a timed sleep is not cut short.  A running one takes the
	 * level at once and yields if a waiting thread is now above it.
	 */
	notify = 0;
	kind = thread->sched.queue_kind;
	raised = thread->sched.hint.raised;

	/*
	 * A raise to a level below the new base is no raise any more: the
	 * thread takes its new level now, as one that was never raised.
	 */
	if (raised && (int)hint->priority < thread->sched.priority) {
		thread->sched.hint.raised = 0;
		raised = 0;
	}

	/* A waiting thread moves to its new level; a running one takes it at once. */
	if (!raised && (kind == SCHED_QUEUE_RUN || kind == SCHED_QUEUE_WOKEN)) {
		queue_remove_thread(cpu, thread);
		queue_level_locked(cpu, thread);
		if (kind == SCHED_QUEUE_WOKEN) {
			queue_append(&cpu->woken[thread->sched.priority], thread,
			    SCHED_QUEUE_WOKEN);
		} else {
			queue_append(&cpu->run[thread->sched.priority], thread,
			    SCHED_QUEUE_RUN);
		}

		/* The CPU looks again at what it runs next, at the new level. */
		cpu->need_resched = 1;
	} else if (!raised && thread->state == THREAD_RUNNING && cpu->current == thread) {
		in_kernel = 0;
		if (thread->accounting_kernel_depth != 0)
			in_kernel = 1;
		thread->sched.priority = sched_hint_queue_level(hint->priority, in_kernel);
		waiting = best_priority_locked(cpu);
		if (waiting >= 0 && waiting < thread->sched.priority) {
			cpu->preempt = 1;
			cpu->need_resched = 1;
			notify = 1;
		}
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Lets the thread's CPU act on a level that dropped below a waiting thread. */
	if (notify)
		notify_cpu(id);

	/* Succeeded: the thread has the hint. */
	return 0;
}

/*
 * Moves a user thread now to an idle CPU of the kind its hint names.
 */
int
sched_hint_place(
	struct thread *thread)
{
	struct sched_cpu *cpu;
	unsigned long irq;
	hal_cpu_id_t id;
	hal_cpu_id_t target;
	unsigned core;
	unsigned strength;
	unsigned mode;
	unsigned here;
	int user;
	int refused;
	int running;
	int error;

	/* The kernel's own threads and the idle threads are not moved. */
	if (thread == NULL)
		return EINVAL;
	user = hint_user_thread(thread);
	if (!user)
		return ESRCH;

	/* Looks at the thread under the lock of the CPU that holds it. */
	cpu = hint_lock_thread_cpu(thread, &irq, &id);
	if (cpu == NULL)
		return ESRCH;

	/* A thread not yet started, leaving, or bound to its CPU stays. */
	refused = hint_refused_state(thread);
	if (refused) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return ESRCH;
	}

	/* Only a hint that names a kind and asks for a move moves the thread. */
	core = thread->sched.hint.hint.core;
	strength = thread->sched.hint.hint.strength;
	if ((strength != SCHED_HINT_PLACE && strength != SCHED_HINT_PLACE_IDLE) ||
	    core == SCHED_HINT_CORE_ANY) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return EINVAL;
	}

	/* A thread on its way to another CPU, or whose CPU's handoff seat is taken, waits. */
	running = 0;
	if (thread->state == THREAD_RUNNING)
		running = 1;
	if (thread->sched.need_migrate != 0 ||
	    (running &&
	     (thread->sched.hint.move_pending != 0 || cpu->handoff != NULL))) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return EBUSY;
	}

	/* A thread already on a CPU of its kind is where it asked to be. */
	here = hint_cpu_core(id);
	if (here == core) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return EALREADY;
	}

	/* Finds an idle CPU of the kind, its whole core idle if the hint asks for that. */
	mode = SCHED_HINT_CHOOSE_MOVE;
	if (strength == SCHED_HINT_PLACE_IDLE)
		mode = SCHED_HINT_CHOOSE_MOVE_IDLE_CORE;
	target = hint_choose(core, mode);
	if (target == HAL_CPU_MAX) {
		hint_count(cpu, SCHED_HINT_COUNT_REFUSED);
		spin_unlock_irqrestore(&cpu->lock, irq);
		return EAGAIN;
	}

	/*
	 * A running thread cannot be moved; its CPU hands it off at its next
	 * notification or tick, choosing the CPU again then.
	 */
	if (running) {
		thread->sched.hint.move_pending = 1;
		spin_unlock_irqrestore(&cpu->lock, irq);
		notify_cpu(id);
		return 0;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Moves a thread that is not running, checking it again under the lock. */
	error = hint_move(thread, id, target);
	if (error != 0)
		return error;
	hint_count(cpu, SCHED_HINT_COUNT_MOVES);

	/* Succeeded: the thread waits on a CPU of its kind. */
	return 0;
}

/*
 * Sums the scheduler's hint counters.
 */
void
sched_hint_counters(
	struct sched_hint_counters *counters)
{
	uint64_t sums[SCHED_HINT_COUNTS];
	struct sched_cpu *cpu;
	unsigned count;
	unsigned index;
	unsigned counter;

	/* Adds every CPU's counters. */
	kern_memset(sums, 0, sizeof(sums));
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	for (index = 0U; scheduler_cpus != NULL && index < count; index++) {
		cpu = &scheduler_cpus[index];
		for (counter = 0U; counter < SCHED_HINT_COUNTS; counter++)
			sums[counter] += atomic_u64_load_acquire(&cpu->hint_counts[counter]);
	}

	/* Hands the sums out under their names. */
	counters->hints = sums[SCHED_HINT_COUNT_HINTS];
	counters->moves = sums[SCHED_HINT_COUNT_MOVES];
	counters->refused = sums[SCHED_HINT_COUNT_REFUSED];
	counters->handoffs = sums[SCHED_HINT_COUNT_HANDOFFS];
	counters->handoff_retries = sums[SCHED_HINT_COUNT_RETRIES];
	counters->handoff_failures = sums[SCHED_HINT_COUNT_FAILURES];
	counters->starved = sums[SCHED_HINT_COUNT_STARVED];
	counters->kernel_held = sums[SCHED_HINT_COUNT_KERNEL_HELD];
}
#endif

/*
 * Starts the lockup detector: one thread bound to each CPU that notes it
 * ran and looks at the other CPUs.
 *
 * Every thread is made before any starts, and a failure starts none: a
 * CPU without its thread would be reported as not scheduling.  Returns 0,
 * or the error that kept a thread from being made.
 */
int
sched_lockup_start(
	void)
{
	struct thread **threads;
	unsigned count;
	unsigned made;
	unsigned index;
	uint64_t now;
	unsigned state;
	int error;

	/* Starts once. */
	state = atomic_raw_load_acquire(&lockup_state);
	if (state != SCHED_LOCKUP_OFF)
		return EBUSY;

	/* Converts the limits to ticks once. */
	lockup_period_ticks = kern_ms_to_ticks(SCHED_LOCKUP_PERIOD_MS);
	lockup_hard_ticks = kern_ms_to_ticks(SCHED_LOCKUP_HARD_MS);
	lockup_soft_ticks = kern_ms_to_ticks(SCHED_LOCKUP_SOFT_MS);
	lockup_gap_ticks = kern_ms_to_ticks(SCHED_LOCKUP_GAP_MS);

	/* Holds the threads until each is made. */
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	threads = kern_calloc(count, sizeof(*threads));
	if (threads == NULL)
		return ENOMEM;

	/* Makes and binds one thread for each CPU, before any of them runs. */
	error = 0;
	for (made = 0U; made < count; made++) {
		error = kthread_create(lockup_thread_main, (void *)(uintptr_t)made, SCHED_PRIOR_HIGH, &threads[made]);
		if (error != 0)
			break;

		/* Binds the thread to its CPU for good. */
		error = sched_set_cpu(threads[made], (kern_cpu_id_t)made, SCHED_CPU_BOUND);
		if (error != 0) {
			(void)thread_abort_new(threads[made]);
			break;
		}
	}

	/* Takes back the threads made before a failure. */
	if (error != 0) {
		for (index = 0U; index < made; index++)
			(void)thread_abort_new(threads[index]);
		kern_free(threads);
		return error;
	}

	/* Every CPU counts as having ticked and scheduled now. */
	now = sched_ticks();
	lockup_reset(now);
	atomic_raw_store_release(&lockup_state, SCHED_LOCKUP_RUNNING);

	/* Starts every thread; each releases itself if it ever ends. */
	for (index = 0U; index < count; index++) {
		threads[index]->detached = 1;
		thread_start(threads[index]);
	}

	/* Succeeded: the threads run for the kernel's life. */
	kern_free(threads);
	kern_logf("lockup: detector started on %u CPUs (interrupts off %u s, not scheduling %u s)\n",
		  count, SCHED_LOCKUP_HARD_MS / 1000U, SCHED_LOCKUP_SOFT_MS / 1000U);
	return 0;
}

/*
 * Stops the lockup detector from judging while the system sleeps, when the
 * CPUs take no clock interrupt and run no thread.
 */
void
sched_lockup_pause(
	void)
{
	unsigned expected;

	/* Only a running detector pauses. */
	expected = SCHED_LOCKUP_RUNNING;
	(void)atomic_raw_compare_exchange(&lockup_state, &expected, SCHED_LOCKUP_PAUSED);
}

/*
 * Lets the lockup detector judge again after a sleep, counting every CPU
 * as having ticked and scheduled now.
 */
void
sched_lockup_resume(
	void)
{
	uint64_t now;
	unsigned state;

	/* Only a paused detector resumes. */
	state = atomic_raw_load_acquire(&lockup_state);
	if (state != SCHED_LOCKUP_PAUSED)
		return;

	/* Starts every CPU's times again from now, then judges again. */
	now = sched_ticks();
	lockup_reset(now);
	atomic_raw_store_release(&lockup_state, SCHED_LOCKUP_RUNNING);
}

/*
 * Notes that the current CPU keeps waiting for a spinlock, and reports the
 * wait once it has lasted SCHED_LOCKUP_HARD_MS.
 *
 * spin_lock() calls it now and then while it waits, with interrupts off.
 * The first call records the lock and the time, which the other CPUs'
 * lockup threads show; the CPU itself reports, so that a wait is told even
 * when every CPU ends up waiting and no thread runs to tell it.  It takes
 * no lock and writes the log only without waiting for it.
 */
void
sched_lockup_spinning(
	const struct spinlock *lock)
{
	struct sched_cpu *cpu;
	const struct spinlock *recorded;
	const char *name;
	char headline[SCHED_LOCKUP_LINE_BYTES];
	uint64_t now;
	uint64_t since;
	uint64_t waited_ms;
	unsigned state;
	unsigned owner_valid;
	int owner;
	hal_cpu_id_t id;

	/* Nothing to note before the detector runs. */
	state = atomic_raw_load_acquire(&lockup_state);
	if (state != SCHED_LOCKUP_RUNNING)
		return;

	/* Records the lock and the time at the first look of a wait. */
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	now = sched_ticks();
	recorded = __atomic_load_n(&cpu->lockup_spinning, __ATOMIC_ACQUIRE);
	if (recorded != lock) {
		atomic_u64_store_release(&cpu->lockup_spin_since, now);
		__atomic_store_n(&cpu->lockup_spinning, lock, __ATOMIC_RELEASE);
		cpu->lockup_spin_reported = 0U;
		return;
	}

	/* Tells a wait once. */
	if (cpu->lockup_spin_reported != 0U)
		return;

	/* Waits on until the wait is long. */
	since = atomic_u64_load_acquire(&cpu->lockup_spin_since);
	if (now < since || now - since < lockup_hard_ticks)
		return;
	cpu->lockup_spin_reported = 1U;

	/* Names the CPU that holds the lock, as far as the lock says: -1 when it does not. */
	owner = -1;
	owner_valid = atomic_raw_load_acquire(&lock->owner_valid);
	if (owner_valid != 0U)
		owner = (int)lock->owner_cpu;

	/* Names the lock, which every lock of the kernel is given. */
	name = lock->name;
	if (name == NULL)
		name = "?";

	/* Tells the wait and what every CPU is doing. */
	waited_ms = kern_ticks_to_ms(now - since);
	(void)kern_snprintf(headline, sizeof(headline),
			    "lockup: CPU %u has waited %llu ms with interrupts off for spinlock \"%s\" held by CPU %d\n",
			    (unsigned)id, (unsigned long long)waited_ms, name, owner);
	lockup_report(headline, now);
}

/*
 * Notes that the current CPU took the spinlock it was waiting for.
 */
void
sched_lockup_spun(
	void)
{
	struct sched_cpu *cpu;
	unsigned state;

	/* Nothing was noted before the detector ran. */
	state = atomic_raw_load_acquire(&lockup_state);
	if (state == SCHED_LOCKUP_OFF)
		return;

	/* The CPU waits for no lock any more. */
	cpu = sched_cpu_state(hal_cpu_current());
	__atomic_store_n(&cpu->lockup_spinning, NULL, __ATOMIC_RELEASE);
}

/* Sends an interval timer signal to a process. */
static void
send_itimer_signal(
	struct process *process,
	int signo)
{
	struct signal_info info;

	/* Describes the signal as a timer notification. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_TIMER;
	(void)signal_send_process_info(process, signo, &info);
}

/*
 * Charges a CPU's ticks to what it was doing: its idle thread, a user
 * thread in user mode, a thread in the kernel or a kernel thread (process0's
 * or none), or neither (no thread, or one that is not running: it is going
 * to sleep or leaving).  An interrupt is the time of the thread it stopped.
 */
static void
charge_cpu_time(
	struct sched_cpu *cpu,
	const struct thread *thread,
	uint64_t ticks)
{
	unsigned kind;

	/* No thread, or the idle thread. */
	if (thread == NULL) {
		kind = SCHED_TIME_OTHER;
	} else if ((thread->flags & THREAD_FLAG_IDLE) != 0) {
		kind = SCHED_TIME_IDLE;
	} else if (thread->state != THREAD_RUNNING) {
		/* Between threads: going to sleep or leaving. */
		kind = SCHED_TIME_OTHER;
	} else if (thread->proc == NULL) {
		/* A thread of no process works for the kernel. */
		kind = SCHED_TIME_SYSTEM;
	} else if (thread->proc == &process0) {
		/* The kernel's own threads. */
		kind = SCHED_TIME_SYSTEM;
	} else if (thread->accounting_kernel_depth != 0) {
		/* A user thread inside a system call or a fault. */
		kind = SCHED_TIME_SYSTEM;
	} else {
		kind = SCHED_TIME_USER;
	}

	/* The ticks to that kind; only this CPU writes its counts. */
	(void)atomic_u64_fetch_add_relaxed(&cpu->times[kind], ticks);
}

/* Finds the state of a CPU, which must exist. */
static struct sched_cpu *
sched_cpu_state(
	hal_cpu_id_t cpu)
{
	/* An unknown CPU is a fatal programming error. */
	if (scheduler_cpus == NULL || cpu >= scheduler_cpu_count)
		HAL_FATAL("invalid scheduler CPU");

	/* Reports the state. */
	return &scheduler_cpus[cpu];
}

/* Appends a thread to the tail of a queue. */
static void
queue_append(
	struct sched_queue *queue,
	struct thread *thread,
	unsigned kind)
{
	thread->sched.prev = queue->tail;
	thread->sched.next = NULL;
	if (queue->tail != NULL)
		queue->tail->sched.next = thread;
	else
		queue->head = thread;
	queue->tail = thread;
	queue->count++;
	thread->sched.queued_tick = clock_ticks();
	thread->sched.queue_kind = kind;
}

/* Inserts a thread at the front of a queue. */
static void
queue_prepend(
	struct sched_queue *queue,
	struct thread *thread,
	unsigned kind)
{
	thread->sched.prev = NULL;
	thread->sched.next = queue->head;
	if (queue->head != NULL)
		queue->head->sched.prev = thread;
	else
		queue->tail = thread;
	queue->head = thread;
	queue->count++;
	thread->sched.queued_tick = clock_ticks();
	thread->sched.queue_kind = kind;
}

/*
 * Queues a thread that a wakeup has just made runnable on its CPU.
 *
 * A thread of the same or a higher priority than the one running there
 * joins the woken queue of its priority, served before its run queue, and
 * marks the CPU for preemption, so it runs at the next safe point instead
 * of after the running thread's quantum.  A lower one waits its turn at the back.  The quantum is not
 * refilled: a thread that wakes and sleeps over and over still uses it up
 * and then goes to the back behind threads that keep the CPU busy.  The
 * CPU lock is held.
 */
static void
wake_enqueue_locked(
	struct sched_cpu *cpu,
	struct thread *thread)
{
	struct thread *running;

	/* A quantum used up while preemption was held off starts afresh. */
	if (thread->sched.quantum == 0)
		thread->sched.quantum = SCHED_QUANTUM_TICKS;

	/* The latency diagnostic measures the wait from here to the thread's run. */
	perf_mark_runnable_locked(cpu, thread, SCHED_PERF_WOKEN);

#if CONFIG_KERN_DESKTOP_BALANCER
	/* Counts the wakeup for the balancer. */
	hint_note_wakeup_locked(thread);

	/* Brings the thread back to its level, held up while it is in the kernel. */
	queue_level_locked(cpu, thread);

#endif

	/* Places the thread by its priority against the running one. */
	running = cpu->current;
	if (running == NULL ||
	    (running->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->sched.priority <= running->sched.priority) {
		queue_append(&cpu->woken[thread->sched.priority], thread,
		    SCHED_QUEUE_WOKEN);
		cpu->preempt = 1;
	} else {
		queue_append(&cpu->run[thread->sched.priority], thread,
		    SCHED_QUEUE_RUN);
	}
	cpu->need_resched = 1;
}

/* Unlinks a thread from a queue. */
static void
queue_remove(
	struct sched_queue *queue,
	struct thread *thread)
{
	/* Splices the thread out of the doubly linked list. */
	if (thread->sched.prev != NULL)
		thread->sched.prev->sched.next = thread->sched.next;
	else
		queue->head = thread->sched.next;
	if (thread->sched.next != NULL)
		thread->sched.next->sched.prev = thread->sched.prev;
	else
		queue->tail = thread->sched.prev;
	if (queue->count == 0) {
		/* The queue and the thread, and where the removal came from, for the screen before the fatal. */
		queue_report_underflow(queue, thread, __builtin_return_address(0));
		HAL_FATAL("scheduler queue underflow");
	}
	queue->count--;
	thread->sched.next = NULL;
	thread->sched.prev = NULL;
	thread->sched.queue_kind = SCHED_QUEUE_NONE;
}

/*
 * Writes what a removal from an empty queue found, before the fatal:
 * which queue of which CPU it is (run or woken at a priority,
 * the sleep queue, or none of the thread's CPU), its count and ends, the
 * thread's id, state, flags, queue kind and priority, the CPU running, and
 * the address the removal was called from (the kernel is not stripped, so
 * the address names the function).
 */
static void
queue_report_underflow(
	const struct sched_queue *queue,
	const struct thread *thread,
	void *caller)
{
	const struct sched_cpu *cpu;
	const char *kind;
	int level;
	int priority;

	/* The queue among those of the thread's CPU. */
	kind = "foreign";
	level = -1;
	cpu = NULL;
	if (thread->sched.cpu < scheduler_cpu_count)
		cpu = &scheduler_cpus[thread->sched.cpu];
	if (cpu != NULL && queue == &cpu->sleep)
		kind = "sleep";

	/* A run or woken queue, by its priority. */
	for (priority = 0; cpu != NULL && priority < SCHED_PRIOR_LEVELS; priority++) {
		if (queue == &cpu->run[priority]) {
			kind = "run";
			level = priority;
		} else if (queue == &cpu->woken[priority]) {
			kind = "woken";
			level = priority;
		}
	}

	/* The line on the screen. */
	kern_logf("sched: underflow queue=%s[%d] cpu=%u count=%u head=%p tail=%p thread=%p tid=%d state=%d flags=0x%x kind=%d priority=%d on=%u caller=%p\n",
	    kind, level, (unsigned)thread->sched.cpu, queue->count, (void *)queue->head, (void *)queue->tail,
	    (const void *)thread, (int)thread->tid, (int)thread->state, (unsigned)thread->flags,
	    (int)thread->sched.queue_kind, thread->sched.priority, (unsigned)hal_cpu_current(), caller);
}

/*
 * Stops the kernel when the idle thread enters a sleep.
 *
 * switch_without_enqueue() returns at once to an idle thread that finds
 * nothing to run, so a sleep with a deadline would leave it linked on the
 * sleep queue, and its next sleep would link it twice and break the queue
 * (the "scheduler queue underflow" later).  The idle loop never sleeps; an
 * interrupt handler that sleeps while the idle thread is current does.  The
 * line names the entry and the address it was called from.
 */
static void
refuse_idle_sleep(
	const struct thread *thread,
	const char *entry,
	void *caller)
{
	/* Any other thread may sleep. */
	if ((thread->flags & THREAD_FLAG_IDLE) == 0)
		return;

	/* The line on the screen, then the fatal. */
	kern_logf("sched: the idle thread of CPU %u entered %s from %p\n", (unsigned)thread->sched.cpu, entry, caller);
	HAL_FATAL("idle thread sleeps");
}

/* Unlinks a thread from whichever queue of a CPU it is on. */
static void
queue_remove_thread(
	struct sched_cpu *cpu,
	struct thread *thread)
{
	if (thread->sched.queue_kind == SCHED_QUEUE_RUN)
		queue_remove(&cpu->run[thread->sched.priority], thread);
	else if (thread->sched.queue_kind == SCHED_QUEUE_WOKEN)
		queue_remove(&cpu->woken[thread->sched.priority], thread);
	else if (thread->sched.queue_kind == SCHED_QUEUE_SLEEP)
		queue_remove(&cpu->sleep, thread);
}

/* Takes the highest-priority runnable thread of a CPU, or none. */
static struct thread *
pick_next_locked(
	struct sched_cpu *cpu)
{
	struct thread *next;
	int priority;

	/* Searches the run queues from the highest priority down. */
	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW;
	     priority++) {
		next = cpu->woken[priority].head;
		if (next != NULL) {
			queue_remove(&cpu->woken[priority], next);
			return next;
		}
		next = cpu->run[priority].head;
		if (next != NULL) {
			queue_remove(&cpu->run[priority], next);
			return next;
		}
	}

	/* Reports an empty CPU. */
	return NULL;
}

/* Reports the highest priority with a runnable thread on a CPU, or -1. */
static int
best_priority_locked(
	struct sched_cpu *cpu)
{
	int priority;

	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW;
	     priority++) {
		if (cpu->woken[priority].head != NULL ||
		    cpu->run[priority].head != NULL)
			return priority;
	}

	/* Nothing is runnable. */
	return -1;
}

/* Retires the thread that exited on a CPU before the current one ran. */
static void
complete_retired(
	struct sched_cpu *cpu)
{
	struct thread *thread;

	/* Nothing retired since the last switch. */
	thread = cpu->retired;
	if (thread == NULL)
		return;

	/* Hands the thread to the thread layer. */
	cpu->retired = NULL;
	thread_sched_retired(thread);
}

/* Tests whether a CPU is known and online. */
static int
cpu_online(
	hal_cpu_id_t cpu)
{
	/* The CPU must exist and have published itself online. */
	if (cpu >= atomic_raw_load_acquire(&scheduler_cpu_count))
		return 0;
	if (atomic_raw_load_acquire(&scheduler_cpus[cpu].online) == 0)
		return 0;

	/* Reports an online CPU. */
	return 1;
}

/* Picks an online CPU round-robin for a new thread. */
static hal_cpu_id_t
choose_cpu(
	void)
{
	unsigned start;
	unsigned offset;
	hal_cpu_id_t cpu;

	/* Starts after the last choice and takes the first online CPU. */
	start = atomic_raw_fetch_add_relaxed(&scheduler_round_robin, 1U);
	for (offset = 0; offset < scheduler_cpu_count; offset++) {
		cpu = (start + offset) % scheduler_cpu_count;
		if (cpu_online(cpu))
			return cpu;
	}

	/* Reports no online CPU. */
	return HAL_CPU_MAX;
}

/* Pokes another CPU so that it reschedules. */
static void
notify_cpu(
	hal_cpu_id_t cpu)
{
	int error;

	/* The current CPU reschedules on its own. */
	if (cpu == hal_cpu_current())
		return;

	/* Sends the notification. */
	error = hal_cpu_notify(cpu);
	if (error != HAL_OK)
		HAL_FATAL("scheduler CPU notification failed");
}

/* Switches to the next runnable thread, leaving the current one unqueued. */
static void
switch_without_enqueue(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	unsigned long irq;
	bool enabled;

	/* Names the CPU with interrupts off, so the caller cannot move. */
	enabled = hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	irq = spin_lock_irqsave(&cpu->lock);

	/* If a wakeup arrived while switching to sleep, resume immediately. */
	if (current != NULL && cpu->sleep_switching == current &&
	    (current->sched.need_migrate & SCHED_WAKE_PENDING) != 0) {
		cpu->sleep_switching = NULL;
		current->sched.need_migrate &= ~(SCHED_SLEEP_SWITCHING | SCHED_WAKE_PENDING);
		queue_remove_thread(cpu, current);
		current->state = THREAD_RUNNING;
		current->sched.wakeup_tick = 0;
		spin_unlock_irqrestore(&cpu->lock, irq);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* Without queued work a running thread keeps the CPU; else idle runs. */
	next = pick_next_locked(cpu);
	if (next == NULL) {
		if (current != NULL && current->state == THREAD_RUNNING) {
			spin_unlock_irqrestore(&cpu->lock, irq);
			if (enabled)
				hal_irq_enable();
			return;
		}

		next = cpu->idle;
		if (next == NULL)
			HAL_FATAL("scheduler CPU has no idle thread");
	}

	/* An idle thread giving up the CPU takes the CPU off the idle mask. */
	leave_idle(cpu, current, id);
#if CONFIG_KERN_DESKTOP_BALANCER

	/* A thread that leaves the CPU without being queued is handed off no more. */
	if (current != NULL)
		current->sched.hint.move_pending = 0;
#endif

	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	if (next->sched.quantum == 0)
		next->sched.quantum = SCHED_QUANTUM_TICKS;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	cpu->preempt = 0;

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Switches, then retires the thread that exited before us. */
	if (next != current)
		sched_context_switch(current, next);

	/* Resumed, perhaps on another CPU: completes that CPU's retired thread. */
	complete_retired(sched_cpu_state(hal_cpu_current()));
	complete_handoff(sched_cpu_state(hal_cpu_current()));

	/* Restores the caller's interrupt state. */
	if (enabled)
		hal_irq_enable();
}

/* Tests, without the lock, whether a CPU has a thread queued to run. */
static int
cpu_has_backlog(
	const struct sched_cpu *cpu)
{
	int priority;

	/* Any non-empty run or woken queue is a backlog. */
	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW;
	     priority++) {
		if (cpu->woken[priority].head != NULL)
			return 1;
		if (cpu->run[priority].head != NULL)
			return 1;
	}

	/* Nothing waits on the CPU. */
	return 0;
}

/*
 * Picks a halted idle CPU other than the given one, or HAL_CPU_MAX.
 *
 * A CPU whose core no sibling uses comes first, the fastest of those
 * first, then a CPU beside a sibling in use; equals go to the lowest
 * number.  Without a table of places that is the lowest numbered idle CPU.
 */
static hal_cpu_id_t
choose_idle_cpu(
	hal_cpu_id_t except)
{
	const struct kern_cpu_place *places;
	uint64_t idle[KERN_CPU_MASK_WORDS];
	uint64_t quiet[KERN_CPU_MASK_WORDS];
	kern_cpu_id_t cpu;

	/* The halted CPUs and the ones out of use as they are now, and what each CPU is. */
	place_idle_snapshot(idle);
	place_quiet_snapshot(quiet);
	places = place_table();

	/* The best place among them. */
	cpu = sched_place_choose(places, scheduler_cpu_count, idle, quiet, except);
	if (cpu >= scheduler_cpu_count)
		return HAL_CPU_MAX;

	/* Reports the CPU. */
	return (hal_cpu_id_t)cpu;
}

/* Reports the published table of the CPUs' places, or NULL while none is. */
static const struct kern_cpu_place *
place_table(
	void)
{
	unsigned published;

	/* None while no table is published. */
	published = atomic_raw_load_acquire(&place_table_published);
	if (published == 0U)
		return NULL;

	/* The table last published. */
	return place_tables[published - 1U];
}

/*
 * Copies the set of halted CPUs into KERN_CPU_MASK_WORDS words, each word
 * read on its own without a lock: a stale bit costs one choice that the
 * chosen CPU finds already taken.
 */
static void
place_idle_snapshot(
	uint64_t *idle)
{
	unsigned index;

	/* Reads each word of the mask. */
	for (index = 0U; index < KERN_CPU_MASK_WORDS; index++)
		idle[index] = atomic_u64_load_acquire(&scheduler_idle_mask.bits[index]);
}

/*
 * Fills KERN_CPU_MASK_WORDS words with the CPUs out of use for placing
 * threads: those that run no thread and left their last one more than the
 * settling time ago.  Each CPU's time is read on its own without a lock: a
 * stale one costs one less good choice.  Without a table of places the set
 * is empty, as no choice reads it.
 */
static void
place_quiet_snapshot(
	uint64_t *quiet)
{
	const struct kern_cpu_place *places;
	uint64_t until;
	uint64_t now;
	unsigned index;
	unsigned cpu;

	/* Starts from no CPU. */
	for (index = 0U; index < KERN_CPU_MASK_WORDS; index++)
		quiet[index] = 0U;

	/* Only a choice by the table of places reads the set. */
	places = place_table();
	if (places == NULL)
		return;

	/* Marks each CPU whose time in use has run out. */
	now = clock_ticks();
	for (cpu = 0U; cpu < scheduler_cpu_count; cpu++) {
		until = atomic_u64_load_acquire(&scheduler_cpus[cpu].busy_until);
		if (until > now)
			continue;
		quiet[cpu / 64U] |= (uint64_t)1U << (cpu % 64U);
	}
}

/*
 * Makes a thread the one running on a CPU and records, for placing
 * threads, until when the CPU's core is in use.  The CPU's lock is held.
 *
 * Only a change between a thread and idle writes the time, so that the
 * switches from thread to thread cost one comparison; the time a CPU left
 * its thread is read from the clock only while a table of places is
 * published, the only time it is read.
 */
static void
place_note_current_locked(
	struct sched_cpu *cpu,
	struct thread *next)
{
	const struct kern_cpu_place *places;
	uint64_t until;
	uint64_t now;

	/* The thread runs here from now on. */
	cpu->current = next;

	/* A thread keeps the core in use for as long as it runs. */
	until = atomic_u64_load_acquire(&cpu->busy_until);
	if (next != cpu->idle) {
		if (until != UINT64_MAX)
			atomic_u64_store_release(&cpu->busy_until, UINT64_MAX);
		return;
	}

	/* Idle after idle changes nothing. */
	if (until != UINT64_MAX)
		return;

	/* The core is in use for the settling time after its thread left, when anyone reads it. */
	places = place_table();
	if (places == NULL) {
		atomic_u64_store_release(&cpu->busy_until, 0U);
		return;
	}
	now = clock_ticks();
	atomic_u64_store_release(&cpu->busy_until, now + place_settle_ticks);
}

/*
 * Chooses the CPU a thread woken on CPU id moves to, or HAL_CPU_MAX to wake
 * it there.  The CPU's lock is held.
 *
 * Only a free thread woken on a CPU running no thread moves: a thread
 * woken beside its running waker, or behind another thread, is left to the
 * preemption and the stealing that already handle it.  Nothing moves
 * without a table of places, nor while the balancer's table of core kinds
 * is published, as the balancer then places threads by the kind they ask
 * for.
 */
static hal_cpu_id_t
wake_target_locked(
	struct sched_cpu *cpu,
	const struct thread *thread,
	hal_cpu_id_t id)
{
	const struct kern_cpu_place *places;
	uint64_t idle[KERN_CPU_MASK_WORDS];
	uint64_t quiet[KERN_CPU_MASK_WORDS];
	kern_cpu_id_t target;
	int online;

	/* Every CPU is as good as another without a table of places. */
	places = place_table();
	if (places == NULL)
		return HAL_CPU_MAX;
#if CONFIG_KERN_DESKTOP_BALANCER

	/* The balancer places by the kinds the threads ask for. */
	if (hint_classes() != NULL)
		return HAL_CPU_MAX;
#endif

	/* A bound thread, an idle thread, and a thread without a task stay. */
	if (thread->sched.affinity == SCHED_CPU_BOUND ||
	    thread->task == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0)
		return HAL_CPU_MAX;

	/* A CPU running a thread keeps the woken one queued, as before. */
	if (cpu->current == NULL || cpu->current != cpu->idle)
		return HAL_CPU_MAX;

	/* The best whole free core, if the thread should leave for one. */
	place_idle_snapshot(idle);
	place_quiet_snapshot(quiet);
	target = sched_place_wake(places, scheduler_cpu_count, idle, quiet, id);
	if (target >= scheduler_cpu_count)
		return HAL_CPU_MAX;

	/* A CPU not yet online takes nothing. */
	online = cpu_online((hal_cpu_id_t)target);
	if (!online)
		return HAL_CPU_MAX;

	/* Reports the CPU to move to. */
	return (hal_cpu_id_t)target;
}

/*
 * Moves a woken thread, runnable and marked migrating, from CPU old to
 * CPU target and queues it there as woken; a task the HAL refuses to move
 * (its stack still in use on the old CPU) is woken on the old CPU instead.
 *
 * Wakers that come meanwhile find the thread migrating and leave a pending
 * mark, which the thread, already runnable, does not need.
 */
static void
wake_move(
	struct thread *thread,
	struct sched_cpu *old_cpu,
	hal_cpu_id_t old,
	hal_cpu_id_t target)
{
	struct sched_cpu *new_cpu;
	unsigned long irq;
	uint64_t until;
	int error;

	/* Moves the task; a refusal wakes the thread where it was. */
	error = hal_task_transfer(thread->task, target);
	if (error != HAL_OK) {
		irq = spin_lock_irqsave(&old_cpu->lock);
		thread->sched.need_migrate = 0;
		wake_enqueue_locked(old_cpu, thread);
		spin_unlock_irqrestore(&old_cpu->lock, irq);
		notify_cpu(old);
		return;
	}

	/* Sends later wakers to the new CPU, under the lock they now take. */
	retarget_migrating(thread, old_cpu, target);

	/*
	 * The thread that kept the old CPU's core in use is gone for good, so
	 * the core is out of use at once rather than after the settling time,
	 * unless the old CPU has meanwhile started another thread (the swap
	 * then finds its mark and leaves it).
	 */
	until = atomic_u64_load_acquire(&old_cpu->busy_until);
	if (until != UINT64_MAX)
		(void)atomic_u64_compare_exchange(&old_cpu->busy_until, &until, 0U);

	/* Wakes the thread on the new CPU, ending its migration. */
	new_cpu = sched_cpu_state(target);
	irq = spin_lock_irqsave(&new_cpu->lock);
	thread->sched.last_cpu = old;
	thread->sched.need_migrate = 0;
	wake_enqueue_locked(new_cpu, thread);
	spin_unlock_irqrestore(&new_cpu->lock, irq);

	/* Pokes the new CPU to run it. */
	notify_cpu(target);
}

/*
 * Chooses the CPU the thread running on a CPU, whose quantum has just
 * ended with nothing else waiting there, should be handed to, or
 * HAL_CPU_MAX to keep it: one on an idle whole core while a sibling uses
 * this CPU's core, or one on a clearly faster whole core
 * (sched_place_wake()).  The CPU's lock is held.
 *
 * This is the balance for threads that keep running: a thread that sleeps
 * is placed again when it wakes, but one that never sleeps stays where a
 * steal put it, beside a busy sibling, while a core empties.  Once a
 * quantum keeps it cheap; only a strictly better place is taken, so the
 * threads settle.  Nothing moves without a table of places, nor while the
 * balancer's table of core kinds is published.
 */
static hal_cpu_id_t
place_spill_target_locked(
	struct sched_cpu *cpu,
	const struct thread *thread)
{
	const struct kern_cpu_place *places;
	uint64_t idle[KERN_CPU_MASK_WORDS];
	uint64_t quiet[KERN_CPU_MASK_WORDS];
	kern_cpu_id_t target;
	hal_cpu_id_t id;

	/* Every CPU is as good as another without a table of places. */
	places = place_table();
	if (places == NULL)
		return HAL_CPU_MAX;
#if CONFIG_KERN_DESKTOP_BALANCER

	/* The balancer places by the kinds the threads ask for. */
	if (hint_classes() != NULL)
		return HAL_CPU_MAX;
#endif

	/* Only the CPU's running free thread, with a task, moves. */
	if (thread == NULL || thread != cpu->current)
		return HAL_CPU_MAX;
	if ((thread->flags & THREAD_FLAG_IDLE) != 0 ||
	    thread->state != THREAD_RUNNING ||
	    thread->sched.affinity != SCHED_CPU_FREE ||
	    thread->task == NULL)
		return HAL_CPU_MAX;

	/* Not while preemption is held off, and not while the seat is taken. */
	if (cpu->preempt_count != 0U || cpu->handoff != NULL)
		return HAL_CPU_MAX;

	/* A better place must be idle now. */
	id = thread->sched.cpu;
	place_idle_snapshot(idle);
	place_quiet_snapshot(quiet);
	target = sched_place_wake(places, scheduler_cpu_count, idle, quiet, id);
	if (target >= scheduler_cpu_count)
		return HAL_CPU_MAX;

	/* Reports the CPU to move to. */
	return (hal_cpu_id_t)target;
}

/*
 * Hands the running thread to the better CPU place_spill_target_locked()
 * finds now, as hint_handoff() hands one to a CPU of a kind.
 *
 * The thread is put in the CPU's handoff seat marked migrating, without
 * being queued anywhere, and the CPU switches to idle; the successor (or
 * the next tick) moves the stopped task.  Reports 1 once the thread has
 * been handed over and has run again on its new CPU, or 0 when no better
 * place is left, for the caller to end the quantum as usual.
 */
static int
place_spill(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t target;
	hal_cpu_id_t id;
	unsigned long ignored;
	bool enabled;
	int backlog;

	/* Enters this CPU's run queue with interrupts disabled. */
	enabled = hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;

	/* Inside an interrupt the move waits; the next tick decides it again. */
	if (sched_switch_deferred(cpu, SCHED_DEFER_MOVE)) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return 0;
	}

	/* Work may have come here since the tick looked, and the better place may be gone. */
	backlog = best_priority_locked(cpu);
	target = HAL_CPU_MAX;
	if (backlog < 0 && current->sched.cpu == id)
		target = place_spill_target_locked(cpu, current);
	if (target == HAL_CPU_MAX || target == id) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return 0;
	}

	/*
	 * Seats the thread as a migrating one that no queue holds, with a new
	 * quantum: a waker marks its wakeup pending, a steal or another move
	 * leaves it alone, and only the seat's owner moves it.
	 */
	current->state = THREAD_RUNNABLE;
	current->sched.quantum = SCHED_QUANTUM_TICKS;
	current->sched.need_migrate = SCHED_MIGRATING;
	cpu->handoff = current;
	cpu->handoff_target = target;
	cpu->handoff_retried = 0;

	/* Nothing waits here (checked above), so the CPU idles. */
	next = cpu->idle;
	if (next == NULL)
		HAL_FATAL("spill without idle thread");
	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	cpu->preempt = 0;
	spin_unlock(&cpu->lock);

	/* Switches away; the successor moves this thread to its new CPU. */
	sched_context_switch(current, next);

	/* Resumed on the new CPU (or back here): completes what was left for this CPU's successor. */
	complete_retired(sched_cpu_state(hal_cpu_current()));
	complete_handoff(sched_cpu_state(hal_cpu_current()));
	if (enabled)
		hal_irq_enable();

	/* Succeeded: the thread was handed over and runs again. */
	return 1;
}
/*
 * Moves the thread in a CPU's handoff seat to its new CPU, now that its
 * task has stopped.
 *
 * It is called on that CPU by the thread that ran after the handoff, and
 * at the head of each tick for a successor that did not.  A refused move
 * stays in the seat for the next tick once; a second refusal, a bound
 * thread or a target gone offline sends the thread back to this CPU's
 * run queue.
 */
static void
sleep_arm_locked(
	struct sched_cpu *cpu,
	struct thread *thread,
	uint64_t timeout_tick)
{
	thread->state = THREAD_SLEEPING;
	thread->sched.wakeup_tick = timeout_tick;
	thread->sched.need_migrate |= SCHED_SLEEP_SWITCHING;
	cpu->sleep_switching = thread;
	if (timeout_tick != 0)
		queue_append(&cpu->sleep, thread, SCHED_QUEUE_SLEEP);
}

static void
complete_sleep_switch(
	struct sched_cpu *cpu)
{
	struct thread *thread;
	unsigned long irq;
	unsigned pending;

	irq = spin_lock_irqsave(&cpu->lock);
	thread = cpu->sleep_switching;
	if (thread == NULL) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}
	cpu->sleep_switching = NULL;
	pending = thread->sched.need_migrate & SCHED_WAKE_PENDING;
	thread->sched.need_migrate &= ~(SCHED_SLEEP_SWITCHING | SCHED_WAKE_PENDING);
	spin_unlock_irqrestore(&cpu->lock, irq);

	if (pending != 0)
		sched_wakeup(thread);
}

void
sched_complete_switch(void)
{
	struct sched_cpu *cpu;

	cpu = sched_cpu_state(hal_cpu_current());
	complete_retired(cpu);
	complete_handoff(cpu);
}

static void
complete_handoff(
	struct sched_cpu *cpu)
{
	struct sched_cpu *new_cpu;
	struct thread *thread;
	hal_cpu_id_t target;
	hal_cpu_id_t old;
	unsigned long irq;
	uint64_t until;
	int online;
	int error;

	complete_sleep_switch(cpu);

	/* Takes the seat's thread, if any. */
	irq = spin_lock_irqsave(&cpu->lock);

	thread = cpu->handoff;
	if (thread == NULL) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	/* The seat holds the thread and the CPU it goes to. */
	target = cpu->handoff_target;
	old = thread->sched.cpu;

	/* A thread that may not leave, or a target that left, comes back here. */
	online = cpu_online(target);
	if (thread->sched.affinity != SCHED_CPU_FREE || !online || target == old) {
		handoff_back_locked(cpu, thread);
#if CONFIG_KERN_DESKTOP_BALANCER
		hint_count(cpu, SCHED_HINT_COUNT_FAILURES);
#endif
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Moves the stopped task; the seat stays taken meanwhile, so nothing else moves it. */
	error = hal_task_transfer(thread->task, target);
	if (error != HAL_OK) {
		irq = spin_lock_irqsave(&cpu->lock);

		if (cpu->handoff_retried == 0U) {
			/* Tries once more at the next tick. */
			cpu->handoff_retried = 1;
#if CONFIG_KERN_DESKTOP_BALANCER
			hint_count(cpu, SCHED_HINT_COUNT_RETRIES);
#endif
		} else {
			/* Runs the thread here after all. */
			handoff_back_locked(cpu, thread);
#if CONFIG_KERN_DESKTOP_BALANCER
			hint_count(cpu, SCHED_HINT_COUNT_FAILURES);
#endif
		}

		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	/*
	 * Frees the seat and sends later wakers to the new CPU, under this
	 * CPU's lock, the one they take now.
	 */
	irq = spin_lock_irqsave(&cpu->lock);

	cpu->handoff = NULL;
	cpu->handoff_retried = 0;
	atomic_raw_store_release((volatile unsigned *)&thread->sched.cpu, (unsigned)target);

	spin_unlock_irqrestore(&cpu->lock, irq);

	/*
	 * The thread that kept this CPU's core in use is gone for good, so the
	 * core is out of use at once, unless the CPU has meanwhile started
	 * another thread (the swap then finds its mark and leaves it).
	 */
	until = atomic_u64_load_acquire(&cpu->busy_until);
	if (until != UINT64_MAX)
		(void)atomic_u64_compare_exchange(&cpu->busy_until, &until, 0U);

	/*
	 * Queues the thread on the new CPU, ending its migration.  It was
	 * runnable all along, so a wakeup that came meanwhile has nothing to
	 * do.
	 */
	new_cpu = sched_cpu_state(target);
	irq = spin_lock_irqsave(&new_cpu->lock);

	thread->sched.last_cpu = old;
	thread->sched.need_migrate = 0;
#if CONFIG_KERN_DESKTOP_BALANCER
	queue_level_locked(new_cpu, thread);
#endif
	queue_append(&new_cpu->run[thread->sched.priority], thread, SCHED_QUEUE_RUN);
	new_cpu->need_resched = 1;
#if CONFIG_KERN_DESKTOP_BALANCER
	hint_count(cpu, SCHED_HINT_COUNT_HANDOFFS);
#endif

	spin_unlock_irqrestore(&new_cpu->lock, irq);

	/* Wakes the new CPU, which was idle when it was chosen. */
	notify_cpu(target);
}

/*
 * Puts the thread of a CPU's handoff seat back on the CPU's run queue and
 * frees the seat.  The CPU's lock is held.
 */
static void
handoff_back_locked(
	struct sched_cpu *cpu,
	struct thread *thread)
{
	/* The seat is free for the next handoff. */
	cpu->handoff = NULL;
	cpu->handoff_retried = 0;

	/* The thread waits here at its level like any other. */
	thread->sched.need_migrate = 0;
#if CONFIG_KERN_DESKTOP_BALANCER
	queue_level_locked(cpu, thread);
#endif
	queue_append(&cpu->run[thread->sched.priority], thread, SCHED_QUEUE_RUN);
	cpu->need_resched = 1;
}

/*
 * Tests a table of places: every sibling names a CPU of the table, no rank
 * is above the fastest, and the walk of every CPU's siblings comes back to
 * it, so the siblings form one ring per core.
 */
static int
place_table_valid(
	const struct kern_cpu_place *places,
	unsigned count)
{
	unsigned cpu;
	unsigned other;
	unsigned steps;

	/* Checks each entry on its own. */
	for (cpu = 0U; cpu < count; cpu++) {
		if (places[cpu].sibling >= count)
			return 0;
		if (places[cpu].rank > SCHED_PLACE_RANK_FASTEST)
			return 0;
	}

	/* Walks each CPU's ring; a ring that does not return within count steps is broken. */
	for (cpu = 0U; cpu < count; cpu++) {
		other = places[cpu].sibling;
		steps = 1U;
		while (other != cpu && steps <= count) {
			other = places[other].sibling;
			steps++;
		}
		if (other != cpu)
			return 0;
	}

	/* The table describes the CPUs. */
	return 1;
}

/*
 * Tests whether an idle CPU about to take a waiting thread should leave it
 * to a better idle CPU: one whose core no sibling uses while a sibling
 * uses this CPU's (runs a thread, or left one a moment ago), or a faster
 * one.  The busy CPU's tick notifies the best
 * idle CPU (choose_idle_cpu()) while the thread waits, so the thread is
 * taken within a tick.
 *
 * With the balancer's table of core kinds the balancer picks the helper by
 * the kind the waiting thread asks for, which may be a slower CPU than an
 * idle fast one; there every idle CPU takes work as before, so that a
 * thread for an efficient core is never left waiting for a fast core that
 * is not notified.
 */
static int
steal_deferred(
	hal_cpu_id_t self)
{
	const struct kern_cpu_place *places;
	uint64_t idle[KERN_CPU_MASK_WORDS];
	uint64_t quiet[KERN_CPU_MASK_WORDS];
	int better;

	/* Without a table of places every idle CPU is as good as another. */
	places = place_table();
	if (places == NULL)
		return 0;
#if CONFIG_KERN_DESKTOP_BALANCER

	/* The balancer's helpers follow the kinds the threads ask for. */
	if (hint_classes() != NULL)
		return 0;
#endif

	/* Leaves the work when a better idle CPU will take it. */
	place_idle_snapshot(idle);
	place_quiet_snapshot(quiet);
	better = sched_place_better_idle(places, scheduler_cpu_count, idle, quiet, self);

	/* Reports whether to leave the work. */
	return better;
}

/* Publishes that a CPU is about to halt with nothing to run. */
static void
idle_mask_set(
	hal_cpu_id_t cpu)
{
	(void)atomic_u64_fetch_or_release(
	    &scheduler_idle_mask.bits[cpu / 64U],
	    (uint64_t)1U << (cpu % 64U));
}

/* Withdraws a CPU from the idle mask. */
static void
idle_mask_clear(
	hal_cpu_id_t cpu)
{
	volatile uint64_t *word;
	uint64_t expected;
	uint64_t desired;
	int exchanged;

	/*
	 * Clears the bit by compare and exchange.  The atomic interface has
	 * no "and" (a 32-bit machine emulates 64-bit atomics), so the word is
	 * read and replaced until no other CPU changed it in between.
	 */
	word = &scheduler_idle_mask.bits[cpu / 64U];
	expected = atomic_u64_load_acquire(word);
	do {
		desired = expected & ~((uint64_t)1U << (cpu % 64U));
		exchanged = atomic_u64_compare_exchange(word, &expected,
		    desired);
	} while (!exchanged);
}

/*
 * Reports the nearest deadline of the timed sleepers on a CPU, in ticks,
 * or UINT64_MAX when none has one.  Only the CPU itself calls it, from its
 * idle loop with interrupts disabled.
 */
static uint64_t
next_deadline(
	hal_cpu_id_t id)
{
	struct sched_cpu *cpu;
	struct thread *thread;
	unsigned long irq;
	uint64_t next;

	/* Walks the sleepers, as the tick does. */
	cpu = sched_cpu_state(id);
	next = UINT64_MAX;
	irq = spin_lock_irqsave(&cpu->lock);

	for (thread = cpu->sleep.head; thread != NULL; thread = thread->sched.next) {
		if (thread->sched.wakeup_tick != 0 &&
		    thread->sched.wakeup_tick < next)
			next = thread->sched.wakeup_tick;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Reports the nearest. */
	return next;
}

/*
 * Withdraws a CPU from the idle mask when its idle thread gives up the CPU,
 * and brings its tick back to the busy rate.
 *
 * A notification that arrives while the idle thread halts may switch away
 * from inside the interrupt, before sched_idle() clears the bit itself;
 * clearing it here keeps the mask from naming a CPU that is busy.
 */
static void
leave_idle(
	struct sched_cpu *cpu,
	const struct thread *current,
	hal_cpu_id_t id)
{
	uint64_t now;
	bool slowed;

	/* Only the idle thread's departure changes the mask. */
	if (current == NULL || current != cpu->idle)
		return;

	/* The CPU is busy from here on, whatever sched_idle() has not yet cleared. */
	idle_mask_clear(id);

	/*
	 * The busy rate again.  A CPU that idled at the slow one charges the
	 * time it idled now, so that the thread it runs is not charged it at
	 * its first tick.
	 */
	slowed = kern_clock_tick_busy(id);
	if (!slowed)
		return;
	now = clock_ticks();
	if (now > cpu->tick_last) {
		(void)atomic_u64_fetch_add_relaxed(&cpu->times[SCHED_TIME_IDLE],
		    now - cpu->tick_last);
		cpu->tick_last = now;
	}
}

/*
 * Sets the affinity of a thread already on the CPU it is to stay on.
 *
 * Reports 0, or EBUSY when the thread is moving to another CPU or has
 * just left this one.
 */
static int
set_affinity_in_place(
	struct sched_cpu *cpu,
	struct thread *thread,
	hal_cpu_id_t id,
	enum sched_cpu_affinity affinity)
{
	unsigned long irq;
	int error;

	/* Sets the affinity under the lock an idle CPU takes the thread under. */
	irq = spin_lock_irqsave(&cpu->lock);

	/* Refuses a thread that has left, or sets its affinity. */
	if (thread->sched.cpu != id || thread->sched.need_migrate != 0) {
		/* The thread is on its way to another CPU. */
		error = EBUSY;
	} else {
		/* The thread stays queued here, now with the new affinity. */
		thread->sched.affinity = affinity;
		error = 0;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	/* Reports a thread that was no longer there to set. */
	if (error != 0)
		return error;

	/* Succeeded: the thread has the affinity. */
	return 0;
}

/*
 * Takes one queued thread off a CPU for another CPU to run; the caller
 * holds the victim's lock.
 *
 * The thread leaves the queue marked as migrating, as sched_set_cpu()
 * marks one, so a wakeup or an explicit migration meanwhile sees it in
 * transit.  The thread that would run next on the victim is taken first,
 * passing over the threads bound to the victim, which stay there.
 */
static struct thread *
take_stealable_locked(
	struct sched_cpu *victim)
{
	struct thread *thread;
	uint64_t now;
	int priority;

	/* Searches the queues from the highest priority down. */
	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW;
	     priority++) {
		/* Finds the first thread of this priority free to leave. */
		thread = first_free_thread(victim->woken[priority].head);
		if (thread == NULL)
			thread = first_free_thread(victim->run[priority].head);
		if (thread == NULL)
			continue;

		/* Leaves a thread already in transit or not simply runnable. */
		if (thread->sched.need_migrate != 0 ||
		    thread->state != THREAD_RUNNABLE ||
		    thread->task == NULL ||
		    (thread->flags & THREAD_FLAG_IDLE) != 0)
			continue;

		/*
		 * Leaves a thread queued during this tick where it is.  A child
		 * placed beside a parent that is about to wait runs there on a
		 * warm cache within the tick; taking it would move the child
		 * and leave the parent's CPU to halt and be woken again.  A
		 * thread still queued at the next tick has waited long enough.
		 */
		now = clock_ticks();
		if (thread->sched.queued_tick >= now)
			continue;

		/* Takes the thread out of the queue as a migrating one. */
		queue_remove_thread(victim, thread);
		thread->sched.need_migrate = SCHED_MIGRATING;
		return thread;
	}

	/* Nothing on the CPU can be taken. */
	return NULL;
}

/*
 * Finds the first thread of a queue that is free to move to another CPU.
 *
 * The bound threads are passed over, so a thread bound to a CPU neither
 * leaves it nor keeps the free threads queued behind it from leaving.
 * The caller holds the lock of the queue's CPU.
 */
static struct thread *
first_free_thread(
	struct thread *head)
{
	struct thread *thread;

	/* Walks the queue in the order its threads would run. */
	for (thread = head; thread != NULL; thread = thread->sched.next) {
		/* Leaves a thread bound to its CPU where it is. */
		if (thread->sched.affinity == SCHED_CPU_BOUND)
			continue;

		/* The first free thread is the one to take. */
		return thread;
	}

	/* Every queued thread is bound, or none is queued. */
	return NULL;
}

/*
 * Names a migrating thread's new CPU where its wakers look for it.
 *
 * A waker locks the CPU the thread names and marks a migrating thread's
 * wakeup pending under that lock.  The name changes under the old CPU's
 * lock, so every waker holding it has finished, and every later one
 * re-reads the name and takes the new CPU's lock: the migration then ends
 * under that lock without racing a waker's update of the migration word.
 */
static void
retarget_migrating(
	struct thread *thread,
	struct sched_cpu *old_cpu,
	hal_cpu_id_t target)
{
	unsigned long irq;

	/* Publishes the new CPU while no waker holds the old one's lock. */
	irq = spin_lock_irqsave(&old_cpu->lock);
	atomic_raw_store_release((volatile unsigned *)&thread->sched.cpu,
	    (unsigned)target);
	spin_unlock_irqrestore(&old_cpu->lock, irq);
}

/*
 * Moves one runnable thread from a busier CPU to this idle one.
 *
 * The HAL refuses a task whose stack is still being left on its old CPU,
 * so a thread that has only just been descheduled goes back where it was.
 */
static int
steal_runnable(
	hal_cpu_id_t self)
{
	struct sched_cpu *mine;
	struct sched_cpu *victim;
	struct thread *thread;
	unsigned offset;
	hal_cpu_id_t id;
	unsigned long irq;
	int error;
	int online;
	int backlog;
	int checked;
	int deferred;

	/* Visits the other online CPUs, starting after this one. */
	mine = sched_cpu_state(self);
	thread = NULL;
	victim = NULL;
	checked = 0;
	for (offset = 1;
	     offset < scheduler_cpu_count && thread == NULL;
	     offset++) {
		id = (hal_cpu_id_t)((self + offset) % scheduler_cpu_count);
		online = cpu_online(id);
		if (!online)
			continue;

		/* Skips a CPU with nothing queued, without taking its lock. */
		victim = sched_cpu_state(id);
		backlog = cpu_has_backlog(victim);
		if (!backlog)
			continue;

		/* Leaves the waiting work to a better idle CPU, asked once there is work. */
		if (!checked) {
			checked = 1;
			deferred = steal_deferred(self);
			if (deferred)
				return 0;
		}

		/* Takes a queued thread off the victim as a migrating one. */
		irq = spin_lock_irqsave(&victim->lock);
#if CONFIG_KERN_DESKTOP_BALANCER
		thread = hint_take_stealable_locked(victim, self);
#else
		thread = take_stealable_locked(victim);
#endif
		spin_unlock_irqrestore(&victim->lock, irq);

		/* Tries the next CPU when this one had nothing to give. */
		if (thread == NULL)
			continue;

		/* Moves the task here; a refusal puts the thread back where it was. */
		error = hal_task_transfer(thread->task, self);
		if (error != HAL_OK) {
			irq = spin_lock_irqsave(&victim->lock);
			thread->sched.need_migrate = 0;
#if CONFIG_KERN_DESKTOP_BALANCER
			queue_level_locked(victim, thread);
#endif
			queue_append(&victim->run[thread->sched.priority], thread,
			    SCHED_QUEUE_RUN);
			victim->need_resched = 1;
			spin_unlock_irqrestore(&victim->lock, irq);
			thread = NULL;
		}
	}

	/* Reports that no CPU had a thread to give. */
	if (thread == NULL)
		return 0;

	/* Sends later wakers to this CPU, under the lock they now take. */
	retarget_migrating(thread, victim, self);

	/* Queues the thread on this CPU, ending its migration. */
	irq = spin_lock_irqsave(&mine->lock);
	thread->sched.last_cpu = id;
	thread->sched.need_migrate = 0;
#if CONFIG_KERN_DESKTOP_BALANCER
	queue_level_locked(mine, thread);
#endif
	queue_append(&mine->run[thread->sched.priority], thread,
	    SCHED_QUEUE_RUN);
	mine->need_resched = 1;
	spin_unlock_irqrestore(&mine->lock, irq);

	/* Succeeded: this CPU has work to run. */
	return 1;
}

/*
 * Turns the latency diagnostic on when the boot line holds kern.perf=1.
 *
 * Off by default: it adds a counter reading to every switch and to every
 * entry of the VM metadata lock, and a line to the kernel log every two
 * seconds that would push the boot messages out of the ring.
 */
static void
perf_init(
	void)
{
	const char *line;
	uint64_t counter;
	uint64_t frequency;
	bool available;
	int asked;

	/* Looks for kern.perf=1 among the boot parameters. */
	line = kern_boot_handoff(SCHED_PERF_COMMAND_LINE);
	asked = kern_boot_parameters_token_present(line, SCHED_PERF_TOKEN);
	if (!asked)
		return;

	/* The diagnostic measures with the platform's monotonic counter. */
	available = kern_rtc_read_counter(&counter, &frequency);
	if (!available) {
		kern_logf("sched: kern.perf=1 asked, but the platform has no counter\n");
		return;
	}
	if (frequency == 0) {
		kern_logf("sched: kern.perf=1 asked, but the counter has no frequency\n");
		return;
	}

	/* Starts the first window now, then lets every path measure. */
	sched_perf_frequency = frequency;
	sched_perf_report_counter = counter;
	atomic_u64_store_release(&sched_perf_report_tick, clock_ticks());
	sched_perf_active = 1;
	kern_logf("sched: latency diagnostic on (kern.perf=1), one report every %u ms\n", SCHED_PERF_REPORT_MS);
}

/*
 * Stamps a thread that a wakeup or a preemption made runnable, so that the
 * latency diagnostic measures its wait to run.  SCHED_PERF_NONE clears the
 * stamp.  The CPU lock is held.
 */
static void
perf_mark_runnable_locked(
	struct sched_cpu *cpu,
	struct thread *thread,
	unsigned kind)
{
	/* Nothing is measured with the diagnostic off. */
	if (!sched_perf_active)
		return;

	/* Clears a stamp a reused thread may still carry. */
	if (kind == SCHED_PERF_NONE) {
		thread->sched.perf_runnable_at = 0;
		thread->sched.perf_runnable_kind = SCHED_PERF_NONE;
		return;
	}

	/* Records when, why and on which CPU the wait began, with that CPU's switch count. */
	thread->sched.perf_runnable_at = sched_perf_counter();
	thread->sched.perf_runnable_kind = kind;
	thread->sched.perf_runnable_cpu = (hal_cpu_id_t)(cpu - scheduler_cpus);
	thread->sched.perf_runnable_switches = cpu->perf_switch_count;
}

/*
 * Accounts a switch for the latency diagnostic.
 *
 * A stamped thread that now runs ends its wait, the switch is counted for
 * the CPU and against the thread switched away from, and a woken thread of
 * at least the new thread's priority that is still waiting is counted as
 * dropped: every caller clears the CPU's preemption mark with this switch,
 * so that thread now waits for the new one to sleep, go back to user mode
 * after another wakeup, or use up its quantum.  The CPU lock is held.
 *
 * Every switch goes through here, so the CPU time of the threads is also
 * counted here, with the diagnostic on or off.
 */
static void
perf_switch_locked(
	struct sched_cpu *cpu,
	struct thread *current,
	struct thread *next)
{
	hal_cpu_id_t id;
	uint64_t counts;
	int ahead;
	int priority;
	int last_priority;
	int waiting;

	/* Adds the time the thread left the CPU after, and starts the next's. */
	cpu_time_switch(current, next);

	/* Nothing is measured with the diagnostic off. */
	if (!sched_perf_active)
		return;

	/* Keeping the same thread is not a switch. */
	if (next == current)
		return;

	/* Ends the measured wait of a thread a wakeup or a preemption made runnable. */
	id = (hal_cpu_id_t)(cpu - scheduler_cpus);
	if (next->sched.perf_runnable_at != 0) {
		counts = sched_perf_counter() - next->sched.perf_runnable_at;

		/* The threads its CPU ran first; unknown when another CPU took it. */
		ahead = -1;
		if (next->sched.perf_runnable_cpu == id)
			ahead = (int)(cpu->perf_switch_count - next->sched.perf_runnable_switches);

		/* Counts the wait as a preempted or a woken one. */
		if (next->sched.perf_runnable_kind == SCHED_PERF_PREEMPTED) {
			cpu->perf.preempted++;
			perf_note_longest(&cpu->perf.preempted_longest, counts, next, ahead);
		} else {
			cpu->perf.woken++;
			perf_note_longest(&cpu->perf.woken_longest, counts, next, ahead);
		}

		next->sched.perf_runnable_at = 0;
		next->sched.perf_runnable_kind = SCHED_PERF_NONE;
	}

	/*
	 * Counts the switch.  The CPU's count since boot is what a waiting
	 * thread's stamp is compared with; the thread's own count tells the
	 * metadata lock how often its holder lost the CPU.
	 */
	cpu->perf.switches++;
	cpu->perf_switch_count++;
	if (current != NULL)
		current->sched.perf_switch_outs++;

	/* The idle thread runs only when nothing is queued. */
	if ((next->flags & THREAD_FLAG_IDLE) != 0)
		return;

	/* Looks for a woken thread of at least the new thread's priority. */
	last_priority = next->sched.priority;
	if (last_priority > SCHED_PRIOR_LOW)
		last_priority = SCHED_PRIOR_LOW;
	waiting = 0;
	for (priority = SCHED_PRIOR_HIGH; priority <= last_priority; priority++) {
		if (cpu->woken[priority].head != NULL)
			waiting = 1;
	}

	/* Counts the switch that left it waiting without the mark. */
	if (waiting)
		cpu->perf.dropped++;
}

/*
 * Counts the CPU time of a switch.  The CPU lock is held, so each thread's
 * time has one writer at a time.
 */
static void
cpu_time_switch(
	struct thread *current,
	struct thread *next)
{
	uint64_t now;
	uint64_t frequency;
	bool counted;

	/* Keeping the same thread is not a switch. */
	if (next == current)
		return;

	/* Reads the counter once for both sides; without one nothing is counted. */
	counted = kern_rtc_read_counter(&now, &frequency);
	if (!counted)
		return;

	/* Ends the run of the thread that leaves, unless it is the idle one. */
	if (current != NULL && (current->flags & THREAD_FLAG_IDLE) == 0U)
		cpu_time_stop(&current->sched.cpu_time, now);

	/* Begins the run of the thread that comes, unless it is the idle one. */
	if ((next->flags & THREAD_FLAG_IDLE) == 0U)
		cpu_time_start(&next->sched.cpu_time, now);
}

/*
 * Keeps a wait as the longest of its kind when it is longer than the one
 * kept: how long, when it ended, which thread, and how many ran first.
 */
static void
perf_note_longest(
	struct sched_perf_longest *longest,
	uint64_t counts,
	const struct thread *thread,
	int ahead)
{
	/* A wait no longer than the kept one changes nothing. */
	if (counts <= longest->counts)
		return;

	/* Replaces the kept wait. */
	longest->counts = counts;
	longest->end_ms = kern_ticks_to_ms(clock_ticks());
	sched_perf_identify(thread, &longest->who);
	longest->ahead = ahead;
}

/*
 * Keeps one CPU's longest wait of a kind when it is longer than the total's.
 */
static void
perf_merge_longest(
	struct sched_perf_longest *total,
	const struct sched_perf_longest *longest)
{
	/* A wait no longer than the kept one changes nothing. */
	if (longest->counts <= total->counts)
		return;

	/* Takes the CPU's wait. */
	*total = *longest;
}

/*
 * Writes the latency diagnostic's report when its interval has passed.
 *
 * The thread that moves the report tick forward writes it; one that loses
 * the race to another CPU goes on.
 */
static void
perf_report_if_due(
	void)
{
	uint64_t now;
	uint64_t last;
	uint64_t interval;
	int claimed;

	/* Waits for the interval to pass since the last report. */
	now = clock_ticks();
	last = atomic_u64_load_acquire(&sched_perf_report_tick);
	interval = kern_ms_to_ticks(SCHED_PERF_REPORT_MS);
	if (now - last < interval)
		return;

	/* Claims the report. */
	claimed = atomic_u64_compare_exchange(&sched_perf_report_tick, &last, now);
	if (!claimed)
		return;

	/* Writes it. */
	perf_report();
}

/*
 * Writes one line of the latency diagnostic and starts a new window.
 *
 * The line gives the uptime and the window's length, the switches, the
 * woken and the preempted threads that ran with the longest wait of each
 * (microseconds, the uptime when it ended, pid/tid/command, and how many
 * threads ran first), the dropped preemption marks, and the metadata
 * lock's part: its entries, the waits for it and the longest one, and its
 * longest hold, each with the address vm_metadata_enter() was called from.
 * report_us is what the previous report cost the thread that wrote it.
 * The caller is on its way back to user mode and holds nothing.
 */
static void
perf_report(
	void)
{
	struct sched_perf_window total;
	struct sched_perf_window window;
	struct vm_metadata_perf meta;
	struct sched_cpu *cpu;
	char meta_text[256];
	uint64_t started;
	uint64_t finished;
	uint64_t previous_cost;
	uint64_t counter;
	uint64_t elapsed_ms;
	unsigned long irq;
	unsigned online;
	hal_cpu_id_t id;
	int online_cpu;
	int taken;

	/* Starts measuring what this report costs the thread that writes it. */
	started = sched_perf_counter();
	previous_cost = atomic_u64_load_acquire(&sched_perf_report_cost);

	/* Gathers every online CPU's window and starts a new one there. */
	kern_memset(&total, 0, sizeof(total));
	online = 0;
	for (id = 0; id < scheduler_cpu_count; id++) {
		online_cpu = cpu_online(id);
		if (!online_cpu)
			continue;

		/* Takes the CPU's window and empties it. */
		cpu = sched_cpu_state(id);
		irq = spin_lock_irqsave(&cpu->lock);

		window = cpu->perf;
		kern_memset(&cpu->perf, 0, sizeof(cpu->perf));

		spin_unlock_irqrestore(&cpu->lock, irq);

		/* Adds the CPU's counts and keeps the longest waits. */
		online++;
		total.switches += window.switches;
		total.woken += window.woken;
		total.preempted += window.preempted;
		total.dropped += window.dropped;
		perf_merge_longest(&total.woken_longest, &window.woken_longest);
		perf_merge_longest(&total.preempted_longest, &window.preempted_longest);
	}

	/* Measures the window. */
	counter = sched_perf_counter();
	elapsed_ms = sched_perf_counts_to_us(counter - sched_perf_report_counter) / 1000U;
	sched_perf_report_counter = counter;

	/* Writes the metadata lock's part, which a held lock leaves to the next report. */
	taken = vm_metadata_perf_take(&meta);
	if (taken) {
		kern_snprintf(meta_text, sizeof(meta_text),
		    "meta takes=%llu waits=%llu max_us=%llu end_ms=%llu who=%d/%d/%s at=%p"
		    " | hold max_us=%llu end_ms=%llu who=%d/%d/%s at=%p switched=%llu",
		    (unsigned long long)meta.takes,
		    (unsigned long long)meta.waits,
		    (unsigned long long)sched_perf_counts_to_us(meta.wait_counts),
		    (unsigned long long)meta.wait_end_ms,
		    meta.waiter.pid,
		    meta.waiter.tid,
		    meta.waiter.name,
		    meta.wait_from,
		    (unsigned long long)sched_perf_counts_to_us(meta.hold_counts),
		    (unsigned long long)meta.hold_end_ms,
		    meta.holder.pid,
		    meta.holder.tid,
		    meta.holder.name,
		    meta.hold_from,
		    (unsigned long long)meta.hold_switched);
	} else {
		kern_snprintf(meta_text, sizeof(meta_text), "meta held (left to the next report)");
	}

	/* Writes the line, with what the previous report cost its writer. */
	kern_logf("kern: perf at_ms=%llu ms=%llu cpus=%u switches=%llu report_us=%llu"
	    " | woken=%llu max_us=%llu end_ms=%llu who=%d/%d/%s ahead=%d"
	    " | preempted=%llu max_us=%llu end_ms=%llu who=%d/%d/%s ahead=%d dropped=%llu"
	    " | %s\n",
	    (unsigned long long)kern_ticks_to_ms(clock_ticks()),
	    (unsigned long long)elapsed_ms,
	    online,
	    (unsigned long long)total.switches,
	    (unsigned long long)sched_perf_counts_to_us(previous_cost),
	    (unsigned long long)total.woken,
	    (unsigned long long)sched_perf_counts_to_us(total.woken_longest.counts),
	    (unsigned long long)total.woken_longest.end_ms,
	    total.woken_longest.who.pid,
	    total.woken_longest.who.tid,
	    total.woken_longest.who.name,
	    total.woken_longest.ahead,
	    (unsigned long long)total.preempted,
	    (unsigned long long)sched_perf_counts_to_us(total.preempted_longest.counts),
	    (unsigned long long)total.preempted_longest.end_ms,
	    total.preempted_longest.who.pid,
	    total.preempted_longest.who.tid,
	    total.preempted_longest.who.name,
	    total.preempted_longest.ahead,
	    (unsigned long long)total.dropped,
	    meta_text);

#if SCHED_WAKE_LATENCY
	/* The build with the wake histogram writes it with the same window. */
	sched_wake_latency_report();
#endif

	/* Keeps this report's cost for the next line. */
	finished = sched_perf_counter();
	atomic_u64_store_release(&sched_perf_report_cost, finished - started);
}

#if CONFIG_KERN_DESKTOP_BALANCER
/*
 * Charges a tick's time to the running user thread's balancer counters;
 * the CPU's lock is held and interrupts are masked.
 */
static void
hint_charge_tick_locked(
	struct thread *thread,
	uint64_t ticks,
	int kernel)
{
	unsigned streak;

	/* Adds the time the thread ran, in the kernel or not. */
	(void)atomic_u64_fetch_add_relaxed(&thread->sched.hint.run_ticks, ticks);

	/* Time in the kernel is neither a streak in user mode nor its end. */
	if (kernel)
		return;

	/*
	 * Lengthens the streak since the thread's last system call, stopping
	 * at the maximum so that a thread that never calls stays busy.  Only
	 * this CPU writes it now: the thread's system call entry runs on the
	 * CPU the thread runs on, with interrupts masked as here.
	 */
	streak = atomic_raw_load_relaxed(&thread->sched.hint.user_streak);
	if (ticks >= (uint64_t)(SCHED_HINT_STREAK_MAX - streak)) {
		streak = SCHED_HINT_STREAK_MAX;
	} else {
		streak += (unsigned)ticks;
	}

	/* Publishes the streak the balancer reads. */
	atomic_raw_store_relaxed(&thread->sched.hint.user_streak, streak);
}

/*
 * Counts a sleeping thread made runnable; the lock of the thread's CPU is
 * held.
 */
static void
hint_note_wakeup_locked(
	struct thread *thread)
{
	/*
	 * Whichever CPU holds the thread counts it under its lock, so two
	 * wakeups of one thread are never counted at once.
	 */
	(void)atomic_raw_fetch_add_relaxed(&thread->sched.hint.wakeups, 1U);
}

/* Adds one to a hint counter of a CPU. */
static void
hint_count(
	struct sched_cpu *cpu,
	unsigned counter)
{
	/* Any CPU may count here; the sum is read without a lock. */
	(void)atomic_u64_fetch_add_relaxed(&cpu->hint_counts[counter], 1U);
}

/* Tests whether a thread is a user thread, the only kind that takes hints. */
static int
hint_user_thread(
	const struct thread *thread)
{
	/* The idle threads and the kernel's own threads keep their levels. */
	if ((thread->flags & THREAD_FLAG_IDLE) != 0)
		return 0;
	if (thread->proc == NULL || thread->proc == &process0)
		return 0;

	/* A thread of a user process. */
	return 1;
}

/* Tests whether every field of a hint is one the scheduler knows. */
static int
hint_valid(
	const struct sched_hint *hint)
{
	/* The kind of core, the strength and the flags. */
	if (hint->core > SCHED_HINT_CORE_EFFICIENT)
		return 0;
	if (hint->strength > SCHED_HINT_PLACE_IDLE)
		return 0;
	if ((hint->flags & ~SCHED_HINT_NO_OVERFLOW) != 0U)
		return 0;

	/* The level, from the kernel's default down. */
	if (hint->priority < SCHED_HINT_LEVEL_HIGHEST || hint->priority > SCHED_HINT_LEVEL_LOWEST)
		return 0;

	/* Every field is known. */
	return 1;
}

/*
 * Tests whether a thread is in a state whose hint and place stay as they
 * are: not started yet (its creator places it), leaving or gone (its task
 * may be torn down), or bound to its CPU.  The lock of its CPU is held.
 */
static int
hint_refused_state(
	const struct thread *thread)
{
	/* Only a started thread that is not leaving. */
	if (thread->state != THREAD_RUNNABLE &&
	    thread->state != THREAD_RUNNING &&
	    thread->state != THREAD_SLEEPING)
		return 1;

	/* A bound thread keeps its CPU. */
	if (thread->sched.affinity == SCHED_CPU_BOUND)
		return 1;

	/* The thread may take a hint and move. */
	return 0;
}

/*
 * Brings a user thread being queued back to its level, and ends its
 * one-quantum raise and its handoff mark: a queued thread is not running.
 * A thread inside the kernel is not queued below the user default.  The
 * lock of the CPU it is queued on is held.
 */
static void
queue_level_locked(
	struct sched_cpu *cpu,
	struct thread *thread)
{
	int in_kernel;
	int level;
	int user;

	/* The kernel's threads keep the level they were made with. */
	user = hint_user_thread(thread);
	if (!user)
		return;

	/* The raise and the handoff mark live only until the thread is queued. */
	thread->sched.hint.raised = 0;
	thread->sched.hint.move_pending = 0;

	/* Its base level, held up while it may hold a lock in the kernel. */
	in_kernel = 0;
	if (thread->accounting_kernel_depth != 0)
		in_kernel = 1;
	level = sched_hint_queue_level(thread->sched.hint.base_priority, in_kernel);
	if (level != thread->sched.hint.base_priority)
		hint_count(cpu, SCHED_HINT_COUNT_KERNEL_HELD);
	thread->sched.priority = level;
}

/*
 * Brings a user thread that a wakeup took the CPU from back to its level,
 * unless it runs the quantum a starvation raise gave it: that one keeps
 * the raised level, so that it finishes the rest of the quantum before
 * its peers, and only loses its handoff mark.  The lock of its CPU is
 * held.
 */
static void
queue_level_preempted_locked(
	struct sched_cpu *cpu,
	struct thread *thread)
{
	int user;

	/* The kernel's threads keep the level they were made with. */
	user = hint_user_thread(thread);
	if (!user)
		return;

	/*
	 * A raised thread stays raised until it is queued for another reason:
	 * a wakeup that comes every few milliseconds would otherwise cut every
	 * raise to a fraction of its quantum.
	 */
	if (thread->sched.hint.raised != 0) {
		thread->sched.hint.move_pending = 0;
		return;
	}

	/* Any other thread goes back to its level as when it is queued. */
	queue_level_locked(cpu, thread);
}

/* Reports the published table of the CPUs' kinds, or NULL while none is. */
static const struct sched_cpu_class *
hint_classes(
	void)
{
	unsigned published;

	/* None while no table names both kinds. */
	published = atomic_raw_load_acquire(&hint_table_published);
	if (published == 0U)
		return NULL;

	/* The table last published. */
	return hint_tables[published - 1U];
}

/* Reports the kind of a CPU, ANY while no table is published. */
static unsigned
hint_cpu_core(
	hal_cpu_id_t cpu)
{
	const struct sched_cpu_class *classes;

	/* A CPU of no published kind. */
	classes = hint_classes();
	if (classes == NULL || cpu >= scheduler_cpu_count)
		return SCHED_HINT_CORE_ANY;

	/* The kind the table names. */
	return classes[cpu].core;
}

/*
 * Chooses a CPU of a kind from the CPUs as they are now, or HAL_CPU_MAX.
 *
 * The idle and waiting work of each CPU is read without its lock: a stale
 * reading costs one choice that the chosen CPU finds already taken.
 */
static hal_cpu_id_t
hint_choose(
	unsigned core,
	unsigned mode)
{
	const struct sched_cpu_class *classes;
	uint64_t idle[KERN_CPU_MASK_WORDS];
	uint64_t backlog[KERN_CPU_MASK_WORDS];
	kern_cpu_id_t chosen;
	unsigned index;
	int online;
	int waiting;

	/* No table, no kind to choose by. */
	classes = hint_classes();
	if (classes == NULL)
		return HAL_CPU_MAX;

	/* The halted CPUs, less the ones offline, and the CPUs with work waiting. */
	for (index = 0U; index < KERN_CPU_MASK_WORDS; index++) {
		idle[index] = atomic_u64_load_acquire(&scheduler_idle_mask.bits[index]);
		backlog[index] = 0U;
	}

	/* Takes the offline CPUs out of the idle set and marks each CPU with threads waiting. */
	for (index = 0U; index < scheduler_cpu_count; index++) {
		online = cpu_online(index);
		if (!online)
			idle[index / 64U] &= ~((uint64_t)1U << (index % 64U));
		waiting = cpu_has_backlog(&scheduler_cpus[index]);
		if (waiting)
			backlog[index / 64U] |= (uint64_t)1U << (index % 64U);
	}

	/* The choice itself, by the rules of the kinds. */
	chosen = sched_hint_choose(classes, scheduler_cpu_count, idle, backlog, core, mode);
	if (chosen >= scheduler_cpu_count)
		return HAL_CPU_MAX;

	/* Succeeded: the CPU to go to. */
	return (hal_cpu_id_t)chosen;
}

/*
 * Locks the CPU that holds a thread, re-reading which one under the lock,
 * as a waker does.  Reports the CPU with its lock held and its number, or
 * NULL for a thread on no CPU of the scheduler.
 */
static struct sched_cpu *
hint_lock_thread_cpu(
	struct thread *thread,
	unsigned long *irq,
	hal_cpu_id_t *id)
{
	struct sched_cpu *cpu;
	hal_cpu_id_t candidate;

	/* Follows the thread until the CPU it names is the one locked. */
	for (;;) {
		candidate = (hal_cpu_id_t)atomic_raw_load_acquire(
		    (volatile unsigned *)&thread->sched.cpu);
		if (candidate >= scheduler_cpu_count)
			return NULL;
		cpu = sched_cpu_state(candidate);
		*irq = spin_lock_irqsave(&cpu->lock);
		if (candidate == thread->sched.cpu)
			break;
		spin_unlock_irqrestore(&cpu->lock, *irq);
	}

	/* Succeeded: the thread's CPU, locked. */
	*id = candidate;
	return cpu;
}

/*
 * Gives a new user thread its creator's hint and level, so that a command
 * a shell starts, or a thread of an application, begins where its creator
 * runs best.  A kernel thread keeps the level it was made with even when a
 * user thread made it.
 */
static void
hint_inherit(
	struct thread *thread)
{
	struct thread *creator;
	struct sched_cpu *cpu;
	struct sched_hint hint;
	uint8_t base;
	bool enabled;
	int user;

	/* Only a user thread made by a user thread inherits. */
	user = hint_user_thread(thread);
	if (!user)
		return;
	creator = curthread;
	if (creator == NULL)
		return;
	user = hint_user_thread(creator);
	if (!user)
		return;

	/*
	 * Reads the creator's hint under its CPU's lock, the one a hint is
	 * stored under, so that the kind and the level come from one hint.
	 * The creator runs here and cannot move with interrupts off.
	 */
	enabled = hal_irq_disable();
	cpu = sched_cpu_state(hal_cpu_current());
	spin_lock(&cpu->lock);
	hint = creator->sched.hint.hint;
	base = creator->sched.hint.base_priority;
	spin_unlock(&cpu->lock);
	if (enabled)
		hal_irq_enable();

	/* The new thread is not on any queue yet; its fields are its creator's to set. */
	thread->sched.hint.hint = hint;
	thread->sched.hint.base_priority = base;
	thread->sched.priority = base;
}

/* Chooses an idle CPU of the kind a new thread asks for, or HAL_CPU_MAX. */
static hal_cpu_id_t
hint_place_new(
	const struct thread *thread)
{
	hal_cpu_id_t cpu;

	/* A thread that asks for no kind goes where the scheduler would put it. */
	if (thread->sched.hint.hint.strength == 0U ||
	    thread->sched.hint.hint.core == SCHED_HINT_CORE_ANY)
		return HAL_CPU_MAX;

	/* The placement order of the kind. */
	cpu = hint_choose(thread->sched.hint.hint.core, SCHED_HINT_CHOOSE_PLACE);

	/* Reports the CPU, or none. */
	return cpu;
}

/*
 * Reports the kind of core the thread that would run next on a CPU asks
 * for, ANY when it asks for none.  The CPU's lock is held.
 */
static unsigned
hint_waiting_core_locked(
	struct sched_cpu *cpu)
{
	struct thread *thread;
	int priority;
	int user;

	/* The first thread of the highest level with work. */
	priority = best_priority_locked(cpu);
	if (priority < 0)
		return SCHED_HINT_CORE_ANY;
	thread = cpu->woken[priority].head;
	if (thread == NULL)
		thread = cpu->run[priority].head;
	if (thread == NULL)
		return SCHED_HINT_CORE_ANY;

	/* Its kind, if it is a user thread that asks for one. */
	user = hint_user_thread(thread);
	if (!user || thread->sched.hint.hint.strength == 0U)
		return SCHED_HINT_CORE_ANY;

	/* Reports the kind. */
	return thread->sched.hint.hint.core;
}

/* Chooses an idle CPU of a kind to help a busy one, or HAL_CPU_MAX. */
static hal_cpu_id_t
hint_helper_cpu(
	unsigned core,
	hal_cpu_id_t except)
{
	hal_cpu_id_t cpu;

	/* A waiting thread of no kind takes any helper. */
	if (core == SCHED_HINT_CORE_ANY)
		return HAL_CPU_MAX;

	/* An idle CPU of the kind, not the busy one. */
	cpu = hint_choose(core, SCHED_HINT_CHOOSE_MOVE);
	if (cpu == except)
		return HAL_CPU_MAX;

	/* Reports the CPU, or none. */
	return cpu;
}

/*
 * Takes one queued thread off a CPU for an idle CPU to run, preferring the
 * kinds of core the threads ask for; the caller holds the victim's lock.
 *
 * Level by level from the highest, a thread that asks for the stealing
 * CPU's kind goes first, then the first other thread that may go: one
 * that asked not to overflow to another kind stays until it has waited the
 * starvation limit.  Without a table of kinds it is the ordinary steal.
 */
static struct thread *
hint_take_stealable_locked(
	struct sched_cpu *victim,
	hal_cpu_id_t self)
{
	const struct sched_cpu_class *classes;
	struct thread *thread;
	struct thread *chosen;
	struct thread *fallback;
	struct sched_queue *queues[2];
	unsigned self_core;
	unsigned which;
	uint64_t now;
	int priority;
	int stealable;
	int preferred;

	/* Without kinds every CPU is the same to every thread. */
	classes = hint_classes();
	if (classes == NULL) {
		thread = take_stealable_locked(victim);
		return thread;
	}

	/* The kind of the CPU that steals. */
	self_core = classes[self].core;

	/* Searches the levels from the highest down. */
	now = clock_ticks();
	for (priority = SCHED_PRIOR_HIGH; priority <= SCHED_PRIOR_LOW; priority++) {
		/* The woken queue of the level first, then its run queue, in their order. */
		queues[0] = &victim->woken[priority];
		queues[1] = &victim->run[priority];
		chosen = NULL;
		fallback = NULL;
		for (which = 0U; which < 2U && chosen == NULL; which++) {
			for (thread = queues[which]->head; thread != NULL; thread = thread->sched.next) {
				stealable = hint_stealable(thread, self_core, now, &preferred);
				if (!stealable)
					continue;
				if (preferred) {
					chosen = thread;
					break;
				}

				/* The first thread that may go is kept in case none asks for this kind. */
				if (fallback == NULL)
					fallback = thread;
			}
		}

		/* Without a thread of the stealer's kind the first one that may go is taken; with none, the next level is tried. */
		if (chosen == NULL)
			chosen = fallback;
		if (chosen == NULL)
			continue;

		/* Takes the thread out of the queue as a migrating one. */
		queue_remove_thread(victim, chosen);
		chosen->sched.need_migrate = SCHED_MIGRATING;
		return chosen;
	}

	/* Nothing on the CPU can be taken. */
	return NULL;
}

/*
 * Tests whether a queued thread may be stolen by a CPU of a kind, and
 * whether it asks for that kind.  The victim's lock is held.
 */
static int
hint_stealable(
	const struct thread *thread,
	unsigned self_core,
	uint64_t now,
	int *preferred)
{
	int user;

	/* Starts by saying the thread does not ask for the stealer's kind. */
	*preferred = 0;

	/* A bound thread, one in transit, or one not simply runnable stays. */
	if (thread->sched.affinity == SCHED_CPU_BOUND)
		return 0;
	if (thread->sched.need_migrate != 0 ||
	    thread->state != THREAD_RUNNABLE ||
	    thread->task == NULL ||
	    (thread->flags & THREAD_FLAG_IDLE) != 0)
		return 0;

	/* A thread queued during this tick runs where it is, as without hints. */
	if (thread->sched.queued_tick >= now)
		return 0;

	/* A thread that asks for no kind, or a CPU of no kind, is an ordinary steal. */
	user = hint_user_thread(thread);
	if (!user ||
	    thread->sched.hint.hint.strength == 0U ||
	    thread->sched.hint.hint.core == SCHED_HINT_CORE_ANY ||
	    self_core == SCHED_HINT_CORE_ANY)
		return 1;

	/* A thread of the stealer's kind is the one to take. */
	if (thread->sched.hint.hint.core == self_core) {
		*preferred = 1;
		return 1;
	}

	/* A thread that asked not to overflow waits the starvation limit for its own kind. */
	if ((thread->sched.hint.hint.flags & SCHED_HINT_NO_OVERFLOW) != 0U &&
	    now - thread->sched.queued_tick < hint_starve_ticks)
		return 0;

	/* Another kind may take it: overflowing is better than waiting. */
	return 1;
}

/*
 * Raises one user thread that waited too long behind the running one to
 * the running level (never above the kernel's default) for one quantum.
 * The CPU's lock is held.
 */
static void
hint_starve_locked(
	struct sched_cpu *cpu,
	const struct thread *running,
	uint64_t now)
{
	struct thread *thread;
	struct sched_queue *queue;
	uint64_t waited;
	unsigned which;
	int priority;
	int level;
	int user;

	/* Looks at the first thread of each level below the running one. */
	for (priority = running->sched.priority + 1; priority <= SCHED_PRIOR_LOW; priority++) {
		for (which = 0U; which < 2U; which++) {
			/* The woken queue of the level, then its run queue. */
			queue = &cpu->run[priority];
			if (which == 0U)
				queue = &cpu->woken[priority];
			thread = queue->head;
			if (thread == NULL)
				continue;

			/*
			 * Only a user thread.  One already raised is looked at too:
			 * a higher level that started running after its raise, or a
			 * wakeup that put it back behind such a level, would
			 * otherwise leave it waiting for good, since it keeps the
			 * raise until it is queued again.  It is raised only to a
			 * level above the one it has.
			 */
			user = hint_user_thread(thread);
			if (!user)
				continue;

			/* How long it waited, and the level that wait earns. */
			waited = 0U;
			if (now > thread->sched.queued_tick)
				waited = now - thread->sched.queued_tick;
			level = sched_hint_starve_level(running->sched.priority, priority, waited,
			    hint_starve_ticks);
			if (level < 0)
				continue;

			/*
			 * Moves it to the woken queue of that level for one quantum;
			 * the next time it is queued it is back at its own.  One
			 * raise a tick is enough to keep every waiter moving.
			 */
			queue_remove(queue, thread);
			thread->sched.priority = level;
			thread->sched.hint.raised = 1;
			queue_append(&cpu->woken[level], thread, SCHED_QUEUE_WOKEN);
			if (level <= running->sched.priority)
				cpu->preempt = 1;
			cpu->need_resched = 1;
			hint_count(cpu, SCHED_HINT_COUNT_STARVED);
			return;
		}
	}
}

/*
 * Tests whether a thread that is not running may be moved by a hint now.
 * The lock of the CPU it was on is held.  Reports 0, EBUSY for a thread
 * that moved meanwhile, is moving, or is running, or ESRCH for one that is
 * leaving or bound.
 */
static int
hint_movable_locked(
	const struct thread *thread,
	hal_cpu_id_t id)
{
	int refused;

	/* A thread that left the CPU, or is on its way somewhere, is not ours to move. */
	if (thread->sched.cpu != id || thread->sched.need_migrate != 0)
		return EBUSY;

	/* A thread leaving, gone, or bound stays. */
	refused = hint_refused_state(thread);
	if (refused)
		return ESRCH;

	/* A waiting thread is on a run or woken queue. */
	if (thread->state == THREAD_RUNNABLE) {
		if (thread->sched.queue_kind == SCHED_QUEUE_RUN ||
		    thread->sched.queue_kind == SCHED_QUEUE_WOKEN)
			return 0;
		return EBUSY;
	}

	/* A sleeping thread is on the sleep queue when it has a deadline, else on none. */
	if (thread->state == THREAD_SLEEPING)
		return 0;

	/* A running thread is handed off, not moved. */
	return EBUSY;
}

/*
 * Moves a user thread that is not running to another CPU for its hint.
 *
 * It is the move sched_set_cpu() makes, with the thread's state checked
 * again under its CPU's lock and its affinity left as it is.  A wakeup
 * that arrives during the move is applied where the thread ends up.
 * Reports 0, EBUSY, ESRCH, or EIO when the task could not move.
 */
static int
hint_move(
	struct thread *thread,
	hal_cpu_id_t old,
	hal_cpu_id_t target)
{
	struct sched_cpu *old_cpu;
	struct sched_cpu *new_cpu;
	unsigned old_kind;
	unsigned pending;
	unsigned long irq;
	int timed;
	int error;

	/* Takes the thread off its CPU's queues and marks it migrating, if it still may move. */
	old_cpu = sched_cpu_state(old);
	irq = spin_lock_irqsave(&old_cpu->lock);

	error = hint_movable_locked(thread, old);
	if (error != 0) {
		spin_unlock_irqrestore(&old_cpu->lock, irq);
		return error;
	}

	/* Treats a thread that waited on the woken queue as one on the run queue. */
	old_kind = thread->sched.queue_kind;
	if (old_kind == SCHED_QUEUE_WOKEN)
		old_kind = SCHED_QUEUE_RUN;
	queue_remove_thread(old_cpu, thread);
	thread->sched.need_migrate = SCHED_MIGRATING;

	spin_unlock_irqrestore(&old_cpu->lock, irq);

	/* Moves the task; a refusal (a task still leaving its CPU) puts the thread back. */
	error = hal_task_transfer(thread->task, target);
	if (error != HAL_OK) {
		irq = spin_lock_irqsave(&old_cpu->lock);
		pending = thread->sched.need_migrate & SCHED_WAKE_PENDING;
		thread->sched.need_migrate = 0;
		if (pending && thread->state == THREAD_SLEEPING) {
			old_kind = SCHED_QUEUE_RUN;
			hint_note_wakeup_locked(thread);
		}

		/* Puts the thread back on the queue kind it was taken from. */
		if (old_kind == SCHED_QUEUE_RUN) {
			thread->state = THREAD_RUNNABLE;
			queue_level_locked(old_cpu, thread);
			queue_append(&old_cpu->run[thread->sched.priority], thread,
			    SCHED_QUEUE_RUN);
			old_cpu->need_resched = 1;
		} else if (old_kind == SCHED_QUEUE_SLEEP) {
			queue_append(&old_cpu->sleep, thread, SCHED_QUEUE_SLEEP);
		}

		/* Whether the thread sleeps with a deadline the CPU must watch. */
		timed = old_kind == SCHED_QUEUE_SLEEP && thread->sched.wakeup_tick != 0;

		spin_unlock_irqrestore(&old_cpu->lock, irq);

		/* A runnable thread or a deadline back on the old CPU wakes it. */
		if (old_kind == SCHED_QUEUE_RUN || timed)
			notify_cpu(old);
		if (error == HAL_ERR_BUSY)
			return EBUSY;
		return EIO;
	}

	/* Sends later wakers to the new CPU, under the lock they now take. */
	retarget_migrating(thread, old_cpu, target);

	/* Queues the thread on the new CPU, applying a pending wakeup. */
	new_cpu = sched_cpu_state(target);
	irq = spin_lock_irqsave(&new_cpu->lock);

	pending = thread->sched.need_migrate & SCHED_WAKE_PENDING;
	thread->sched.last_cpu = old;
	thread->sched.need_migrate = 0;
	if (pending && thread->state == THREAD_SLEEPING) {
		old_kind = SCHED_QUEUE_RUN;
		hint_note_wakeup_locked(thread);
	}

	/* Puts the thread on the queue kind it was taken from. */
	if (old_kind == SCHED_QUEUE_RUN) {
		thread->state = THREAD_RUNNABLE;
		queue_level_locked(new_cpu, thread);
		queue_append(&new_cpu->run[thread->sched.priority], thread,
		    SCHED_QUEUE_RUN);
		new_cpu->need_resched = 1;
	} else if (old_kind == SCHED_QUEUE_SLEEP) {
		queue_append(&new_cpu->sleep, thread, SCHED_QUEUE_SLEEP);
	}

	/* Whether the thread sleeps with a deadline the CPU must watch. */
	timed = old_kind == SCHED_QUEUE_SLEEP && thread->sched.wakeup_tick != 0;

	spin_unlock_irqrestore(&new_cpu->lock, irq);

	/* A runnable thread, or a deadline the new CPU's idle tick may not be watching, wakes it. */
	if (old_kind == SCHED_QUEUE_RUN || timed)
		notify_cpu(target);

	/* Succeeded: the thread is on the new CPU. */
	return 0;
}

/*
 * Tests whether a CPU's running thread is marked for a handoff that may
 * start now.  The CPU's lock is held.
 */
static int
hint_handoff_due_locked(
	const struct sched_cpu *cpu,
	const struct thread *thread)
{
	/* Only the CPU's running user thread, with the mark. */
	if (thread == NULL || thread != cpu->current)
		return 0;
	if ((thread->flags & THREAD_FLAG_IDLE) != 0 || thread->state != THREAD_RUNNING)
		return 0;
	if (thread->sched.hint.move_pending == 0)
		return 0;

	/* Not while preemption is held off, and not while the seat is taken. */
	if (cpu->preempt_count != 0U || cpu->handoff != NULL)
		return 0;

	/* The handoff may start. */
	return 1;
}

/*
 * Hands the running thread to an idle CPU of the kind its hint asks for.
 *
 * The thread is put in the CPU's handoff seat marked migrating, without
 * being queued anywhere, and the CPU switches to its next thread.  Its
 * task can only move once it has stopped, so the successor (or the next
 * tick) completes the move.  Without an idle CPU of the kind now, the mark
 * is dropped and the thread runs on.
 */
static void
hint_handoff(
	void)
{
	struct thread *current;
	struct thread *next;
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	hal_cpu_id_t target;
	unsigned long ignored;
	unsigned mode;
	unsigned here;
	bool enabled;
	int due;

	/* Enters this CPU's run queue with interrupts disabled. */
	enabled = hal_irq_disable();
	current = curthread;
	id = hal_cpu_current();
	cpu = sched_cpu_state(id);
	ignored = spin_lock_irqsave(&cpu->lock);

	(void)ignored;

	/* Inside an interrupt the move waits; the next tick decides it again. */
	if (sched_switch_deferred(cpu, SCHED_DEFER_MOVE)) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* The mark may have gone, or the seat been taken, since it was seen. */
	due = hint_handoff_due_locked(cpu, current);
	if (!due || current->sched.cpu != id) {
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* The mark is spent: this handoff is under way or refused. */
	current->sched.hint.move_pending = 0;

	/* A bound thread is never handed off; it would leave its CPU. */
	if (current->sched.affinity != SCHED_CPU_FREE) {
		hint_count(cpu, SCHED_HINT_COUNT_FAILURES);
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* Chooses the CPU again now: an idle one of the kind, its whole core idle if asked. */
	mode = SCHED_HINT_CHOOSE_MOVE;
	if (current->sched.hint.hint.strength == SCHED_HINT_PLACE_IDLE)
		mode = SCHED_HINT_CHOOSE_MOVE_IDLE_CORE;
	target = HAL_CPU_MAX;
	here = hint_cpu_core(id);
	if (here != current->sched.hint.hint.core)
		target = hint_choose(current->sched.hint.hint.core, mode);
	if (target == HAL_CPU_MAX || target == id) {
		hint_count(cpu, SCHED_HINT_COUNT_REFUSED);
		spin_unlock(&cpu->lock);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/*
	 * Seats the thread as a migrating one that no queue holds: a waker
	 * marks its wakeup pending, a steal or another move leaves it alone,
	 * and only the seat's owner moves it.
	 */
	current->state = THREAD_RUNNABLE;
	current->sched.need_migrate = SCHED_MIGRATING;
	cpu->handoff = current;
	cpu->handoff_target = target;
	cpu->handoff_retried = 0;

	/* Picks the next thread here, or idle. */
	next = pick_next_locked(cpu);
	if (next == NULL)
		next = cpu->idle;
	if (next == NULL)
		HAL_FATAL("handoff without idle thread");
	next->state = THREAD_RUNNING;
#if SCHED_WAKE_LATENCY
	wake_latency_account(next);
#endif
	perf_switch_locked(cpu, current, next);
	next->sched.last_cpu = id;
	if (next->sched.quantum == 0)
		next->sched.quantum = SCHED_QUANTUM_TICKS;
	place_note_current_locked(cpu, next);
	cpu->need_resched = 0;
	cpu->preempt = 0;
	spin_unlock(&cpu->lock);

	/* Switches away; the successor moves this thread to its new CPU. */
	sched_context_switch(current, next);

	/* Resumed on the new CPU: completes what was left for this CPU's successor. */
	complete_retired(sched_cpu_state(hal_cpu_current()));
	complete_handoff(sched_cpu_state(hal_cpu_current()));
	if (enabled)
		hal_irq_enable();
}
#endif

/*
 * Maps a POSIX nice value (-20 .. 20) to a scheduler priority level.
 * Negative nice values run one level above the user default so that
 * latency-sensitive services (such as the compositor) are not preempted
 * by equal-priority user threads when the desktop balancer is not built.
 */
int
sched_nice_priority(
	int nice_value)
{
	/* Urgent nice values run one level above the user default. */
	if (nice_value < 0)
		return SCHED_PRIORITY_DEFAULT - 1;

	/* Patient nice values run below the user default. */
	if (nice_value >= 10)
		return SCHED_PRIORITY_DEFAULT + 2;
	if (nice_value > 0)
		return SCHED_PRIORITY_DEFAULT + 1;

	/* Zero keeps the user default. */
	return SCHED_PRIORITY_DEFAULT;
}

/*
 * Updates the scheduler priority of one thread, moving it between run
 * queues if it is runnable and requesting preemption if it now outranks
 * the running thread on its CPU.
 */
static void
set_thread_priority(
	struct thread *thread,
	int priority)
{
	struct sched_cpu *cpu;
	struct thread *running;
	unsigned long irq;
	hal_cpu_id_t id;
	int notify;

	/* Clamp to valid scheduler priority bounds. */
	if (priority < SCHED_PRIOR_HIGH)
		priority = SCHED_PRIOR_HIGH;
	if (priority > SCHED_PRIOR_LOW)
		priority = SCHED_PRIOR_LOW;

	/* Lock the CPU currently holding the thread. */
	for (;;) {
		id = (hal_cpu_id_t)atomic_raw_load_acquire(
		    (volatile unsigned *)&thread->sched.cpu);
		if (id >= scheduler_cpu_count) {
			thread->sched.priority = priority;
			return;
		}
		cpu = sched_cpu_state(id);
		irq = spin_lock_irqsave(&cpu->lock);
		if (id == thread->sched.cpu)
			break;
		spin_unlock_irqrestore(&cpu->lock, irq);
	}

	/* Nothing to do if the priority already matches. */
	if (thread->sched.priority == priority) {
		spin_unlock_irqrestore(&cpu->lock, irq);
		return;
	}

	notify = 0;
	if (thread->state == THREAD_RUNNABLE &&
	    (thread->sched.queue_kind == SCHED_QUEUE_RUN ||
	     thread->sched.queue_kind == SCHED_QUEUE_WOKEN)) {
		/* Requeue at the new priority level. */
		queue_remove_thread(cpu, thread);
		thread->sched.priority = priority;
		running = cpu->current;
		if (running == NULL ||
		    (running->flags & THREAD_FLAG_IDLE) != 0 ||
		    priority < running->sched.priority) {
			queue_append(&cpu->woken[priority], thread,
			    SCHED_QUEUE_WOKEN);
			cpu->preempt = 1;
			notify = 1;
		} else {
			queue_append(&cpu->run[priority], thread,
			    SCHED_QUEUE_RUN);
		}
		cpu->need_resched = 1;
	} else {
		/* Running, sleeping, or new threads take the new priority directly. */
		thread->sched.priority = priority;
	}

	spin_unlock_irqrestore(&cpu->lock, irq);

	if (notify)
		notify_cpu(id);
}

/*
 * Updates the scheduler priority of every thread belonging to a process.
 */
void
sched_set_process_priority(
	struct process *process,
	int priority)
{
	struct thread *thread;
	unsigned long irq;

	if (process == NULL)
		return;

	/* Walk the process thread list; cpu->lock is a leaf under process->lock. */
	irq = spin_lock_irqsave(&process->lock);

	for (thread = process->threads; thread != NULL; thread = thread->proc_next)
		set_thread_priority(thread, priority);

	spin_unlock_irqrestore(&process->lock, irq);
}

/*
 * The lockup thread of one CPU: notes that the CPU schedules, looks at the
 * other CPUs, and sleeps one period.  It never ends.
 */
static void
lockup_thread_main(
	void *argument)
{
	struct sched_cpu *cpu;
	hal_cpu_id_t id;
	uint64_t now;
	unsigned state;

	/* The argument is the CPU the thread is bound to. */
	id = (hal_cpu_id_t)(uintptr_t)argument;
	cpu = sched_cpu_state(id);

	/* Notes, looks and sleeps for the kernel's life. */
	for (;;) {
		/* Notes that this CPU ran its thread. */
		now = sched_ticks();
		atomic_u64_store_release(&cpu->lockup_touched, now);

		/* Looks at the other CPUs unless the system sleeps. */
		state = atomic_raw_load_acquire(&lockup_state);
		if (state == SCHED_LOCKUP_RUNNING)
			lockup_check(id, now);

		/* Sleeps until the next look. */
		sched_sleep(now + lockup_period_ticks);
	}
}

/*
 * Looks at every other CPU from the lockup thread of self, and reports a
 * lockup that began or ended since the last look.
 */
static void
lockup_check(
	hal_cpu_id_t self,
	uint64_t now)
{
	struct sched_cpu *mine;
	struct sched_cpu *other;
	char headline[SCHED_LOCKUP_LINE_BYTES];
	uint64_t previous;
	uint64_t tick;
	uint64_t touched;
	uint64_t stopped_ms;
	unsigned count;
	unsigned index;
	unsigned online;
	unsigned kind;
	unsigned reported;
	unsigned expected;
	int won;

	/* Notes this look, and judges nothing when this CPU itself was stopped since the last. */
	mine = sched_cpu_state(self);
	previous = mine->lockup_checked;
	mine->lockup_checked = now;
	if (previous == 0U || now < previous)
		return;
	if (now - previous > lockup_gap_ticks)
		return;

	/* Judges every other CPU that is online. */
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	for (index = 0U; index < count; index++) {
		/* This CPU runs its thread, which is what is being judged. */
		if (index == (unsigned)self)
			continue;

		/* A CPU not yet online has nothing to judge. */
		other = &scheduler_cpus[index];
		online = atomic_raw_load_acquire(&other->online);
		if (online == 0U)
			continue;

		/* Reads when its clock interrupt came and when its thread ran. */
		tick = atomic_u64_load_acquire(&other->lockup_tick);
		touched = atomic_u64_load_acquire(&other->lockup_touched);

		/*
		 * No clock interrupt for the hard limit is a CPU with its
		 * interrupts off; interrupts that come while its thread does
		 * not run is a CPU that does not schedule.
		 */
		kind = SCHED_LOCKUP_NONE;
		stopped_ms = 0U;
		if (tick != 0U && now > tick && now - tick >= lockup_hard_ticks) {
			kind = SCHED_LOCKUP_HARD;
			stopped_ms = kern_ticks_to_ms(now - tick);
		} else if (touched != 0U && now > touched && now - touched >= lockup_soft_ticks) {
			kind = SCHED_LOCKUP_SOFT;
			stopped_ms = kern_ticks_to_ms(now - touched);
		}

		/* Says nothing when the CPU is as it was last reported. */
		reported = atomic_raw_load_acquire(&other->lockup_reported);
		if (kind == reported)
			continue;

		/* Only the CPU that records the change reports it. */
		expected = reported;
		won = atomic_raw_compare_exchange(&other->lockup_reported, &expected, kind);
		if (!won)
			continue;

		/* Tells what began or that it ended. */
		if (kind == SCHED_LOCKUP_HARD) {
			(void)kern_snprintf(headline, sizeof(headline),
					    "lockup: CPU %u has taken no clock interrupt for %llu ms: it runs with interrupts off\n",
					    index, (unsigned long long)stopped_ms);
			lockup_report(headline, now);
		} else if (kind == SCHED_LOCKUP_SOFT) {
			(void)kern_snprintf(headline, sizeof(headline),
					    "lockup: CPU %u has not scheduled for %llu ms while its clock interrupts come\n",
					    index, (unsigned long long)stopped_ms);
			lockup_report(headline, now);
		} else {
			(void)kern_snprintf(headline, sizeof(headline),
					    "lockup: CPU %u takes clock interrupts and schedules again\n",
					    index);
			(void)kern_log_write_unblocked(headline, kern_strlen(headline));
		}
	}
}

/*
 * Writes a lockup report: its headline, then one line for every CPU that
 * says what it runs and how long ago it ticked and scheduled.
 *
 * Called from a lockup thread or from a CPU waiting for a spinlock with
 * its interrupts off, so it takes no lock and writes only the log's ring,
 * without waiting for a CPU that holds it.
 */
static void
lockup_report(
	const char *headline,
	uint64_t now)
{
	char line[SCHED_LOCKUP_LINE_BYTES];
	unsigned count;
	unsigned index;
	int error;

	/* Writes the headline; a ring that a stopped CPU holds takes no more lines. */
	error = kern_log_write_unblocked(headline, kern_strlen(headline));
	if (error != 0)
		return;

	/* Writes one line for each CPU. */
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	for (index = 0U; index < count; index++) {
		lockup_describe((hal_cpu_id_t)index, now, line, sizeof(line));
		error = kern_log_write_unblocked(line, kern_strlen(line));
		if (error != 0)
			return;
	}
}

/*
 * Describes one CPU for a lockup report in line: the thread it runs, how
 * long ago its clock interrupt came and its lockup thread ran, and the
 * spinlock it waits for.
 *
 * The CPU's current thread is read without its lock.  A CPU that is stuck
 * keeps the thread, which cannot end while it runs there; on a CPU that
 * goes on, the thread may have switched away meanwhile and the line shows
 * a recent thread, read from memory that stays mapped.
 */
static void
lockup_describe(
	hal_cpu_id_t id,
	uint64_t now,
	char *line,
	size_t size)
{
	struct sched_cpu *cpu;
	struct thread *thread;
	struct process *process;
	const struct spinlock *spinning;
	const char *what;
	const char *name;
	char command[SCHED_LOCKUP_COMMAND_BYTES];
	uint64_t tick;
	uint64_t touched;
	uint64_t since;
	uint64_t tick_ms;
	uint64_t touched_ms;
	uint64_t spin_ms;
	uintptr_t pc;
	unsigned index;
	unsigned owner_valid;
	size_t used;
	int rendered;
	int tid;
	int pid;
	int owner;

	/* Reads what the CPU runs. */
	cpu = &scheduler_cpus[id];
	thread = __atomic_load_n(&cpu->current, __ATOMIC_ACQUIRE);
	tid = -1;
	pid = -1;
	what = "nothing";
	command[0] = '\0';
	if (thread != NULL) {
		tid = (int)thread->tid;
		process = thread->proc;
		if ((thread->flags & THREAD_FLAG_IDLE) != 0)
			what = "idle";
		else if (process == NULL || process == &process0)
			what = "kernel thread";
		else if (thread->accounting_kernel_depth != 0U)
			what = "in the kernel";
		else
			what = "in user mode";

		/* Copies the command within its bound, so that a torn one still ends. */
		if (process != NULL) {
			pid = (int)process->pid;
			for (index = 0U; index + 1U < sizeof(command); index++) {
				command[index] = process->command[index];
				if (command[index] == '\0')
					break;
			}
			command[sizeof(command) - 1U] = '\0';
		}
	}

	/* Turns the times into milliseconds ago, zero for a time not yet noted. */
	tick = atomic_u64_load_acquire(&cpu->lockup_tick);
	touched = atomic_u64_load_acquire(&cpu->lockup_touched);
	tick_ms = 0U;
	if (tick != 0U && now > tick)
		tick_ms = kern_ticks_to_ms(now - tick);
	touched_ms = 0U;
	if (touched != 0U && now > touched)
		touched_ms = kern_ticks_to_ms(now - touched);

	/* Writes the thread and the times. */
	rendered = kern_snprintf(line, size,
				 "lockup:   CPU %u: tid %d pid %d \"%s\" %s, tick %llu ms ago, scheduled %llu ms ago, preempt off %u",
				 (unsigned)id, tid, pid, command, what,
				 (unsigned long long)tick_ms, (unsigned long long)touched_ms,
				 cpu->preempt_count);
	used = 0U;
	if (rendered > 0)
		used = (size_t)rendered;
	if (used > size - 1U)
		used = size - 1U;

	/* Adds the spinlock the CPU waits for, and the CPU that holds it. */
	spinning = __atomic_load_n(&cpu->lockup_spinning, __ATOMIC_ACQUIRE);
	if (spinning != NULL && used < size - 1U) {
		since = atomic_u64_load_acquire(&cpu->lockup_spin_since);
		spin_ms = 0U;
		if (now > since)
			spin_ms = kern_ticks_to_ms(now - since);
		owner = -1;
		owner_valid = atomic_raw_load_acquire(&spinning->owner_valid);
		if (owner_valid != 0U)
			owner = (int)spinning->owner_cpu;
		name = spinning->name;
		if (name == NULL)
			name = "?";
		rendered = kern_snprintf(line + used, size - used,
					 ", waiting %llu ms for spinlock \"%s\" held by CPU %d",
					 (unsigned long long)spin_ms, name, owner);
		if (rendered > 0)
			used += (size_t)rendered;
		if (used > size - 1U)
			used = size - 1U;
	}

	/* Adds where the last clock interrupt found the CPU, where the HAL tells it. */
	pc = cpu->lockup_pc;
	if (pc != 0U && used < size - 1U) {
		rendered = kern_snprintf(line + used, size - used, ", pc 0x%llx",
					 (unsigned long long)pc);
		if (rendered > 0)
			used += (size_t)rendered;
		if (used > size - 1U)
			used = size - 1U;
	}

	/* Ends the line, giving up its last character when it is full. */
	if (used > size - 2U)
		used = size - 2U;
	line[used] = '\n';
	line[used + 1U] = '\0';
}

/*
 * Counts every CPU as having ticked and scheduled at now, when the
 * detector starts and when the system wakes.
 */
static void
lockup_reset(
	uint64_t now)
{
	struct sched_cpu *cpu;
	unsigned count;
	unsigned index;

	/* Moves each CPU's times to now. */
	count = atomic_raw_load_acquire(&scheduler_cpu_count);
	for (index = 0U; index < count; index++) {
		cpu = &scheduler_cpus[index];
		atomic_u64_store_release(&cpu->lockup_tick, now);
		atomic_u64_store_release(&cpu->lockup_touched, now);
	}
}
