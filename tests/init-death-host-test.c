/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs what the kernel does when init ends, on the host.
 *
 * The kernel source src/kern/init.c is included into this file, so
 * kern_init_ended() runs as it is built.  What it calls (the process table,
 * the signals, the clock, the sleep, the thermal guard, the console, the log,
 * the power-off, the halt and the fatal error) is replaced here by a pretend
 * world.  The power-off, the halt and the fatal error do not return, so they
 * jump back to the test; the sleep does the same once the scenario's last
 * tick has come, which ends a wait that would never end.  Nothing on the host
 * is signalled or stopped.
 *
 * The volumes are written by a thread of their own.  Here it is a host
 * thread made by the stub that starts a kernel thread, and only one of the
 * two runs at any time: a stub that would block notes when its caller wakes
 * and passes the turn to whichever of the two wakes first, moving the clock
 * to that time.  Both asleep for good is a failure.  The waiting thread is
 * the program's first, so only it ends a case.
 *
 * The end of init cannot be undone, so one run of the program is one
 * scenario: it is named by the argument, and a run without an argument lists
 * the names.  A system sleep is played by the answer of
 * system_sleep_active(), which is true until a tick of the scenario.  Build and run from the top of the tree with
 * tests/init-death-host-test.sh.
 *
 * One tick of the pretend clock is one millisecond.
 */

#ifndef INIT_C
#define INIT_C "../src/kern/init.c"
#endif

#include INIT_C

#include "kern/lock.h"
#include "kern/shutdown-limit.h"
#include "kern/system-device.h"
#include "kern/waitq.h"
#include <uapi/errno.h>

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_mutex_init(void *, const void *);
int pthread_mutex_lock(void *);
int pthread_mutex_unlock(void *);
int pthread_cond_init(void *, const void *);
int pthread_cond_broadcast(void *);
int pthread_cond_wait(void *, void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (case %s)\n", __FILE__,	\
			    __LINE__, #condition, case_name);		\
			exit(1);					\
		}							\
	} while (0)

/* The processes of the pretend table: process0, init and four others. */
#define SLOTS		6
#define SLOT_INIT	1

/* How far a scenario may go after the end of init before it counts as stuck. */
#define LIMIT_MS	1000000U

#define EVENT_MAX	512
#define TEXT_MAX	256

/* The two threads: the one that ends init and the one that writes. */
#define SIDE_WAITER	0
#define SIDE_WRITER	1

/* A sleep, a write or a return of the console that never ends. */
#define FOREVER		UINT64_MAX

/* The tick init has lived to in the cases of the volumes. */
#define ENDED_AT	100000U

#define WRITE_SCRIPT_MAX	4

/* What the run of kern_init_ended() ended in. */
enum ending {
	ENDING_NONE,
	ENDING_FATAL,
	ENDING_POWEROFF,
	ENDING_HALT,
	ENDING_IDLE
};

/* The calls that are recorded, in the order they are made. */
enum event_kind {
	EVENT_CLAIM,
	EVENT_SIGNAL,
	EVENT_CLOSE,
	EVENT_REVEAL,
	EVENT_LOG,
	EVENT_POWEROFF,
	EVENT_HALT,
	EVENT_FATAL,
	EVENT_WAKE,
	EVENT_WRITE,
	EVENT_RETRY,
	EVENT_RETURN
};

/* One recorded call with the time it was made at. */
struct event {
	enum event_kind kind;
	uint64_t at;
	int pid;
	int signo;
	/* What a write was told about being the last one. */
	int last;
	char text[TEXT_MAX];
};

/* How long one write takes and what it answers. */
struct write_step {
	uint64_t takes;
	int error;
};

/* The kernel's own process, which init.c compares with. */
struct process process0;

/* The other pretend processes: init in the first, then four. */
static struct process processes[SLOTS - 1];

/* The table the walk goes through; whether each entry is in it yet. */
static struct process *table[SLOTS];
static int present[SLOTS];

/* When a process joins the table, and when one ends on its own (0 for never). */
static uint64_t appear_at[SLOTS];
static uint64_t vanish_at[SLOTS];

/* The signal that ends a process (0 for none) and how many of them it takes. */
static int dies_on[SLOTS];
static int hits_needed[SLOTS];
static int hits[SLOTS];

/* The references the walk holds. */
static int references;

/* init's one thread, which thread_current() reports. */
static struct thread init_thread;

/* The clock. */
static uint64_t now;

/* How long the spawn of init takes, and what it answers. */
static uint64_t spawn_ms;
static int spawn_error;

/* A system sleep is under way before this tick, and how often it was asked. */
static uint64_t sleep_until;
static unsigned sleep_checks;

/* The sleeps return after one tick when this is set. */
static int early_wake;

/* init's other threads end at this tick; that many there are until then. */
static uint64_t threads_end_at;
static unsigned threads_left;
static unsigned kill_calls;

/* What the thermal guard's claim and emergency and the power-off answer. */
static int claim_result;
static uint64_t hot_at;
static int hot;
static int poweroff_error;

/* The tick the scenario gives up at, and the sleeps made so far. */
static uint64_t stop_at;
static unsigned sleeps;
static uint64_t last_sleep_ms;

/* The record of the calls. */
static struct event events[EVENT_MAX];
static unsigned event_count;

/*
 * The turn between the two threads: which one runs, when each one wakes and
 * on which queue it sleeps.  The mutex and condition only carry the turn;
 * their storage is all zero and larger than the host's objects.
 */
static __thread int side;
static int turn;
static uint64_t wake_at[2];
static struct wait_queue *blocked_on[2];
static unsigned long long turn_mutex[16];
static unsigned long long turn_condition[16];

/* The writing thread: its entry, whether it was started, and its host thread. */
static struct thread writer_thread;
static void (*writer_entry)(void *);
static void *writer_argument;
static int writer_started;
static unsigned long writer_host;

/* Whether the spinlock is held; only one thread runs, so one flag will do. */
static int lock_held;

/* What making the writing thread answers. */
static int create_error;

/* What each write answers: the script first, then the default. */
static struct write_step write_script[WRITE_SCRIPT_MAX];
static unsigned write_script_count;
static int write_default_error;
static unsigned write_calls;

/* What giving the console back does: hang, answer busy so often, then this. */
static int text_hangs;
static unsigned text_busy;
static int text_error;

/* Where the calls that do not return jump back to, and why they did. */
static void *stop_jump[5];
static enum ending ending;

static const char *case_name = "";

/* The names of the scenarios and their functions. */
struct scenario {
	const char *name;
	void (*run)(void);
};

static void world_init(void);
static void pass_turn(int next);
static void block(uint64_t at);
static void stop_check(void);
static void *writer_host_main(void *unused);
static int index_of_last(enum event_kind kind);
static uint64_t time_of_event(enum event_kind kind, unsigned number);
static void end_with_volumes(void);
static void check_written_at(uint64_t at);
static void others_die_on(int signo);
static void start_and_end(uint64_t start, uint64_t lived);
static struct event *record(enum event_kind kind, const char *text);
static unsigned count_of(enum event_kind kind);
static unsigned count_of_signal(int signo);
static unsigned count_of_signal_to(int pid);
static int index_of(enum event_kind kind);
static int index_of_signal(int signo);
static int index_of_log(const char *part);
static uint64_t time_of_signal(int signo);
static void check_fatal_with(const char *reason);
static void scenario_sleep_none(void);
static void scenario_sleep_ends(void);
static void scenario_sleep_stuck(void);
static void scenario_sleep_early_wake(void);
static void scenario_start_error(void);
static void scenario_reason_exit_0(void);
static void scenario_reason_exit_3(void);
static void scenario_reason_signal_9(void);
static void scenario_reason_signal_11(void);
static void scenario_reason_no_fault(void);
static void scenario_reason_faults(void);
static void scenario_late(void);
static void scenario_early(void);
static void scenario_start_late_clock(void);
static void scenario_start_before_spawn(void);
static void scenario_all_end_at_once(void);
static void scenario_one_ends_slowly(void);
static void scenario_one_needs_kill(void);
static void scenario_kill_again(void);
static void scenario_late_child(void);
static void scenario_stuck(void);
static void scenario_threads_stay(void);
static void scenario_zombies(void);
static void scenario_init_threads(void);
static void scenario_early_wake(void);
static void scenario_write_once(void);
static void scenario_write_retries(void);
static void scenario_write_gives_up(void);
static void scenario_write_slow_failure(void);
static void scenario_write_never_returns(void);
static void scenario_no_writer(void);
static void scenario_text_hangs(void);
static void scenario_text_busy(void);
static void scenario_text_always_busy(void);
static void scenario_text_error(void);
static void scenario_write_early_wake(void);
#if CONFIG_KERN_THERMAL
static void scenario_thermal_claimed(void);
static void scenario_hot_before(void);
static void scenario_hot_before_fails(void);
static void scenario_hot_idle(void);
static void scenario_hot_idle_fails(void);
#endif

/* Every scenario, by name. */
static const struct scenario scenarios[] = {
	{"sleep-none", scenario_sleep_none},
	{"sleep-ends", scenario_sleep_ends},
	{"sleep-stuck", scenario_sleep_stuck},
	{"sleep-early-wake", scenario_sleep_early_wake},
	{"start-error", scenario_start_error},
	{"reason-exit-0", scenario_reason_exit_0},
	{"reason-exit-3", scenario_reason_exit_3},
	{"reason-signal-9", scenario_reason_signal_9},
	{"reason-signal-11", scenario_reason_signal_11},
	{"reason-no-fault", scenario_reason_no_fault},
	{"reason-faults", scenario_reason_faults},
	{"late", scenario_late},
	{"early", scenario_early},
	{"start-late-clock", scenario_start_late_clock},
	{"start-before-spawn", scenario_start_before_spawn},
	{"all-end-at-once", scenario_all_end_at_once},
	{"one-ends-slowly", scenario_one_ends_slowly},
	{"one-needs-kill", scenario_one_needs_kill},
	{"kill-again", scenario_kill_again},
	{"late-child", scenario_late_child},
	{"stuck", scenario_stuck},
	{"threads-stay", scenario_threads_stay},
	{"zombies", scenario_zombies},
	{"init-threads", scenario_init_threads},
	{"early-wake", scenario_early_wake},
	{"write-once", scenario_write_once},
	{"write-retries", scenario_write_retries},
	{"write-gives-up", scenario_write_gives_up},
	{"write-slow-failure", scenario_write_slow_failure},
	{"write-never-returns", scenario_write_never_returns},
	{"no-writer", scenario_no_writer},
	{"text-hangs", scenario_text_hangs},
	{"text-busy", scenario_text_busy},
	{"text-always-busy", scenario_text_always_busy},
	{"text-error", scenario_text_error},
	{"write-early-wake", scenario_write_early_wake},
#if CONFIG_KERN_THERMAL
	{"thermal-claimed", scenario_thermal_claimed},
	{"hot-before", scenario_hot_before},
	{"hot-before-fails", scenario_hot_before_fails},
	{"hot-idle", scenario_hot_idle},
	{"hot-idle-fails", scenario_hot_idle_fails},
#endif
};

/* Runs the scenario the argument names, or lists the names. */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	/* Runs the one that was asked for, and lists them all without a name. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
			continue;
		}

		if (kern_strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		case_name = scenarios[index].name;
		world_init();
		scenarios[index].run();
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* Finds the calling thread through the stub rather than the task. */
struct thread *
thread_current(
	void)
{
	return &init_thread;
}

/* The spawn of init takes the time and gives the answer the case asks. */
int
process_spawn_init(
	const char *path,
	struct process **result)
{
	(void)path;
	CHECK(result == NULL);
	now += spawn_ms;
	return spawn_error;
}

/* The next process of the table above a number, with a reference. */
struct process *
process_find_next_ref(
	pid_t after)
{
	struct process *best;
	unsigned slot;

	CHECK(!lock_held);

	/* Looks for the smallest number above the one given. */
	best = NULL;
	for (slot = 0; slot < SLOTS; slot++) {
		if (!present[slot] || table[slot]->pid <= after)
			continue;
		if (best == NULL || table[slot]->pid < best->pid)
			best = table[slot];
	}

	if (best != NULL)
		references++;

	return best;
}

/* Gives one reference back. */
void
process_release(
	struct process *process)
{
	CHECK(process != NULL);
	CHECK(references > 0);
	references--;
}

/* Records a signal and ends the process it is meant for, when it is the one. */
int
signal_send_process(
	struct process *process,
	int signo)
{
	struct event *event;
	unsigned slot;

	/* A signal is sent while the walk holds the process. */
	CHECK(references > 0);
	CHECK(!lock_held);

	event = record(EVENT_SIGNAL, "");
	event->pid = (int)process->pid;
	event->signo = signo;

	/* Ends the process once enough of the signal arrived. */
	for (slot = 0; slot < SLOTS; slot++) {
		if (table[slot] != process || dies_on[slot] != signo)
			continue;
		hits[slot]++;
		if (hits[slot] >= hits_needed[slot])
			process->state = PROCESS_ZOMBIE;
	}

	return 0;
}

/* The creation of processes is closed. */
void
process_creation_close(
	void)
{
	(void)record(EVENT_CLOSE, "");
}

/* init's other threads, which the case makes end at a tick. */
unsigned
process_exit_kill_threads(
	void)
{
	kill_calls++;
	if (now >= threads_end_at)
		return 0U;

	return threads_left;
}

/* A system sleep is under way until the scenario's tick. */
bool
system_sleep_active(
	void)
{
	bool ended;

	CHECK(side == SIDE_WAITER);
	CHECK(!lock_held);

	/* init marks its end before it looks for a sleep. */
	ended = kern_init_has_ended();
	CHECK(ended);
	sleep_checks++;

	return now < sleep_until;
}

/* The tick. */
uint64_t
sched_ticks(
	void)
{
	return now;
}

/* Moves the clock, plays the script, and gives up at the scenario's end. */
void
sched_sleep(
	uint64_t deadline)
{
	unsigned slot;

	/* A sleep holds nothing and lies ahead. */
	CHECK(references == 0);
	CHECK(!lock_held);
	CHECK(deadline > now);

	/* The waiter's sleeps are counted; the writer's are not looked at. */
	if (side == SIDE_WAITER) {
		sleeps++;
		last_sleep_ms = deadline - now;
	}

	if (early_wake)
		block(now + 1U);
	else
		block(deadline);

	/* Processes come and go as the script says. */
	for (slot = 0; slot < SLOTS; slot++) {
		if (appear_at[slot] != 0U && now >= appear_at[slot])
			present[slot] = 1;
		if (vanish_at[slot] != 0U && now >= vanish_at[slot])
			table[slot]->state = PROCESS_ZOMBIE;
	}

	stop_check();
}

/* Only the device rank is used here. */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)name;
	CHECK(rank == LOCK_RANK_DEVICE);
}

/* Takes the lock, which nothing else holds. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	CHECK(!lock_held);
	lock_held = 1;
	return 1UL;
}

/* Gives the lock back. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	CHECK(lock_held);
	CHECK(enabled == 1UL);
	lock_held = 0;
}

/* A queue nothing has woken yet. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	queue->head = NULL;
	queue->tail = NULL;
	queue->sequence = 0U;
	queue->name = name;
}

/* The sequence is read under the condition lock. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	CHECK(lock_held);
	return queue->sequence;
}

/* Sleeps with the lock given up, and takes it again. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	uint64_t at;

	(void)condition_lock;
	CHECK(lock_held);
	CHECK(flags == 0U);
	CHECK(observed == queue->sequence);
	CHECK(deadline == 0U || deadline > now);

	/* No deadline means the wake, or nothing, ends it. */
	at = deadline;
	if (deadline == 0U)
		at = FOREVER;
	if (early_wake)
		at = now + 1U;

	lock_held = 0;
	blocked_on[side] = queue;
	block(at);
	blocked_on[side] = NULL;
	lock_held = 1;

	stop_check();
	return 0;
}

/* Wakes whoever sleeps on the queue, now. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	int other;

	CHECK(lock_held);
	(void)record(EVENT_WAKE, "");
	queue->sequence++;
	for (other = 0; other < 2; other++) {
		if (blocked_on[other] == queue && wake_at[other] > now)
			wake_at[other] = now;
	}
}

/* Keeps the entry of the writing thread, or fails as the case says. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	CHECK(priority == SCHED_PRIORITY_DEFAULT);
	if (create_error != 0)
		return create_error;

	writer_entry = entry;
	writer_argument = argument;
	*result = &writer_thread;
	return 0;
}

/* Starts the writing thread; it runs when the waiter next blocks. */
void
kern_thread_start_detached(
	struct thread *thread)
{
	CHECK(thread == &writer_thread);
	CHECK(!writer_started);
	(void)pthread_mutex_init(turn_mutex, NULL);
	(void)pthread_cond_init(turn_condition, NULL);
	wake_at[SIDE_WRITER] = now;
	writer_started = 1;
	CHECK(pthread_create(&writer_host, NULL, writer_host_main, NULL) == 0);
}

/* One write of the volumes, with its time and answer from the script. */
int
system_shutdown_volumes(
	int last)
{
	struct event *event;
	uint64_t takes;
	int error;

	CHECK(side == SIDE_WRITER);
	CHECK(!lock_held);

	event = record(EVENT_WRITE, "");
	event->last = last;

	takes = 0U;
	error = write_default_error;
	if (write_calls < write_script_count) {
		takes = write_script[write_calls].takes;
		error = write_script[write_calls].error;
	}
	write_calls++;

	/* A write that never returns leaves its thread asleep for good. */
	if (takes == FOREVER)
		block(FOREVER);
	else if (takes != 0U)
		block(now + takes);

	return error;
}

/* The screen is told that the writing is tried again. */
void
shutdown_limit_retry(
	void)
{
	CHECK(side == SIDE_WRITER);
	CHECK(!lock_held);
	(void)record(EVENT_RETRY, "");
}

/* Giving the console back, as the case says. */
int
kern_text_return(
	void)
{
	CHECK(side == SIDE_WRITER);
	CHECK(!lock_held);
	(void)record(EVENT_RETURN, "");

	if (text_hangs)
		block(FOREVER);

	if (text_busy != 0U) {
		text_busy--;
		return EBUSY;
	}

	return text_error;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

/* The log keeps every line as it was written out. */
void
kern_logf(
	const char *format,
	...)
{
	char text[TEXT_MAX];
	va_list arguments;

	va_start(arguments, format);
	(void)kern_vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	CHECK(!lock_held);
	(void)record(EVENT_LOG, text);
}

/* The console is shown again. */
void
kern_text_reveal(
	void)
{
	CHECK(!lock_held);
	(void)record(EVENT_REVEAL, "");
}

/* The fatal error: back to the test. */
void
kern_fatal(
	const char *file,
	int line,
	const char *message)
{
	(void)file;
	(void)line;
	(void)record(EVENT_FATAL, message);
	ending = ENDING_FATAL;
	__builtin_longjmp(stop_jump, 1);
}

#if CONFIG_KERN_THERMAL
/* The guard gives or keeps the way of stopping the machine. */
int
kern_thermal_shutdown_claim(
	void)
{
	(void)record(EVENT_CLAIM, "");
	return claim_result;
}

/* The emergency is on from a tick. */
bool
kern_thermal_emergency_active(
	void)
{
	if (!hot)
		return false;
	if (now < hot_at)
		return false;

	return true;
}
#endif

/* A power-off that works cuts the power; one that does not returns. */
int
kern_platform_poweroff(
	void)
{
	(void)record(EVENT_POWEROFF, "");
	if (poweroff_error != 0)
		return poweroff_error;

	ending = ENDING_POWEROFF;
	__builtin_longjmp(stop_jump, 1);
}

/* The platform halts: back to the test. */
void
kern_platform_halt(
	void)
{
	(void)record(EVENT_HALT, "");
	ending = ENDING_HALT;
	__builtin_longjmp(stop_jump, 1);
}

/* Sets up the table: process0, init with its command, and four others. */
static void
world_init(
	void)
{
	static const pid_t pids[SLOTS] = {0, 1, 2, 3, 5, 7};
	unsigned slot;

	table[0] = &process0;
	for (slot = SLOT_INIT; slot < SLOTS; slot++)
		table[slot] = &processes[slot - 1];

	for (slot = 0; slot < SLOTS; slot++) {
		table[slot]->pid = pids[slot];
		table[slot]->state = PROCESS_RUNNING;
		present[slot] = 1;
		dies_on[slot] = 0;
		hits_needed[slot] = 1;
		hits[slot] = 0;
		appear_at[slot] = 0U;
		vanish_at[slot] = 0U;
	}

	table[SLOT_INIT]->state = PROCESS_EXITING;
	(void)kern_snprintf(table[SLOT_INIT]->command, sizeof(table[SLOT_INIT]->command), "init");
	(void)kern_snprintf(table[5]->command, sizeof(table[5]->command), "stuck");
	init_thread.proc = table[SLOT_INIT];

	now = 0U;
	early_wake = 0;
	sleep_until = 0U;
	sleep_checks = 0U;
	threads_end_at = 0U;
	threads_left = 0U;
	claim_result = 0;
	hot = 0;
	hot_at = 0U;
	poweroff_error = 0;
	spawn_ms = 0U;
	spawn_error = 0;
	event_count = 0U;
	side = SIDE_WAITER;
	turn = SIDE_WAITER;
	writer_started = 0;
	lock_held = 0;
	create_error = 0;
	write_script_count = 0U;
	write_default_error = 0;
	write_calls = 0U;
	text_hangs = 0;
	text_busy = 0U;
	text_error = 0;
}

/* Lets the other thread run and waits for the turn to come back. */
static void
pass_turn(
	int next)
{
	(void)pthread_mutex_lock(turn_mutex);
	turn = next;
	(void)pthread_cond_broadcast(turn_condition);
	while (turn != side)
		(void)pthread_cond_wait(turn_condition, turn_mutex);
	(void)pthread_mutex_unlock(turn_mutex);
}

/*
 * The running thread sleeps until a tick.  Whichever of the two wakes first
 * runs next (the waiter on a tie), and the clock moves to its wake.
 */
static void
block(
	uint64_t at)
{
	int next;

	wake_at[side] = at;
	next = SIDE_WAITER;
	if (writer_started && wake_at[SIDE_WRITER] < wake_at[SIDE_WAITER])
		next = SIDE_WRITER;

	/* Both asleep for good is a wait that never ends. */
	CHECK(wake_at[next] != FOREVER);

	if (wake_at[next] > now)
		now = wake_at[next];
	if (next != side)
		pass_turn(next);
}

/* A wait of the waiter that went on past the end is not going to end. */
static void
stop_check(
	void)
{
	if (side != SIDE_WAITER)
		return;
	if (now < stop_at)
		return;

	ending = ENDING_IDLE;
	__builtin_longjmp(stop_jump, 1);
}

/* The host thread of the writing thread, which never returns. */
static void *
writer_host_main(
	void *unused)
{
	(void)unused;
	side = SIDE_WRITER;

	/* Waits for its first turn. */
	(void)pthread_mutex_lock(turn_mutex);
	while (turn != side)
		(void)pthread_cond_wait(turn_condition, turn_mutex);
	(void)pthread_mutex_unlock(turn_mutex);

	writer_entry(writer_argument);
	CHECK(0);
	return NULL;
}

/* Every other process ends on the first of a signal. */
static void
others_die_on(
	int signo)
{
	unsigned slot;

	for (slot = 2; slot < SLOTS; slot++)
		dies_on[slot] = signo;
}

/*
 * Starts init at one tick and ends it after it lived so long, then returns
 * once one of the calls that do not return was made.
 */
static void
start_and_end(
	uint64_t start,
	uint64_t lived)
{
	int error;

	now = start;
	error = kern_init_start("/sbin/init");
	CHECK(error == 0);

	now = start + lived;
	stop_at = now + LIMIT_MS;
	if (__builtin_setjmp(stop_jump) == 0)
		kern_init_ended();
	CHECK(ending != ENDING_NONE);
	CHECK(references == 0);
}

/* Appends one call to the record. */
static struct event *
record(
	enum event_kind kind,
	const char *text)
{
	struct event *event;

	CHECK(event_count < EVENT_MAX);
	event = &events[event_count++];
	event->kind = kind;
	event->at = now;
	event->pid = -1;
	event->signo = 0;
	event->last = 0;
	(void)kern_snprintf(event->text, sizeof(event->text), "%s", text);
	return event;
}

/* Counts the calls of a kind. */
static unsigned
count_of(
	enum event_kind kind)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == kind)
			count++;
	}

	return count;
}

/* Counts the signals of one number. */
static unsigned
count_of_signal(
	int signo)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == EVENT_SIGNAL && events[index].signo == signo)
			count++;
	}

	return count;
}

/* Counts the signals sent to one process. */
static unsigned
count_of_signal_to(
	int pid)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == EVENT_SIGNAL && events[index].pid == pid)
			count++;
	}

	return count;
}

/* The place of the first call of a kind, or -1. */
static int
index_of(
	enum event_kind kind)
{
	unsigned index;

	for (index = 0; index < event_count; index++) {
		if (events[index].kind == kind)
			return (int)index;
	}

	return -1;
}

/* The place of the last call of a kind, or -1. */
static int
index_of_last(
	enum event_kind kind)
{
	int index;

	for (index = (int)event_count - 1; index >= 0; index--) {
		if (events[index].kind == kind)
			return index;
	}

	return -1;
}

/* When the call of a kind with a number, from 0, was made. */
static uint64_t
time_of_event(
	enum event_kind kind,
	unsigned number)
{
	unsigned index;
	unsigned seen;

	seen = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind != kind)
			continue;
		if (seen == number)
			return events[index].at;
		seen++;
	}

	CHECK(0);
	return 0U;
}

/* Every other process ends at SIGTERM, and init ends at ENDED_AT. */
static void
end_with_volumes(
	void)
{
	others_die_on(SIGTERM);
	start_and_end(0U, ENDED_AT);
}

/* The machine restarted at a tick, after the volumes were asked for once. */
static void
check_written_at(
	uint64_t at)
{
	CHECK(ending == ENDING_FATAL);
	CHECK(events[index_of(EVENT_FATAL)].at == at);
	CHECK(count_of(EVENT_REVEAL) == 2U);
}

/* The place of the first signal of a number, or -1. */
static int
index_of_signal(
	int signo)
{
	unsigned index;

	for (index = 0; index < event_count; index++) {
		if (events[index].kind == EVENT_SIGNAL && events[index].signo == signo)
			return (int)index;
	}

	return -1;
}

/* The place of the first log line holding the text, or -1. */
static int
index_of_log(
	const char *part)
{
	unsigned index;

	for (index = 0; index < event_count; index++) {
		if (events[index].kind == EVENT_LOG && kern_strstr(events[index].text, part) != NULL)
			return (int)index;
	}

	return -1;
}

/* When the first signal of a number was sent. */
static uint64_t
time_of_signal(
	int signo)
{
	int index;

	index = index_of_signal(signo);
	CHECK(index >= 0);
	return events[index].at;
}

/*
 * The run ended in the fatal error with this reason: the console showed the
 * reason, the volumes were written, and the console showed again.
 */
static void
check_fatal_with(
	const char *reason)
{
	char line[TEXT_MAX];
	int index;
	int reveal;
	int write;

	CHECK(ending == ENDING_FATAL);
	CHECK(count_of(EVENT_FATAL) == 1U);
	CHECK(count_of(EVENT_REVEAL) == 2U);
	CHECK(count_of(EVENT_WRITE) == 1U);
	CHECK(count_of(EVENT_POWEROFF) == 0U);
	CHECK(count_of(EVENT_HALT) == 0U);

	/* The reason and the warning are on the screen before the write. */
	reveal = index_of(EVENT_REVEAL);
	write = index_of(EVENT_WRITE);
	(void)kern_snprintf(line, sizeof(line), "%s\n", reason);
	CHECK(events[reveal + 1].kind == EVENT_LOG);
	CHECK(kern_strcmp(events[reveal + 1].text, line) == 0);
	CHECK(index_of_log("init ended; writing the volumes out. Do not turn the power off.\n") == reveal + 2);
	CHECK(write > reveal + 2);

	/* The console is shown again after it was asked back. */
	CHECK(index_of(EVENT_RETURN) > write);
	CHECK(index_of_last(EVENT_REVEAL) > index_of(EVENT_RETURN));

	index = index_of(EVENT_FATAL);
	CHECK(index_of_last(EVENT_REVEAL) < index);
	CHECK(kern_strcmp(events[index].text, reason) == 0);
}

/* With no sleep under way nothing is waited for. */
static void
scenario_sleep_none(
	void)
{
	bool ended;

	others_die_on(SIGTERM);
	ended = kern_init_has_ended();
	CHECK(!ended);
	start_and_end(0U, 100000U);
	ended = kern_init_has_ended();
	CHECK(ended);
	CHECK(sleep_checks == 1U);
	CHECK(sleeps == 0U);
	CHECK(time_of_signal(SIGTERM) == 100000U);
	CHECK(index_of_log("system sleep") < 0);
}

/* A sleep that ends after 3 s is waited for, and the end goes on at once. */
static void
scenario_sleep_ends(
	void)
{
	others_die_on(SIGTERM);
	sleep_until = 103000U;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(sleeps == 30U);
	CHECK(last_sleep_ms == 100U);
	CHECK(time_of_signal(SIGTERM) == 103000U);
	CHECK(events[index_of(EVENT_FATAL)].at == 103000U);
	CHECK(index_of_log("system sleep") < 0);
}

/* A sleep that does not end is left after 100 looks, and said so once. */
static void
scenario_sleep_stuck(
	void)
{
	unsigned index;
	unsigned said;
	int line;

	others_die_on(SIGTERM);
	sleep_until = FOREVER;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(sleeps == 100U);
	CHECK(time_of_signal(SIGTERM) == 110000U);
	line = index_of_log("init: the system sleep did not end; going on\n");
	CHECK(line >= 0);
	CHECK(line < index_of_signal(SIGTERM));
	said = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind == EVENT_LOG && kern_strstr(events[index].text, "system sleep") != NULL)
			said++;
	}
	CHECK(said == 1U);
}

/* A wake that comes early does not shorten the wait for a system sleep. */
static void
scenario_sleep_early_wake(
	void)
{
	others_die_on(SIGTERM);
	sleep_until = FOREVER;
	early_wake = 1;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(sleep_checks == 100U);
	CHECK(time_of_signal(SIGTERM) == 110000U);
}

/* A spawn that fails is reported. */
static void
scenario_start_error(
	void)
{
	int error;

	spawn_error = ENOENT;
	error = kern_init_start("/sbin/init");
	CHECK(error == ENOENT);
	CHECK(event_count == 0U);
}

/* An exit with status 0. */
static void
scenario_reason_exit_0(
	void)
{
	others_die_on(SIGTERM);
	table[SLOT_INIT]->exit_status = 0;
	start_and_end(0U, 120000U);
	check_fatal_with("init (process 1, init) ended after 120 s: exit status 0");
}

/* An exit with status 3; the seconds are whole ones that passed. */
static void
scenario_reason_exit_3(
	void)
{
	others_die_on(SIGTERM);
	table[SLOT_INIT]->exit_status = 3 << 8;
	start_and_end(0U, 61999U);
	check_fatal_with("init (process 1, init) ended after 61 s: exit status 3");
}

/* A signal that is no fault has no address, whatever fault came before. */
static void
scenario_reason_signal_9(
	void)
{
	others_die_on(SIGTERM);
	table[SLOT_INIT]->exit_status = SIGKILL;
	init_thread.fault_vector = 14U;
	init_thread.fault_eip = 0x401000U;
	init_thread.fault_address = 0x10U;
	start_and_end(0U, 3600000U);
	check_fatal_with("init (process 1, init) ended after 3600 s: signal 9");
}

/* A fault with its addresses, and a command of the longest length. */
static void
scenario_reason_signal_11(
	void)
{
	char name[64];
	char expected[TEXT_MAX];
	int index;

	others_die_on(SIGTERM);
	for (index = 0; index < 63; index++)
		name[index] = 'a';
	name[63] = '\0';
	(void)kern_snprintf(table[SLOT_INIT]->command, sizeof(table[SLOT_INIT]->command), "%s", name);
	table[SLOT_INIT]->exit_status = SIGSEGV;
	init_thread.fault_vector = 14U;
	init_thread.fault_eip = 0x401000U;
	init_thread.fault_address = 0x10U;
	start_and_end(0U, 120000U);

	(void)kern_snprintf(expected, sizeof(expected), "init (process 1, %s) ended after 120 s: signal 11, last fault at 0x0000000000401000, address 0x0000000000000010", name);
	check_fatal_with(expected);
}

/* A fault signal with no recorded fault has no address. */
static void
scenario_reason_no_fault(
	void)
{
	others_die_on(SIGTERM);
	table[SLOT_INIT]->exit_status = SIGSEGV;
	start_and_end(0U, 120000U);
	check_fatal_with("init (process 1, init) ended after 120 s: signal 11");
}

/* Each of the other fault signals gives the addresses. */
static void
scenario_reason_faults(
	void)
{
	static const int signals[] = {SIGILL, SIGTRAP, SIGFPE, SIGBUS};
	static const char *const expected[] = {
		"init (process 1, init) ended after 5 s: signal 4, last fault at 0x0000000000000002, address 0x0000000000000003",
		"init (process 1, init) ended after 5 s: signal 5, last fault at 0x0000000000000002, address 0x0000000000000003",
		"init (process 1, init) ended after 5 s: signal 8, last fault at 0x0000000000000002, address 0x0000000000000003",
		"init (process 1, init) ended after 5 s: signal 10, last fault at 0x0000000000000002, address 0x0000000000000003"
	};
	unsigned index;

	init_thread.fault_vector = 1U;
	init_thread.fault_eip = 2U;
	init_thread.fault_address = 3U;
	for (index = 0; index < 4U; index++) {
		table[SLOT_INIT]->exit_status = signals[index];
		init_reason_build(5000U);
		CHECK(kern_strcmp(init_end_reason, expected[index]) == 0);
	}
}

/* At a minute to the tick the machine goes on to the fatal error. */
static void
scenario_late(
	void)
{
	others_die_on(SIGTERM);
	start_and_end(0U, 60000U);
	check_fatal_with("init (process 1, init) ended after 60 s: exit status 0");
	CHECK(index_of_log("ended after 60 s") < index_of_signal(SIGTERM));
}

/* A tick before a minute the machine stays up and idle. */
static void
scenario_early(
	void)
{
	int reason;
	int soon;
	int off;
	int reveal;

	others_die_on(SIGTERM);
	start_and_end(0U, 59999U);
	CHECK(ending == ENDING_IDLE);
	CHECK(count_of(EVENT_FATAL) == 0U);
	CHECK(count_of(EVENT_POWEROFF) == 0U);
	CHECK(count_of(EVENT_HALT) == 0U);
	CHECK(count_of(EVENT_REVEAL) == 2U);
	CHECK(count_of_signal(SIGTERM) == 4U);
	CHECK(count_of(EVENT_CLOSE) == 1U);
	CHECK(count_of(EVENT_WRITE) == 1U);
	CHECK(index_of(EVENT_WRITE) < index_of_log("init ended too soon"));

	reveal = index_of_last(EVENT_REVEAL);
	soon = index_of_log("init ended too soon after it started; the machine is not restarted.\n");
	off = index_of_log("Turn the power off, or start with another init= program.\n");
	CHECK(soon > reveal);
	CHECK(off == soon + 1);
	reason = soon - 1;
	CHECK(events[reason].kind == EVENT_LOG);
	CHECK(kern_strcmp(events[reason].text, "init (process 1, init) ended after 59 s: exit status 0\n") == 0);
	CHECK(last_sleep_ms == 1000U);
	CHECK(sleeps > 100U);
}

/* The minute counts from the start of init, not from the start of the machine. */
static void
scenario_start_late_clock(
	void)
{
	others_die_on(SIGTERM);
	start_and_end(1000000U, 30000U);
	CHECK(ending == ENDING_IDLE);
	CHECK(count_of(EVENT_FATAL) == 0U);
	CHECK(index_of_log("ended after 30 s") >= 0);
}

/* The minute starts before init is spawned. */
static void
scenario_start_before_spawn(
	void)
{
	int error;

	others_die_on(SIGTERM);
	spawn_ms = 500U;
	now = 1000000U;
	error = kern_init_start("/sbin/init");
	CHECK(error == 0);

	now = 1000000U + 60000U;
	stop_at = now + LIMIT_MS;
	if (__builtin_setjmp(stop_jump) == 0)
		kern_init_ended();
	CHECK(ending == ENDING_FATAL);
}

/* Every process ends at SIGTERM: nothing is waited for, and creation closes. */
static void
scenario_all_end_at_once(
	void)
{
	others_die_on(SIGTERM);
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(sleeps == 0U);
	CHECK(count_of_signal(SIGTERM) == 4U);
	CHECK(count_of_signal_to(2) == 1U);
	CHECK(count_of_signal_to(3) == 1U);
	CHECK(count_of_signal_to(5) == 1U);
	CHECK(count_of_signal_to(7) == 1U);
	CHECK(count_of_signal_to(0) == 0U);
	CHECK(count_of_signal_to(1) == 0U);
	CHECK(count_of_signal(SIGKILL) == 0U);
	CHECK(count_of(EVENT_CLOSE) == 1U);
	CHECK(events[index_of(EVENT_FATAL)].at == 100000U);
}

/* A process that takes a while ends the wait before the five seconds. */
static void
scenario_one_ends_slowly(
	void)
{
	others_die_on(SIGTERM);
	dies_on[5] = 0;
	vanish_at[5] = 100250U;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of_signal(SIGKILL) == 0U);
	CHECK(events[index_of(EVENT_CLOSE)].at == 100300U);
	CHECK(events[index_of(EVENT_FATAL)].at == 100300U);
}

/* A process that ignores SIGTERM: five seconds, then the close, then SIGKILL. */
static void
scenario_one_needs_kill(
	void)
{
	int close_index;

	others_die_on(SIGTERM);
	dies_on[5] = SIGKILL;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of_signal(SIGKILL) == 1U);
	CHECK(count_of_signal_to(7) == 2U);
	CHECK(time_of_signal(SIGKILL) == 105000U);
	close_index = index_of(EVENT_CLOSE);
	CHECK(close_index >= 0);
	CHECK(index_of_signal(SIGTERM) < close_index);
	CHECK(close_index < index_of_signal(SIGKILL));
	CHECK(events[index_of(EVENT_FATAL)].at == 105100U);
	CHECK(index_of_log("did not end") < 0);
}

/* SIGKILL is sent again every tenth of a second. */
static void
scenario_kill_again(
	void)
{
	others_die_on(SIGTERM);
	dies_on[5] = SIGKILL;
	hits_needed[5] = 3;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of_signal(SIGKILL) == 3U);
	CHECK(events[index_of(EVENT_FATAL)].at == 105300U);
}

/* A child born during the wait is killed with the rest. */
static void
scenario_late_child(
	void)
{
	others_die_on(SIGTERM);
	dies_on[5] = SIGKILL;
	dies_on[4] = SIGKILL;
	present[4] = 0;
	appear_at[4] = 101000U;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of_signal_to(5) == 1U);
	CHECK(count_of_signal_to(7) == 2U);
	CHECK(count_of_signal(SIGKILL) == 2U);
	CHECK(events[index_of(EVENT_FATAL)].at == 105100U);
}

/* A process that nothing ends is named, and the end goes on. */
static void
scenario_stuck(
	void)
{
	uint64_t done;

	others_die_on(SIGTERM);
	dies_on[5] = 0;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(index_of_log("init: 1 processes or threads did not end; the first is process 7 (stuck)\n") >= 0);
	done = events[index_of(EVENT_FATAL)].at;
	CHECK(done >= 110000U);
	CHECK(done <= 110200U);
	CHECK(count_of_signal(SIGKILL) >= 50U);
}

/* When only init's own threads are left the message names no process. */
static void
scenario_threads_stay(
	void)
{
	others_die_on(SIGTERM);
	threads_left = 2U;
	threads_end_at = 1000000000U;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(index_of_log("init: 2 processes or threads did not end\n") >= 0);
	CHECK(events[index_of(EVENT_FATAL)].at == 105000U);
}

/* Processes that have ended get no signal and are not counted. */
static void
scenario_zombies(
	void)
{
	others_die_on(SIGTERM);
	table[2]->state = PROCESS_ZOMBIE;
	table[3]->state = PROCESS_DEAD;
	table[4]->state = PROCESS_ZOMBIE;
	table[5]->state = PROCESS_DEAD;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of(EVENT_SIGNAL) == 0U);
	CHECK(sleeps == 0U);
	CHECK(count_of(EVENT_CLOSE) == 1U);
}

/* init's other threads are killed with the SIGKILL and waited for. */
static void
scenario_init_threads(
	void)
{
	unsigned slot;

	for (slot = 2; slot < SLOTS; slot++)
		present[slot] = 0;
	threads_left = 1U;
	threads_end_at = 100150U;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of(EVENT_SIGNAL) == 0U);
	CHECK(kill_calls >= 2U);
	CHECK(events[index_of(EVENT_CLOSE)].at == 100000U);
	CHECK(events[index_of(EVENT_FATAL)].at == 100200U);
	CHECK(index_of_log("did not end") < 0);
}

/* A sleep that ends early is waited for again. */
static void
scenario_early_wake(
	void)
{
	others_die_on(SIGTERM);
	dies_on[5] = SIGKILL;
	early_wake = 1;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_FATAL);
	CHECK(count_of_signal(SIGKILL) == 1U);
	CHECK(time_of_signal(SIGKILL) == 105000U);
	CHECK(sleeps > 5000U);
}

/* The first write succeeds: asked, written, console back, done. */
static void
scenario_write_once(
	void)
{
	int write;

	end_with_volumes();
	check_written_at(ENDED_AT);
	CHECK(count_of(EVENT_WRITE) == 1U);
	CHECK(count_of(EVENT_RETRY) == 0U);
	CHECK(count_of(EVENT_RETURN) == 1U);
	CHECK(count_of(EVENT_WAKE) == 3U);
	CHECK(events[index_of(EVENT_WRITE)].last == 0);
	CHECK(index_of(EVENT_WAKE) < index_of(EVENT_WRITE));
	write = index_of_log("init: the volumes are written out or given up\n");
	CHECK(write > index_of(EVENT_WRITE));
	CHECK(write < index_of(EVENT_RETURN));
	CHECK(index_of_log("still being written") < 0);
	CHECK(index_of_log("cannot be written out") < 0);
}

/* Two failures, then success: five seconds apart, none of them the last. */
static void
scenario_write_retries(
	void)
{
	unsigned index;
	unsigned retries;

	write_script[0].error = EIO;
	write_script[1].error = EIO;
	write_script_count = 2U;
	end_with_volumes();
	check_written_at(ENDED_AT + 10000U);

	CHECK(count_of(EVENT_WRITE) == 3U);
	CHECK(count_of(EVENT_RETRY) == 2U);
	CHECK(time_of_event(EVENT_WRITE, 0U) == ENDED_AT);
	CHECK(time_of_event(EVENT_WRITE, 1U) == ENDED_AT + 5000U);
	CHECK(time_of_event(EVENT_WRITE, 2U) == ENDED_AT + 10000U);

	retries = 0U;
	for (index = 0; index < event_count; index++) {
		CHECK(events[index].kind != EVENT_WRITE || events[index].last == 0);
		if (events[index].kind == EVENT_LOG && kern_strcmp(events[index].text, "init: the volumes could not all be written (error 5); trying again\n") == 0)
			retries++;
	}
	CHECK(retries == 2U);
	CHECK(index_of_log("init: the volumes are written out or given up\n") >= 0);
}

/* It fails every time: the write that starts 200 s on is the last. */
static void
scenario_write_gives_up(
	void)
{
	unsigned index;
	unsigned number;

	write_default_error = EIO;
	end_with_volumes();
	check_written_at(ENDED_AT + 200000U);

	CHECK(count_of(EVENT_WRITE) == 41U);
	CHECK(count_of(EVENT_RETRY) == 40U);
	number = 0U;
	for (index = 0; index < event_count; index++) {
		if (events[index].kind != EVENT_WRITE)
			continue;
		CHECK(events[index].at == ENDED_AT + number * 5000U);
		CHECK(events[index].last == (number == 40U));
		number++;
	}
	CHECK(index_of_log("init: some volumes could not be written out (error 5)\n") >= 0);
}

/* A first write that takes 250 s and fails leaves only one more, the last. */
static void
scenario_write_slow_failure(
	void)
{
	int second;

	write_script[0].takes = 250000U;
	write_script[0].error = EIO;
	write_script_count = 1U;
	write_default_error = EIO;
	end_with_volumes();
	check_written_at(ENDED_AT + 255000U);

	CHECK(count_of(EVENT_WRITE) == 2U);
	second = index_of_last(EVENT_WRITE);
	CHECK(events[index_of(EVENT_WRITE)].last == 0);
	CHECK(events[second].last == 1);
	CHECK(events[second].at == ENDED_AT + 255000U);
	CHECK(index_of_log("init: some volumes could not be written out (error 5)\n") >= 0);
}

/* A write that never returns is given up on after 300 s, to the tick. */
static void
scenario_write_never_returns(
	void)
{
	write_script[0].takes = FOREVER;
	write_script_count = 1U;
	end_with_volumes();
	check_written_at(ENDED_AT + 300000U);

	CHECK(count_of(EVENT_WRITE) == 1U);
	CHECK(count_of(EVENT_RETURN) == 0U);
	CHECK(index_of_log("init: the volumes are still being written after 300 s; going on without them\n") >= 0);
}

/* With no thread to write them, the end goes on at once and says so. */
static void
scenario_no_writer(
	void)
{
	char line[TEXT_MAX];

	create_error = ENOMEM;
	end_with_volumes();
	check_written_at(ENDED_AT);

	CHECK(count_of(EVENT_WRITE) == 0U);
	CHECK(count_of(EVENT_WAKE) == 0U);
	(void)kern_snprintf(line, sizeof(line), "init: no thread to write the volumes out if init ends (error %d)\n", ENOMEM);
	CHECK(index_of_log(line) == 0);
	CHECK(index_of_log("init: the volumes cannot be written out: there is no thread for it\n") >= 0);
}

/* A console that never comes back costs five seconds, not the write. */
static void
scenario_text_hangs(
	void)
{
	text_hangs = 1;
	end_with_volumes();
	check_written_at(ENDED_AT + 5000U);

	CHECK(count_of(EVENT_RETURN) == 1U);
	CHECK(index_of_log("init: the volumes are written out or given up\n") >= 0);
	CHECK(index_of_log("still being written") < 0);
}

/* A busy console is asked again every half second. */
static void
scenario_text_busy(
	void)
{
	text_busy = 3U;
	end_with_volumes();
	check_written_at(ENDED_AT + 1500U);

	CHECK(count_of(EVENT_RETURN) == 4U);
	CHECK(time_of_event(EVENT_RETURN, 1U) == ENDED_AT + 500U);
	CHECK(time_of_event(EVENT_RETURN, 3U) == ENDED_AT + 1500U);
}

/* Busy every time: eight tries, and no more. */
static void
scenario_text_always_busy(
	void)
{
	text_busy = 100U;
	end_with_volumes();
	check_written_at(ENDED_AT + 3500U);

	CHECK(count_of(EVENT_RETURN) == 8U);
	CHECK(time_of_event(EVENT_RETURN, 7U) == ENDED_AT + 3500U);
}

/* Any other answer is taken at once. */
static void
scenario_text_error(
	void)
{
	text_error = ENOTSUP;
	end_with_volumes();
	check_written_at(ENDED_AT);

	CHECK(count_of(EVENT_RETURN) == 1U);
}

/* Sleeps that end early are waited out again, in both threads. */
static void
scenario_write_early_wake(
	void)
{
	write_script[0].takes = 2000U;
	write_script[0].error = EIO;
	write_script_count = 1U;
	early_wake = 1;
	end_with_volumes();
	check_written_at(ENDED_AT + 7000U);

	CHECK(count_of(EVENT_WRITE) == 2U);
	CHECK(time_of_event(EVENT_WRITE, 0U) == ENDED_AT);
	CHECK(time_of_event(EVENT_WRITE, 1U) == ENDED_AT + 7000U);
	CHECK(index_of_log("still being written") < 0);
}

#if CONFIG_KERN_THERMAL
/* The guard is turning the power off: nothing is done but to wait. */
static void
scenario_thermal_claimed(
	void)
{
	others_die_on(SIGTERM);
	claim_result = EBUSY;
	hot = 1;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_IDLE);
	CHECK(count_of(EVENT_SIGNAL) == 0U);
	CHECK(count_of(EVENT_CLOSE) == 0U);
	CHECK(count_of(EVENT_REVEAL) == 0U);
	CHECK(count_of(EVENT_WRITE) == 0U);
	CHECK(count_of(EVENT_WAKE) == 0U);
	CHECK(count_of(EVENT_POWEROFF) == 0U);
	CHECK(count_of(EVENT_FATAL) == 0U);
	CHECK(index_of_log("init: the thermal guard is turning the power off\n") >= 0);
}

/* An emergency at the end cuts the power instead of restarting. */
static void
scenario_hot_before(
	void)
{
	others_die_on(SIGTERM);
	hot = 1;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_POWEROFF);
	CHECK(count_of(EVENT_FATAL) == 0U);
	CHECK(index_of(EVENT_CLAIM) < index_of_signal(SIGTERM));
	CHECK(count_of_signal(SIGTERM) == 4U);
	CHECK(count_of(EVENT_REVEAL) == 2U);
	CHECK(count_of(EVENT_WRITE) == 1U);
	CHECK(index_of(EVENT_WRITE) < index_of(EVENT_POWEROFF));
	CHECK(index_of_last(EVENT_REVEAL) < index_of_log("init: thermal emergency: turning the power off\n"));
	CHECK(index_of_log("init: thermal emergency: turning the power off\n") < index_of(EVENT_POWEROFF));
}

/* A power that cannot be cut is said on the screen, and the machine halts. */
static void
scenario_hot_before_fails(
	void)
{
	int failed;

	others_die_on(SIGTERM);
	hot = 1;
	poweroff_error = EOPNOTSUPP;
	start_and_end(0U, 100000U);
	CHECK(ending == ENDING_HALT);
	CHECK(count_of(EVENT_FATAL) == 0U);
	CHECK(count_of(EVENT_REVEAL) == 3U);
	CHECK(count_of(EVENT_WRITE) == 1U);
	failed = index_of_log("init: the power-off failed (error 21); halting\n");
	CHECK(failed > index_of(EVENT_POWEROFF));
	CHECK(events[failed - 1].kind == EVENT_REVEAL);
	CHECK(failed < index_of(EVENT_HALT));
}

/* An emergency while the machine waits idle cuts the power. */
static void
scenario_hot_idle(
	void)
{
	others_die_on(SIGTERM);
	hot = 1;
	hot_at = 4000U;
	start_and_end(0U, 1000U);
	CHECK(ending == ENDING_POWEROFF);
	CHECK(events[index_of(EVENT_POWEROFF)].at == 4000U);
	CHECK(count_of(EVENT_FATAL) == 0U);
}

/* The same, when the power cannot be cut. */
static void
scenario_hot_idle_fails(
	void)
{
	others_die_on(SIGTERM);
	hot = 1;
	hot_at = 4000U;
	poweroff_error = EOPNOTSUPP;
	start_and_end(0U, 1000U);
	CHECK(ending == ENDING_HALT);
	CHECK(events[index_of(EVENT_HALT)].at == 4000U);
	CHECK(index_of_log("init: the power-off failed (error 21); halting\n") >= 0);
}
#endif
