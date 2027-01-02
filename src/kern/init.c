/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Starting the first user process, and what the kernel does when it ends.
 *
 * Without init nothing supervises the machine and nothing may stop it, so
 * the kernel does: it waits for a system sleep under way to end, asks the
 * other processes to end with SIGTERM, closes the creation of processes,
 * kills what is left with SIGKILL, shows the console with the reason, writes
 * the volumes out, and then panics, which restarts the machine as
 * panic.action= says.  An init that ended within a minute of its start would
 * do so again, so the machine is left up and idle instead.  Every wait has a
 * limit, and kern_init_ended() is called by init's last thread with no lock
 * held.
 *
 * The volumes are written by a kernel thread made before init starts: init
 * may end because there is no memory left, and a write that never returns
 * must not keep init's last thread, which waits for the writer only so long.
 */

#include "kern/init.h"
#include "kern/clock.h"
#include "kern/exec.h"
#include "kern/klog.h"
#include "kern/lock.h"
#include "kern/panic.h"
#include "kern/platform.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/shutdown-limit.h"
#include "kern/signal.h"
#include "kern/system-device.h"
#include "kern/text-display.h"
#include "kern/thermal.h"
#include "kern/thread.h"
#include "kern/waitq.h"
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <uapi/signal.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An init that ends sooner than this after its start leaves the machine up. */
#define INIT_EARLY_MS		60000U

/* How long each of the two signals is given to end the other processes. */
#define INIT_STOP_GRACE_MS	5000U

/*
 * How often a system sleep under way is looked at before the end of init goes
 * on without its end.  The looks are counted rather than timed: the tick may
 * move on while the machine sleeps, and that must not cut the wait short while
 * the machine is still waking.
 */
#define INIT_SLEEP_POLLS	100U

/* How often the other processes are looked at while they are waited for. */
#define INIT_STOP_POLL_MS	100U

/* How often the idle machine looks at the thermal emergency. */
#define INIT_IDLE_POLL_MS	1000U

/* How long the end of init waits for the volumes to be written. */
#define INIT_WRITE_WAIT_MS		300000U

/* How long the writer waits between two tries. */
#define INIT_WRITE_RETRY_MS		5000U

/* A try that starts this long after the writing was asked for is the last. */
#define INIT_WRITE_RETRY_UNTIL_MS	200000U

/* How long the console is waited for after the writing, and how it is asked. */
#define INIT_TEXT_WAIT_MS		5000U
#define INIT_TEXT_RETRY_MS		500U
#define INIT_TEXT_TRIES			8U

/* How far the writing of the volumes has come; the state only grows. */
#define INIT_WRITE_IDLE			0U
#define INIT_WRITE_REQUESTED		1U
#define INIT_WRITE_WRITTEN		2U
#define INIT_WRITE_DONE			3U

/*
 * The writing of the volumes that init's end asks for.  The thread that waits
 * and the one that writes share it under init_end_lock; it lives as long as
 * the kernel, as the writer may still run when the waiter has given up.
 */
struct init_writeout {
	unsigned state;		/* INIT_WRITE_*, which only grows */
	uint64_t asked;		/* the tick it was asked for */
	int ready;		/* the writer exists; written before init starts */
};

/*
 * Set to 1 by kern_init_ended() before it looks for a system sleep, and never
 * cleared: init ends once.  system_sleep() reads it after marking its own
 * sleep.  Each side sets its own mark and then reads the other's; all four
 * accesses are sequentially consistent, so the two cannot both miss each
 * other.
 */
static volatile unsigned init_ended;

/*
 * The tick init was started at.  kern_init_start() writes it once, before
 * init runs, and only the end of init reads it.
 */
static uint64_t init_started;

/*
 * Why init ended, as the log and the panic show it.  Only the thread that
 * ends init writes it, once, and it stays for the rest of the kernel's life.
 * It fits the record a fatal error keeps.
 */
static char init_end_reason[200];

/* The writing of the volumes, all zero (idle, no writer) until init starts. */
static struct init_writeout init_writeout;

/*
 * The condition lock of init_end_queue, which guards init_writeout.  Nothing
 * but the queue is called under it.
 */
static struct spinlock init_end_lock;

/* Where the waiter and the writer sleep until the state of the writing moves. */
static struct wait_queue init_end_queue;

static void init_reason_build(uint64_t lived_ms);
static void init_wait_sleep_end(void);
static bool init_stops(const struct process *process);
static unsigned init_signal_others(int signo);
static unsigned init_wait_others(int resend, uint64_t limit_ms);
static void init_stop_processes(void);
static void init_log_left(unsigned left);
static void init_power_off_if_hot(void);
static void init_stay_idle(int owns_stop) __attribute__((noreturn));
static int init_wait_until(uint64_t deadline, unsigned state);
static void init_writeout_move(unsigned state);
static void init_write_volumes(void);
static void init_writeout_main(void *argument);
static void init_text_return(void);
static void init_sleep_for(uint64_t ms);

/*
 * Spawns the init process from the given executable path.
 */
int
kern_init_start(
	const char *path)
{
	struct thread *writer;
	int error;

	/* Prepares what the waiter and the writer of the volumes share. */
	spin_init(&init_end_lock, LOCK_RANK_DEVICE, "init end");
	waitq_init(&init_end_queue, "init end");

	/* Makes the writer now: when init ends there may be no memory for it. */
	error = kthread_create(init_writeout_main, NULL, SCHED_PRIORITY_DEFAULT, &writer);
	if (error == 0) {
		/* The end of init sees it, as it is set before init can run. */
		init_writeout.ready = 1;
		kern_thread_start_detached(writer);
	} else {
		kern_logf("init: no thread to write the volumes out if init ends (error %d)\n", error);
	}

	/* Notes when init began, so that an init that dies at once is told apart. */
	init_started = sched_ticks();

	/* Spawns init without an inherited argument vector. */

	/* Reports why the spawn failed. */
	error = process_spawn_init(path, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Handles the end of init: stops the other processes, says why init ended,
 * writes the volumes out, and restarts the machine as a panic does, or
 * leaves it up and idle when init ended within a minute of its start.
 */
void
kern_init_ended(
	void)
{
	uint64_t now;
	uint64_t lived;
#if CONFIG_KERN_THERMAL
	int claim;
#endif

	/* Marks the end of init first: no system sleep may start from now on. */
	__atomic_store_n(&init_ended, 1U, __ATOMIC_SEQ_CST);

	/* Says why init ended, before anything that could hang. */
	now = sched_ticks();
	lived = kern_ticks_to_ms(now - init_started);
	init_reason_build(lived);
	kern_logf("%s\n", init_end_reason);

	/* A system sleep under way ends first: nothing is stopped or written during one. */
	init_wait_sleep_end();

#if CONFIG_KERN_THERMAL
	/* A thermal guard that already turns the power off keeps the stop to itself. */
	claim = kern_thermal_shutdown_claim();
	if (claim != 0) {
		kern_logf("init: the thermal guard is turning the power off\n");
		init_stay_idle(0);
	}
#endif

	/* Ends the other processes. */
	init_stop_processes();

	/* Says what happens before the writing, which may take minutes. */
	kern_text_reveal();
	kern_logf("%s\n", init_end_reason);
	kern_logf("init ended; writing the volumes out. Do not turn the power off.\n");

	/* Writes the volumes out, then shows the console as it is now. */
	init_write_volumes();
	kern_text_reveal();

	/* A machine that is too hot is turned off rather than restarted. */
	init_power_off_if_hot();

	/* An init that dies at once would do so again after a restart. */
	if (lived < INIT_EARLY_MS) {
		kern_logf("%s\n", init_end_reason);
		kern_logf("init ended too soon after it started; the machine is not restarted.\n");
		kern_logf("Turn the power off, or start with another init= program.\n");
		init_stay_idle(1);
	}

	/* Restarts the machine as panic.action= and panic.wait= say. */
	KERN_FATAL(init_end_reason);
}

/*
 * Tells whether init has ended.
 */
bool
kern_init_has_ended(
	void)
{
	unsigned ended;

	/* Reads the mark in one order with the mark of a system sleep. */
	ended = __atomic_load_n(&init_ended, __ATOMIC_SEQ_CST);
	if (ended != 0U)
		return true;

	/* Succeeded: init still runs. */
	return false;
}

/* Writes why init ended into init_end_reason. */
static void
init_reason_build(
	uint64_t lived_ms)
{
	struct process *process;
	struct thread *thread;
	unsigned long long seconds;
	int status;
	int signo;
	int code;
	int fault;

	/* The thread that ends init, and what its process ended with. */
	thread = curthread;
	process = thread->proc;
	status = process->exit_status;
	signo = status & 0x7f;
	seconds = (unsigned long long)(lived_ms / 1000U);

	/* An exit of its own says its status. */
	if (signo == 0) {
		code = (status >> 8) & 0xff;
		(void)kern_snprintf(init_end_reason, sizeof(init_end_reason), "init (process 1, %s) ended after %llu s: exit status %d", process->command, seconds, code);
		return;
	}

	/* A signal a fault raises says where the fault was. */
	switch (signo) {
	case SIGSEGV:
	case SIGBUS:
	case SIGILL:
	case SIGFPE:
	case SIGTRAP:
		fault = 1;
		break;
	default:
		fault = 0;
		break;
	}

	/* A fault signal from the fault entry left the fault behind. */
	if (fault && thread->fault_vector != 0U) {
		(void)kern_snprintf(init_end_reason, sizeof(init_end_reason), "init (process 1, %s) ended after %llu s: signal %d, last fault at %p, address %p", process->command, seconds, signo, (void *)thread->fault_eip, (void *)thread->fault_address);
		return;
	}

	/* Any other signal says only its number. */
	(void)kern_snprintf(init_end_reason, sizeof(init_end_reason), "init (process 1, %s) ended after %llu s: signal %d", process->command, seconds, signo);
}

/*
 * Waits a limited time for a system sleep under way to end: the disks'
 * controllers are stopped during one, so a write started then would not come
 * back.
 */
static void
init_wait_sleep_end(
	void)
{
	unsigned polls;
	bool active;

	/* Looks, then sleeps; no new sleep starts once init has ended. */
	for (polls = 0U; polls < INIT_SLEEP_POLLS; polls++) {
		active = system_sleep_active();
		if (!active)
			return;

		/* Gives the machine a moment to wake, in full even if woken early. */
		init_sleep_for(INIT_STOP_POLL_MS);
	}

	/* A sleep that does not end must not hold the end of init for good. */
	kern_logf("init: the system sleep did not end; going on\n");
}

/* Tells whether the end of init has to stop a process. */
static bool
init_stops(
	const struct process *process)
{
	enum process_state state;

	/* The kernel's own process and init itself are not stopped. */
	if (process == &process0)
		return false;
	if (process->pid == 1)
		return false;

	/* The state is read once; a process that ended since is seen next time. */
	state = process->state;
	if (state == PROCESS_ZOMBIE)
		return false;
	if (state == PROCESS_DEAD)
		return false;

	/* Succeeded: it still runs. */
	return true;
}

/* Sends a signal, unless it is 0, to the other processes and counts them. */
static unsigned
init_signal_others(
	int signo)
{
	struct process *process;
	pid_t cursor;
	unsigned count;
	bool stops;

	count = 0U;
	cursor = -1;

	/* Walks the process table in the order of the numbers. */
	for (;;) {
		process = process_find_next_ref(cursor);
		if (process == NULL)
			break;

		/* The next look starts above this process. */
		cursor = process->pid;

		/* Counts the process and sends to it. */
		stops = init_stops(process);
		if (stops) {
			count++;
			if (signo != 0) {
				/* A process that ended meanwhile refuses it, and is not counted again. */
				(void)signal_send_process(process, signo);
			}
		}

		/* Drops the walk's reference. */
		process_release(process);
	}

	/* Reports how many were still running. */
	return count;
}

/*
 * Waits up to limit_ms for the other processes to end.  With a signal in
 * resend it is sent again at every look, and init's own other threads are
 * killed and counted as well.  Returns how many are left.
 */
static unsigned
init_wait_others(
	int resend,
	uint64_t limit_ms)
{
	uint64_t deadline;
	uint64_t now;
	uint64_t pause;
	unsigned threads;
	unsigned left;

	/* The wait ends at the deadline whatever the processes do. */
	now = sched_ticks();
	pause = kern_ms_to_ticks(limit_ms);
	deadline = now + pause;

	/* Looks once before sleeping, and again after every wake, early or not. */
	for (;;) {
		left = init_signal_others(resend);
		if (resend != 0) {
			threads = process_exit_kill_threads();
			left += threads;
		}

		/* Stops once nothing is left, or once the time is up. */
		if (left == 0U)
			break;
		now = sched_ticks();
		if (now >= deadline)
			break;

		/* Gives them a moment before the next look. */
		pause = kern_ms_to_ticks(INIT_STOP_POLL_MS);
		sched_sleep(now + pause);
	}

	/* Reports what did not end. */
	return left;
}

/* Ends the other processes: SIGTERM, a pause, no new ones, then SIGKILL. */
static void
init_stop_processes(
	void)
{
	unsigned left;

	/* Asks them to end, and gives those that are left time to do it. */
	left = init_signal_others(SIGTERM);
	if (left != 0U)
		(void)init_wait_others(0, INIT_STOP_GRACE_MS);

	/* From here no process is born, so the kill reaches every one. */
	process_creation_close();

	/* Kills what is left, also a child born just before the close. */
	left = init_wait_others(SIGKILL, INIT_STOP_GRACE_MS);
	if (left != 0U)
		init_log_left(left);
}

/* Says how many did not end, and names the first process among them. */
static void
init_log_left(
	unsigned left)
{
	struct process *process;
	pid_t cursor;
	bool stops;

	cursor = -1;

	/* Looks for the first process still running. */
	for (;;) {
		process = process_find_next_ref(cursor);
		if (process == NULL)
			break;

		/* The next look starts above this process. */
		cursor = process->pid;

		/* Reads its number and name while the reference holds it. */
		stops = init_stops(process);
		if (stops) {
			kern_logf("init: %u processes or threads did not end; the first is process %ld (%s)\n", left, (long)process->pid, process->command);
			process_release(process);

			/* Succeeded: one name is enough. */
			return;
		}

		/* Drops the walk's reference. */
		process_release(process);
	}

	/* Only init's own threads are left. */
	kern_logf("init: %u processes or threads did not end\n", left);
}

/* Turns the power off when the thermal emergency is on; halts if it cannot. */
static void
init_power_off_if_hot(
	void)
{
#if CONFIG_KERN_THERMAL
	bool hot;
	int error;

	/* Nothing to do unless the machine is too hot. */
	hot = kern_thermal_emergency_active();
	if (!hot)
		return;

	/* The power-off returns only when the platform could not. */
	kern_logf("init: thermal emergency: turning the power off\n");
	error = kern_platform_poweroff();
	kern_text_reveal();
	kern_logf("init: the power-off failed (error %d); halting\n", error);
	kern_platform_halt();
#endif
}

/* Sleeps for good; with owns_stop it still turns the power off when hot. */
static void
init_stay_idle(
	int owns_stop)
{
	uint64_t now;
	uint64_t pause;

	/* The machine stays up, so that the watchdog and the guard keep working. */
	for (;;) {
		/* A stop the guard took over is left to the guard. */
		if (owns_stop)
			init_power_off_if_hot();

		/* Looks again after a while. */
		now = sched_ticks();
		pause = kern_ms_to_ticks(INIT_IDLE_POLL_MS);
		sched_sleep(now + pause);
	}
}

/*
 * Waits until the writing of the volumes has come to a state, or until a
 * deadline (0 for none); returns 1 when it has come that far.
 */
static int
init_wait_until(
	uint64_t deadline,
	unsigned state)
{
	unsigned long irq;
	uint64_t observed;
	uint64_t now;
	int reached;

	reached = 0;

	/* Sleeps until the state or the deadline, again after any early return. */
	irq = spin_lock_irqsave(&init_end_lock);

	for (;;) {
		/* The writer goes on past a state, so a later one counts too. */
		if (init_writeout.state >= state) {
			reached = 1;
			break;
		}

		/* A deadline of 0 is no deadline. */
		if (deadline != 0U) {
			now = sched_ticks();
			if (now >= deadline)
				break;
		}

		/* Sleeps unless the queue was woken since the sequence was read. */
		observed = waitq_sequence(&init_end_queue);
		(void)waitq_sleep(&init_end_queue, &init_end_lock, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&init_end_lock, irq);

	/* Reports whether the state was reached. */
	return reached;
}

/* Moves the writing of the volumes on and wakes whoever waits for it. */
static void
init_writeout_move(
	unsigned state)
{
	unsigned long irq;

	/* Publishes the state and wakes under the lock of the queue. */
	irq = spin_lock_irqsave(&init_end_lock);

	init_writeout.state = state;
	waitq_wake_all(&init_end_queue);

	spin_unlock_irqrestore(&init_end_lock, irq);
}

/*
 * Has the volumes written by the writer and waits for it, then a moment
 * longer for the console to be given back.
 */
static void
init_write_volumes(
	void)
{
	unsigned long irq;
	uint64_t now;
	uint64_t wait;
	int reached;

	/* Without the thread there is nothing to ask. */
	if (!init_writeout.ready) {
		kern_logf("init: the volumes cannot be written out: there is no thread for it\n");
		return;
	}

	/* Asks for the writing, with the tick it was asked at. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&init_end_lock);

	init_writeout.asked = now;
	init_writeout.state = INIT_WRITE_REQUESTED;
	waitq_wake_all(&init_end_queue);

	spin_unlock_irqrestore(&init_end_lock, irq);

	/* Waits for the writing; a write that never returns is left behind. */
	wait = kern_ms_to_ticks(INIT_WRITE_WAIT_MS);
	reached = init_wait_until(now + wait, INIT_WRITE_WRITTEN);
	if (!reached) {
		kern_logf("init: the volumes are still being written after 300 s; going on without them\n");
		return;
	}

	/* Gives the writer a moment to give the console back, which may hang. */
	now = sched_ticks();
	wait = kern_ms_to_ticks(INIT_TEXT_WAIT_MS);
	(void)init_wait_until(now + wait, INIT_WRITE_DONE);
}

/*
 * The writer of the volumes: sleeps until the end of init asks, writes until
 * the volumes are written or the last try was made, gives the console back,
 * and sleeps for good.
 */
static void
init_writeout_main(
	void *argument)
{
	uint64_t retry_until;
	uint64_t wait;
	uint64_t now;
	int last;
	int error;

	(void)argument;

	/* Sleeps until the end of init asks. */
	(void)init_wait_until(0U, INIT_WRITE_REQUESTED);

	/* asked is read without the lock: it was written before REQUESTED and never changes. */
	wait = kern_ms_to_ticks(INIT_WRITE_RETRY_UNTIL_MS);
	retry_until = init_writeout.asked + wait;

	/* Writes until everything is written or the last try was made. */
	for (;;) {
		/* A try that starts late is the last: the disks are then flushed anyway. */
		last = 0;
		now = sched_ticks();
		if (now >= retry_until)
			last = 1;

		/* Writes the volumes out. */
		error = system_shutdown_volumes(last);
		if (error == 0)
			break;
		if (last)
			break;

		/* Says that it is tried again, and waits a moment. */
		kern_logf("init: the volumes could not all be written (error %d); trying again\n", error);
		shutdown_limit_retry();
		init_sleep_for(INIT_WRITE_RETRY_MS);
	}

	/* Says how the writing ended. */
	if (error == 0)
		kern_logf("init: the volumes are written out or given up\n");
	else
		kern_logf("init: some volumes could not be written out (error %d)\n", error);

	/* The waiter learns of the writing first: giving the console back may hang. */
	init_writeout_move(INIT_WRITE_WRITTEN);

	/* Gives the console back, then says that it was tried. */
	init_text_return();
	init_writeout_move(INIT_WRITE_DONE);

	/* A thread of the kernel does not end: it sleeps for the rest of the boot. */
	for (;;)
		init_sleep_for((uint64_t)INIT_IDLE_POLL_MS * 60U);
}

/* Gives the display back to the console, again while it is still busy. */
static void
init_text_return(
	void)
{
	unsigned tries;
	int error;

	/* The lease of a process that was just killed may take a while to go. */
	for (tries = 1U;; tries++) {
		error = kern_text_return();
		if (error != EBUSY)
			break;
		if (tries >= INIT_TEXT_TRIES)
			break;

		/* Waits before the next try. */
		init_sleep_for(INIT_TEXT_RETRY_MS);
	}
}

/* Sleeps for a time, going back to sleep after any early wake. */
static void
init_sleep_for(
	uint64_t ms)
{
	uint64_t deadline;
	uint64_t now;
	uint64_t pause;

	/* The sleep ends at the deadline whatever wakes it earlier. */
	now = sched_ticks();
	pause = kern_ms_to_ticks(ms);
	deadline = now + pause;

	/* Sleeps until the deadline has come. */
	for (;;) {
		now = sched_ticks();
		if (now >= deadline)
			break;
		sched_sleep(deadline);
	}
}
