/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs whole stop cycles of a process of three threads on the host: job
 * control stops and their continues with the waits of the parent, the stops
 * of a traced process (attach, continue, step, detach), and a kill or an
 * exec's retirement of threads while a stop is under way or in force.
 *
 * process.c, signal.c, ptrace.c, cred.c and thread.c of the kernel are linked
 * in as they are built.  The three threads of the traced process are host
 * threads under a scheduler of this file, which runs one at a time: a thread
 * that sleeps in the kernel gives its turn away, a wake lets it go on, and an
 * interrupt of a thread that is in user mode takes it through
 * kernel_user_return_handler(), the path every return to user mode takes.
 * The parent and the tracer make their calls, which do not sleep, on the
 * main host thread.  exec.c is not linked: the thread that "execs" retires
 * its siblings with the steps exec takes (terminate_requested under the
 * process lock, an interrupt, and the reaping of the zombie).
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude \
 *      -Iinclude/libc -Isrc -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/stop-cycle-host-test.c src/kern/proc/process.c \
 *      src/kern/proc/signal.c src/kern/proc/ptrace.c src/kern/proc/cred.c \
 *      src/kern/proc/thread.c -lpthread -o build/tmp/stop-cycle-host-test
 *   build/tmp/stop-cycle-host-test
 *
 * The last line is "stop-cycle-host-test: PASS".
 */

#include "kern/cred.h"
#include "kern/process.h"
#include "kern/signal.h"
#include "kern/thread.h"
#include "kern/vmspace.h"
#include <hal/hal.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <uapi/ptrace.h>
#include <uapi/reg.h>
#include <uapi/signal.h>
#include <uapi/wait.h>

int printf(const char *, ...);
void abort(void);
void *calloc(size_t, size_t);
void free(void *);
int usleep(unsigned);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);
void pthread_exit(void *) __attribute__((noreturn));
void process_test_set_registry(struct process *head);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (case %s)\n", __FILE__,	\
			    __LINE__, #condition, case_name);		\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define THREADS 3
#define TARGET_PID 30

/* What a thread of the target is to do when it next runs from user mode. */
enum command {
	COMMAND_NONE,
	COMMAND_RETURN,		/* Passes a return to user mode. */
	COMMAND_EXEC,		/* Retires its siblings, then returns. */
	COMMAND_QUIT
};

static const char *case_name = "";
static unsigned cases;
static struct process shell, tracer, target;
static struct thread shell_thread, tracer_thread, threads[THREADS];
static struct vmspace caller_vm, target_vm;
static struct ucred user_cred;
static __thread struct thread *self;

/* The turn: 0 is the driver, n + 1 the thread n of the target. */
static int turn;
static __thread int side;

static unsigned long hosts[THREADS];
static enum command commands[THREADS];
static int in_kernel[THREADS];
static int held[THREADS];
static int exited[THREADS];
static int stepping[THREADS];
static __thread int interrupts_on;
static unsigned held_locks;
static const struct spinlock *locks[8];

/* The index of a thread of the target, or -1. */
static int
thread_index(const struct thread *thread)
{
	int index;

	for (index = 0; index < THREADS; index++) {
		if (thread == &threads[index])
			return index;
	}
	return -1;
}

static void
hand_over(int to)
{
	CHECK(held_locks == 0);
	__atomic_store_n(&turn, to, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != side)
		usleep(10);
}

/* Lets every thread that can go on do so, until none can. */
static void
run(void)
{
	unsigned steps;
	int progressed;
	int index;

	for (steps = 0;; steps++) {
		CHECK(steps < 1000);
		progressed = 0;
		for (index = 0; index < THREADS; index++) {
			if (exited[index] || held[index] ||
			    threads[index].state == THREAD_SLEEPING)
				continue;
			if (!in_kernel[index] &&
			    commands[index] == COMMAND_NONE)
				continue;
			hand_over(index + 1);
			progressed = 1;
		}
		if (!progressed)
			return;
	}
}

/* The scheduler and the HAL, as far as the linked sources reach them. */
hal_task_t hal_task_get_current(void) { return (hal_task_t)self; }
void *hal_task_get_private(hal_task_t task) { return (void *)task; }

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned index;

	for (index = 0; index < held_locks; index++)
		CHECK(locks[index] != lock);
	CHECK(held_locks < 8);
	locks[held_locks++] = lock;
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long flags)
{
	(void)flags;
	CHECK(held_locks != 0 && locks[held_locks - 1] == lock);
	held_locks--;
}

void
sched_wakeup(struct thread *thread)
{
	if (thread->state == THREAD_SLEEPING)
		thread->state = THREAD_RUNNABLE;
}

/* A thread in user mode enters the kernel and passes the return to user. */
void
sched_interrupt(struct thread *thread)
{
	int index;

	sched_wakeup(thread);
	index = thread_index(thread);
	if (index < 0 || thread == self || exited[index] || in_kernel[index])
		return;
	if (commands[index] == COMMAND_NONE)
		commands[index] = COMMAND_RETURN;
}

static void
sleep_until_woken(void)
{
	CHECK(side != 0);
	while (self->state == THREAD_SLEEPING)
		hand_over(0);
	self->state = THREAD_RUNNING;
}

void
sched_sleep_locked(uint64_t deadline, struct spinlock *lock)
{
	(void)deadline;
	self->state = THREAD_SLEEPING;
	spin_unlock_irqrestore(lock, 0);
	sleep_until_woken();
	(void)spin_lock_irqsave(lock);
}

void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	(void)deadline;
	self->state = THREAD_SLEEPING;
	spin_unlock_irqrestore(lock, 0);
	notify(argument);
	sleep_until_woken();
	(void)spin_lock_irqsave(lock);
}

/* A poll: the others run, and the thread goes on. */
void
sched_sleep(uint64_t deadline)
{
	(void)deadline;
	hand_over(0);
}

/* The exit of the current thread, then what the scheduler does after it. */
void
sched_exit_current(void)
{
	int index;

	index = thread_index(self);
	CHECK(index >= 0 && held_locks == 0);
	self->state = THREAD_EXITING;
	thread_sched_retired(self);
	exited[index] = 1;
	in_kernel[index] = 0;
	__atomic_store_n(&turn, 0, __ATOMIC_SEQ_CST);
	pthread_exit(NULL);
}

bool
hal_irq_disable(void)
{
	int were_on;

	were_on = interrupts_on;
	interrupts_on = 0;
	return were_on != 0;
}

void hal_irq_enable(void) { interrupts_on = 1; }

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("HAL fatal at %s:%d: %s (case %s)\n", file, line, message,
	    case_name);
	fflush(NULL);
	abort();
}

int
hal_task_set_single_step(hal_task_t task, int enable)
{
	int index;

	index = thread_index((const struct thread *)task);
	CHECK(index >= 0);
	stepping[index] = enable;
	return 0;
}

int
hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{
	(void)task;
	(void)points;
	(void)count;
	return 0;
}

void *kern_malloc(size_t size) { return calloc(1, size); }
void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *pointer) { free(pointer); }
void kern_logf(const char *format, ...) { (void)format; }
int vmspace_is_borrowed(struct vmspace *vm) { (void)vm; return 1; }

/* The calls whose only answer is that they succeeded. */
#define OK(name) __asm__(".globl " #name "\n" #name ": xor %eax, %eax\n ret\n")
OK(cwdinfo_release); OK(filedesc_destroy); OK(hal_task_destroy);
OK(kern_freeze_user_return); OK(robust_release_current);
OK(sched_accounting_kernel_enter); OK(sched_accounting_kernel_leave);
OK(sched_preempt_point); OK(sched_thread_remove); OK(sysv_ipc_process_exit);
OK(tty_detach_process); OK(vmspace_put); OK(waitq_wake_all);
OK(process_timer_cleanup); OK(sched_ticks); OK(kern_ms_to_ticks);
OK(vmspace_put_deferred); OK(hal_task_set_private);
struct vmspace kernel_vmspace;

/* A thread's way through what exec does to its siblings. */
static void
exec_retire_siblings(void)
{
	struct thread *other;
	unsigned long irq;

	for (;;) {
		irq = spin_lock_irqsave(&target.lock);
		for (other = target.threads; other != NULL;
		     other = other->proc_next) {
			if (other == self || other->state == THREAD_DEAD ||
			    other->state == THREAD_REAPING)
				continue;
			if (other->state != THREAD_ZOMBIE)
				other->terminate_requested = 1;
			break;
		}
		spin_unlock_irqrestore(&target.lock, irq);
		if (other == NULL)
			return;
		sched_interrupt(other);
		while (other->state != THREAD_ZOMBIE &&
		    other->state != THREAD_REAPING &&
		    other->state != THREAD_DEAD)
			sched_sleep(0);
		(void)thread_wait(other, NULL);
	}
}

static void *
thread_main(void *argument)
{
	enum command command;
	int index;

	self = argument;
	index = thread_index(self);
	side = index + 1;
	for (;;) {
		while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != side)
			usleep(10);
		command = commands[index];
		commands[index] = COMMAND_NONE;
		if (command == COMMAND_QUIT)
			break;
		in_kernel[index] = 1;
		if (command == COMMAND_EXEC)
			exec_retire_siblings();
		interrupts_on = 0;
		kernel_user_return_handler();
		CHECK(held_locks == 0);
		in_kernel[index] = 0;
		__atomic_store_n(&turn, 0, __ATOMIC_SEQ_CST);
	}
	__atomic_store_n(&turn, 0, __ATOMIC_SEQ_CST);
	return NULL;
}

/* A shell, a debugger, and a child of the shell with three threads. */
static void
begin(const char *name)
{
	struct process *process;
	int index;

	case_name = name;
	kern_memset(&shell, 0, sizeof(shell));
	kern_memset(&tracer, 0, sizeof(tracer));
	kern_memset(&target, 0, sizeof(target));
	kern_memset(&shell_thread, 0, sizeof(shell_thread));
	kern_memset(&tracer_thread, 0, sizeof(tracer_thread));
	kern_memset(threads, 0, sizeof(threads));
	shell.pid = 10;
	tracer.pid = 20;
	target.pid = TARGET_PID;
	shell.pgrp = 10;
	tracer.pgrp = 20;
	target.pgrp = TARGET_PID;
	shell.all_next = &tracer;
	tracer.all_next = &target;
	refcount_init(&user_cred.refs, 1000);
	user_cred.ruid = user_cred.euid = user_cred.suid = 1000;
	user_cred.rgid = user_cred.egid = user_cred.sgid = 100;
	for (process = &shell; process != NULL; process = process->all_next) {
		refcount_init(&process->refs, 1000);
		process->state = PROCESS_RUNNING;
		process->session = 10;
		process->cred = &user_cred;
		process->vmspace = &caller_vm;
	}
	target.vmspace = &target_vm;
	target.trace_signal = -1;
	target.parent = &shell;
	shell.children = &target;
	process_test_set_registry(&shell);
	shell_thread.proc = &shell;
	shell.threads = &shell_thread;
	tracer_thread.proc = &tracer;
	tracer.threads = &tracer_thread;
	target.threads = &threads[0];
	target.thread_count = THREADS;
	turn = 0;
	for (index = 0; index < THREADS; index++) {
		refcount_init(&threads[index].refs, 1000);
		threads[index].proc = &target;
		threads[index].tid = 300 + index;
		threads[index].state = THREAD_RUNNING;
		threads[index].task = (hal_task_t)&threads[index];
		if (index + 1 < THREADS)
			threads[index].proc_next = &threads[index + 1];
		commands[index] = COMMAND_NONE;
		in_kernel[index] = 0;
		held[index] = 0;
		exited[index] = 0;
		stepping[index] = 0;
		CHECK(pthread_create(&hosts[index], NULL, thread_main,
		    &threads[index]) == 0);
	}
	self = &shell_thread;
}

/* Ends a case: every thread is in user mode or gone. */
static void
end(void)
{
	int index;

	run();
	for (index = 0; index < THREADS; index++) {
		CHECK(!in_kernel[index]);
		if (!exited[index]) {
			commands[index] = COMMAND_QUIT;
			hand_over(index + 1);
		}
		CHECK(pthread_join(hosts[index], NULL) == 0);
	}
	CHECK(held_locks == 0);
	cases++;
}

/*
 * Sends as kill() does; a SIGSTOP from the kernel would be taken for the one
 * of an attach.
 */
static void
send(int signo)
{
	struct signal_info info;

	self = &shell_thread;
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_USER;
	info.pid = shell.pid;
	CHECK(signal_send_process_info(&target, signo, &info) == 0);
	run();
}

static int
trace(int number, int data)
{
	intptr_t result;
	int error;

	self = &tracer_thread;
	error = kern_ptrace(number, TARGET_PID,
	    number == PT_ATTACH ? 0 : 1, data, &result);
	self = &shell_thread;
	run();
	return error;
}

/* waitpid() with WNOHANG, by a thread of the parent or the tracer. */
static int
wait_for(struct thread *waiter, int options, int *status)
{
	pid_t pid;

	self = waiter;
	*status = 0;
	pid = process_waitpid(waiter->proc, TARGET_PID, status,
	    options | WNOHANG);
	self = &shell_thread;
	return pid;
}

/* The exit status a wait would report; the child is left to be waited for. */
static int
exit_status(struct thread *waiter)
{
	struct process_wait_event event;
	pid_t pid;
	int status;

	self = waiter;
	pid = process_wait_select_mask(waiter->proc, TARGET_PID, WNOHANG,
	    PROCESS_WAIT_EVENT_EXITED, &event);
	status = -1;
	if (pid == TARGET_PID) {
		status = event.status;
		process_wait_abort(&event);
	}
	self = &shell_thread;
	return status;
}

/* Every thread that is left is held in the stop, which is complete. */
static void
all_stopped(void)
{
	int index;

	CHECK(target.state == PROCESS_STOPPED);
	for (index = 0; index < THREADS; index++) {
		if (!exited[index]) {
			CHECK(in_kernel[index]);
			CHECK(threads[index].state == THREAD_SLEEPING);
		}
	}
}

/* Every thread that is left is back in user mode, and no stop remains. */
static void
all_running(void)
{
	int index;

	CHECK(target.state == PROCESS_RUNNING);
	CHECK(!target.stop_requested && !target.trace_stopped);
	for (index = 0; index < THREADS; index++) {
		if (!exited[index]) {
			CHECK(!in_kernel[index]);
			CHECK(commands[index] == COMMAND_NONE);
		}
	}
}

static void
all_gone(void)
{
	int index;

	for (index = 0; index < THREADS; index++)
		CHECK(exited[index]);
	CHECK(target.state == PROCESS_ZOMBIE);
}

/* The stop of signo is reported once to the waiter. */
static void
reports_stop(struct thread *waiter, int signo)
{
	int status;

	CHECK(wait_for(waiter, WUNTRACED, &status) == TARGET_PID);
	CHECK(status == ((signo << 8) | 0x7f));
	CHECK(wait_for(waiter, WUNTRACED, &status) == 0);
}

static void
reports_continue(void)
{
	int status;

	CHECK(wait_for(&shell_thread, WUNTRACED | WCONTINUED, &status) ==
	    TARGET_PID);
	CHECK(status == 0xffff);
	CHECK(wait_for(&shell_thread, WUNTRACED | WCONTINUED, &status) == 0);
}

static void
test_job_control(void)
{
	static const int stops[] = { SIGTSTP, SIGSTOP, SIGTTIN, SIGTTOU };
	unsigned round;
	unsigned index;
	int status;

	begin("job stop and continue");
	for (round = 0; round < 3; round++) {
		for (index = 0; index < 4; index++) {
			send(stops[index]);
			all_stopped();
			reports_stop(&shell_thread, stops[index]);
			send(SIGCONT);
			all_running();
			reports_continue();
		}
	}
	end();

	begin("a second stop signal while stopped");
	send(SIGSTOP);
	all_stopped();
	reports_stop(&shell_thread, SIGSTOP);
	send(SIGTSTP);
	all_stopped();
	CHECK(wait_for(&shell_thread, WUNTRACED, &status) == 0);
	send(SIGCONT);
	all_running();
	reports_continue();
	end();

	begin("an ignored stop signal");
	target.signal_actions[SIGTSTP].handler = (uintptr_t)SIG_IGN;
	send(SIGTSTP);
	all_running();
	CHECK(wait_for(&shell_thread, WUNTRACED, &status) == 0);
	end();

	begin("continue before the threads arrive");
	held[0] = held[1] = held[2] = 1;
	send(SIGTSTP);
	send(SIGCONT);
	held[0] = held[1] = held[2] = 0;
	run();
	all_running();
	CHECK(wait_for(&shell_thread, WUNTRACED | WCONTINUED, &status) == 0);
	end();

	begin("kill during a job stop");
	send(SIGSTOP);
	all_stopped();
	send(SIGKILL);
	all_gone();
	CHECK(exit_status(&shell_thread) == SIGKILL);
	end();

	begin("exec retires threads while a stop is under way");
	held[0] = 1;
	commands[0] = COMMAND_EXEC;
	send(SIGSTOP);
	CHECK(target.state == PROCESS_RUNNING && target.stop_requested);
	held[0] = 0;
	run();
	CHECK(exited[1] && exited[2] && !exited[0]);
	all_stopped();
	reports_stop(&shell_thread, SIGSTOP);
	send(SIGCONT);
	all_running();
	reports_continue();
	end();
}

/* Attaches and takes the report of the attach's stop. */
static void
attach(void)
{
	CHECK(trace(PT_ATTACH, 0) == 0);
	all_stopped();
	reports_stop(&tracer_thread, SIGSTOP);
}

static void
test_tracing(void)
{
	struct signal_info info;
	int recorded;
	int status;

	begin("attach, continue, signals offered to the tracer");
	attach();
	CHECK(wait_for(&shell_thread, WUNTRACED, &status) == 0);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	send(SIGTERM);
	all_stopped();
	reports_stop(&tracer_thread, SIGTERM);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	send(SIGTSTP);
	all_stopped();
	reports_stop(&tracer_thread, SIGTSTP);
	/* Passed on, it stops the process, which the tracer sees as well. */
	CHECK(trace(PT_CONTINUE, SIGTSTP) == 0);
	all_stopped();
	reports_stop(&tracer_thread, SIGTSTP);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	send(SIGTERM);
	CHECK(trace(PT_CONTINUE, SIGTERM) == 0);
	all_gone();
	CHECK(exit_status(&tracer_thread) == SIGTERM);
	end();

	/* A SIGCONT ends a tracer's stop as it ends any other. */
	begin("SIGCONT on a process held for its tracer");
	attach();
	send(SIGCONT);
	all_running();
	CHECK(wait_for(&tracer_thread, WUNTRACED, &status) == 0);
	CHECK(trace(PT_CONTINUE, 0) == EBUSY);
	send(SIGTERM);
	all_stopped();
	reports_stop(&tracer_thread, SIGTERM);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	end();

	begin("single step");
	attach();
	recorded = target.trace_thread - 300;
	CHECK(recorded >= 0 && recorded < THREADS);
	CHECK(trace(PT_STEP, 0) == 0);
	all_running();
	CHECK(stepping[recorded] == 1);
	/* The step's trap. */
	kern_memset(&info, 0, sizeof(info));
	info.code = TRAP_TRACE;
	CHECK(signal_send_thread_info(&threads[recorded], SIGTRAP, &info) == 0);
	run();
	all_stopped();
	CHECK(target.trace_thread == 300 + recorded);
	CHECK(target.trace_stop_kind == PTRACE_STOP_STEP);
	reports_stop(&tracer_thread, SIGTRAP);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	CHECK(stepping[recorded] == 0);
	end();

	begin("detach, then job control by the parent");
	attach();
	CHECK(trace(PT_DETACH, 0) == 0);
	all_running();
	CHECK(!target.traced && target.parent == &shell);
	send(SIGTSTP);
	all_stopped();
	reports_stop(&shell_thread, SIGTSTP);
	send(SIGCONT);
	all_running();
	reports_continue();
	end();

	begin("detach at a signal's stop");
	attach();
	CHECK(trace(PT_CONTINUE, 0) == 0);
	send(SIGTERM);
	all_stopped();
	reports_stop(&tracer_thread, SIGTERM);
	CHECK(trace(PT_DETACH, 0) == 0);
	all_running();
	end();

	begin("kill while held for the tracer");
	attach();
	send(SIGKILL);
	all_gone();
	CHECK(exit_status(&tracer_thread) == SIGKILL);
	end();

	begin("PT_KILL");
	attach();
	CHECK(trace(PT_KILL, 0) == 0);
	all_gone();
	CHECK(exit_status(&tracer_thread) == SIGKILL);
	end();

	begin("exec retires the thread whose trace stop is under way");
	attach();
	CHECK(trace(PT_CONTINUE, 0) == 0);
	held[0] = 1;
	commands[0] = COMMAND_EXEC;
	send(SIGTERM);
	CHECK(target.trace_stopped && target.trace_thread != 300);
	CHECK(target.state == PROCESS_RUNNING);
	held[0] = 0;
	run();
	CHECK(exited[1] && exited[2] && !exited[0]);
	all_stopped();
	reports_stop(&tracer_thread, SIGTERM);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	/* The next stop has a record of its own. */
	send(SIGTERM);
	all_stopped();
	CHECK(target.trace_thread == 300);
	reports_stop(&tracer_thread, SIGTERM);
	CHECK(trace(PT_CONTINUE, 0) == 0);
	all_running();
	end();
}

int
main(void)
{
	test_job_control();
	test_tracing();
	printf("stop-cycle-host-test: PASS (%u cases)\n", cases);
	return 0;
}
