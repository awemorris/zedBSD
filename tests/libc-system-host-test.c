/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests system() of libc over the host's C library.
 *
 * The functions are cut out of src/libc/stdlib-extra.c, and the hooks fork()
 * runs out of src/libc/pthread.c, by the shell script beside this file, and
 * included here; system() is zed_system(), and test_fork() is the C library's
 * fork() around the hooks.  Every case runs in a
 * process of its own, in a process group of its own, so that a command may
 * signal its whole group and a case starts with the default signal actions.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The wait status of a shell that ran "exit 3". */
#define EXITED_THREE (3 << 8)

/*
 * Keeps AddressSanitizer out of the functions that run after a cancellation
 * has unwound the stack: the C library unwinds with a jump the sanitizer does
 * not see, so it takes the frames left behind for live ones.  They also write
 * nothing to their own stack through a call the sanitizer checks.
 */
#define AFTER_UNWIND __attribute__((no_sanitize_address))

/* How often the case with a reaping SIGCHLD handler runs its command. */
#define REAP_ROUNDS 200

/* How often the case with a fork at any moment of a command forks. */
#define FORK_ROUNDS 300

static pid_t test_fork(void);
static int test_sigaction(int signo, const struct sigaction *action, struct sigaction *old_action);

/* Makes every sigaction() of system() slow, so that a fork falls between two of them, for one case. */
static int sigaction_slow;

/* Makes the next fork() of system() fail, for one case. */
static int fork_fails;

/* Sends itself SIGINT in the child of every fork, after the hooks, for one case. */
static int fork_interrupts;

/*
 * What the fork hooks use of the threads library.  Only the cases about the
 * order of the hooks register a fork handler, and the rest is only there to be
 * written.
 */
struct atfork_handler {
	void (*prepare)(void);
	void (*parent)(void);
	void (*child)(void);
};
struct pthread_tcb {
	pthread_t tid;
	struct pthread_tcb *next;
	struct pthread_tcb *detached_next;
	unsigned detached;
};
static struct atfork_handler atfork_handlers[2];
static unsigned atfork_count;
static unsigned atfork_active_count;
static unsigned atfork_heap_held;
static volatile uint32_t threads_created;
static volatile uint32_t atfork_lock;
static volatile uint32_t registry_lock;
static volatile uint32_t heap_lock;
static volatile uint32_t environment_lock;
static volatile uint32_t key_lock;
static volatile uint32_t threads_created = 1U;
static uint32_t atfork_heap_held;
static volatile uint32_t detached_lock;
static volatile uint32_t detached_generation;
static unsigned detached_reaper_started;
static pthread_t detached_reaper_tid;
static struct pthread_tcb *detached_head;
static struct pthread_tcb *tcb_list;
extern void __stdio_fork_child(void) __attribute__((weak));
static void __account_fork_lock(void) { }
static void __account_fork_unlock(void) { }
static void __utmpx_fork_lock(void) { }
static void __utmpx_fork_unlock(void) { }
static void __syslog_fork_lock(void) { }
static void __syslog_fork_unlock(void) { }

#define KERN_SYS_thread_self 0
#define call(number, a, b, c, d, e, f) 0
#define ensure_main() ((void)0)
#define self_tcb() ((struct pthread_tcb *)NULL)
#define RTLD_CALL(name) loader_##name

static void loader_fork_prepare(void);
static void loader_fork_parent(void);
static void loader_fork_child(void);
static void word_lock(volatile uint32_t *word);
static void word_unlock(volatile uint32_t *word);
void __pthread_fork_prepare(void);
void __pthread_fork_parent(void);
void __pthread_fork_child(void);

#define system zed_system
#define fork test_fork
#define sigaction(signo, action, old_action) test_sigaction(signo, action, old_action)
#include FUNCTIONS_INC
#undef fork
#undef sigaction
#undef system

/* How many checks of the running case have failed. */
static int failures;

/* How many signals the handlers of the cases have taken. */
static volatile sig_atomic_t signals_taken;

/* Makes the threads that run commands disable their own cancellation. */
static int callers_disable_cancel;

/* What the handler that forks got from its fork: the child, or 0 in the child. */
static volatile pid_t handler_child = -1;

/* The path of this program, which a command runs to look at its own mask. */
static const char *self_path;

/* One command another thread runs, and what system() answered. */
struct caller {
	const char *command;
	pthread_t thread;
	int status;
	sigset_t mask_at_end;
	int child_blocked;
};

static int parent_blocks_child(void);
static void check(int holds, const char *what);
static void count_signal(int signo);
static void report_signal(int signo);
static void reap_any(int signo);
static void set_action(int signo, void (*handler)(int));
static void check_action(int signo, void (*handler)(int), const char *what);
static void check_no_child(const char *what);
static void pause_milliseconds(long milliseconds);
static void note_mask(void *argument);
static void *call_system(void *argument);
static void start_caller(struct caller *caller, const char *command);
static void wait_until_running(unsigned count);
static void run_case(const char *name, void (*body)(void), int *bad);
static void case_null(void);
static void case_group_signals(void);
static void case_reaping_handler(void);
static void case_dispositions(void);
static void case_blocked_child(void);
static void case_two_threads_first_leaves_last(void);
static void case_two_threads_first_leaves_first(void);
static void case_interrupted_wait(void);
static void case_fork_failure(void);
static void case_child_ignored(void);
static void case_cancelled(void);
static void case_cancelled_when_shell_ends(void);
static void case_cancel_disabled(void);
static void case_other_thread_forks(void);
static void case_fork_at_any_moment(void);
static void case_interrupted_child(void);
static void case_handler_forks(void);
static void case_handler_set_meanwhile(void);
static void case_loader_lock_released_first(void);
static void case_loader_lock_inside_handlers(void);
static void fork_in_handler(int signo);
static void own_action_body(void);
static void *call_system_often(void *argument);
static pid_t start_forked(void (*body)(void));
static int wait_forked(pid_t child);
static void forked_body(void);

/*
 * Runs every case.  With "--blocked" it instead exits with 1 when SIGCHLD is
 * blocked in it, and with "--parent-blocks" with 0 when SIGCHLD is blocked
 * in its parent.
 */
int
main(
	int argc,
	char **argv)
{
	sigset_t mask;
	int blocked;
	int differs;
	int bad;

	/* The exit status says whether a command got SIGCHLD blocked. */
	if (argc == 2) {
		differs = strcmp(argv[1], "--blocked");
		if (differs == 0) {
			sigprocmask(SIG_BLOCK, NULL, &mask);
			blocked = sigismember(&mask, SIGCHLD);
			return blocked;
		}

		/* The parent is the process whose system() runs this program. */
		differs = strcmp(argv[1], "--parent-blocks");
		if (differs == 0) {
			blocked = parent_blocks_child();
			return !blocked;
		}
	}

	/* Each case reports its own failures. */
	self_path = argv[0];
	bad = 0;
	run_case("null command", case_null, &bad);
	run_case("signals to the process group", case_group_signals, &bad);
	run_case("SIGCHLD handler that reaps", case_reaping_handler, &bad);
	run_case("caller's actions", case_dispositions, &bad);
	run_case("caller's mask", case_blocked_child, &bad);
	run_case("two threads, the first leaves last", case_two_threads_first_leaves_last, &bad);
	run_case("two threads, the first leaves first", case_two_threads_first_leaves_first, &bad);
	run_case("interrupted wait", case_interrupted_wait, &bad);
	run_case("fork failure", case_fork_failure, &bad);
	run_case("SIGCHLD ignored", case_child_ignored, &bad);
	run_case("cancellation at an interrupted wait", case_cancelled, &bad);
	run_case("cancellation when the shell ends", case_cancelled_when_shell_ends, &bad);
	run_case("cancellation disabled", case_cancel_disabled, &bad);
	run_case("fork while another thread's command runs", case_other_thread_forks, &bad);
	run_case("fork at any moment of another thread's command", case_fork_at_any_moment, &bad);
	run_case("SIGINT in the shell's process before it is the shell", case_interrupted_child, &bad);
	run_case("fork in a handler during the wait", case_handler_forks, &bad);
	run_case("action set while a command runs", case_handler_set_meanwhile, &bad);
	run_case("loader released before the child handlers", case_loader_lock_released_first, &bad);
	run_case("loader held inside the parent's handlers", case_loader_lock_inside_handlers, &bad);

	/* Reports the whole run. */
	return bad;
}

/* The sigaction() system() calls, which one case makes slow. */
static int
test_sigaction(
	int signo,
	const struct sigaction *action,
	struct sigaction *old_action)
{
	int result;

	result = sigaction(signo, action, old_action);
	if (sigaction_slow)
		pause_milliseconds(1);
	return result;
}

/* The hooks and handlers that ran in the forking process, one letter each, in their order. */
static char fork_order[16];

/* Notes one of them; a fork without a handler leaves the record alone. */
static void
note_fork_step(
	char letter)
{
	size_t length;

	length = strlen(fork_order);
	if (atfork_count == 0 || length + 1 >= sizeof(fork_order))
		return;
	fork_order[length] = letter;
}

/* Stands in for the loader's fork hooks, and counts the calls in the child. */
static void
loader_fork_prepare(
	void)
{
	note_fork_step('L');
}

static void
loader_fork_parent(
	void)
{
	note_fork_step('U');
}

/* How many steps of the child have been taken, and at which step the loader and the handler ran. */
static int child_steps;
static int child_loader_step;
static int child_handler_step;

/* Notes when the loader was told it is in the child. */
static void
loader_fork_child(
	void)
{
	child_steps++;
	child_loader_step = child_steps;
}

/*
 * Takes a lock of the threads library as the library does: 1 is held, 2 is
 * held with a thread that may sleep on it.
 */
static void
word_lock(
	volatile uint32_t *word)
{
	uint32_t expected;

	/* Takes a free lock at once. */
	expected = 0;
	if (__atomic_compare_exchange_n(word, &expected, 1U, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;

	/* Sleeps until the holder wakes it, and takes the lock as one others may sleep on. */
	while (__atomic_exchange_n(word, 2U, __ATOMIC_ACQUIRE) != 0)
		(void)syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, 2U, NULL, NULL, 0);
}

/* Releases a lock of the threads library, waking a thread that may sleep on it. */
static void
word_unlock(
	volatile uint32_t *word)
{
	if (__atomic_exchange_n(word, 0U, __ATOMIC_RELEASE) == 2U)
		(void)syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

/* The fork() system() calls: the real one between the hooks.  One case makes it fail. */
static pid_t
test_fork(
	void)
{
	pid_t child;
	int error;

	__pthread_fork_prepare();

	/* Fails as a process table that is full would. */
	if (fork_fails) {
		__pthread_fork_parent();
		errno = EAGAIN;
		return -1;
	}

	/* The child runs its own hook. */
	child = fork();
	if (child == 0) {
		__pthread_fork_child();
		if (fork_interrupts)
			raise(SIGINT);
		return 0;
	}

	/* The parent. */
	error = errno;
	__pthread_fork_parent();
	errno = error;
	return child;
}

/* Whether the main thread of the parent has SIGCHLD blocked, from /proc. */
static int
parent_blocks_child(
	void)
{
	char path[64];
	char line[256];
	unsigned long long mask;
	FILE *status;
	char *read_line;
	int fields;

	/* Opens the parent's status. */
	snprintf(path, sizeof(path), "/proc/%ld/status", (long)getppid());
	status = fopen(path, "r");
	if (status == NULL)
		return 0;

	/* Finds the blocked mask, whose bit 0 is signal 1. */
	mask = 0;
	for (;;) {
		read_line = fgets(line, sizeof(line), status);
		if (read_line == NULL)
			break;

		/* Stops at the line that holds it. */
		fields = sscanf(line, "SigBlk: %llx", &mask);
		if (fields == 1)
			break;
	}

	fclose(status);
	return (int)((mask >> (SIGCHLD - 1)) & 1U);
}

/* Records one failed check. */
static void
check(
	int holds,
	const char *what)
{
	/* Names what did not hold. */
	if (!holds) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Counts a signal. */
static void
count_signal(
	int signo)
{
	(void)signo;
	signals_taken++;
}

/* Writes a byte to descriptor 9, which one case reads. */
static void
report_signal(
	int signo)
{
	ssize_t written;

	(void)signo;
	written = write(9, "!", 1);
	(void)written;
}

/* Reaps whatever child has ended, as a program's SIGCHLD handler may. */
static void
reap_any(
	int signo)
{
	int saved_errno;
	pid_t reaped;

	(void)signo;
	saved_errno = errno;

	/* Takes every ended child. */
	for (;;) {
		reaped = waitpid(-1, NULL, WNOHANG);
		if (reaped <= 0)
			break;
	}

	errno = saved_errno;
}

/* Sets a signal's action, without SA_RESTART. */
static void
set_action(
	int signo,
	void (*handler)(int))
{
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	action.sa_handler = handler;
	sigemptyset(&action.sa_mask);
	sigaction(signo, &action, NULL);
}

/* Checks that a signal has the given action. */
static void
check_action(
	int signo,
	void (*handler)(int),
	const char *what)
{
	struct sigaction action;

	sigaction(signo, NULL, &action);
	check(action.sa_handler == handler, what);
}

/* Checks that no child of the case is left, running or ended. */
static void
check_no_child(
	const char *what)
{
	pid_t reaped;

	errno = 0;
	reaped = waitpid(-1, NULL, WNOHANG);
	check(reaped == -1 && errno == ECHILD, what);
}

/* Sleeps for some milliseconds. */
static void
pause_milliseconds(
	long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

/* Notes whether the thread ends, cancelled or not, with SIGCHLD blocked. */
static AFTER_UNWIND void
note_mask(
	void *argument)
{
	struct caller *caller;

	caller = argument;
	pthread_sigmask(SIG_BLOCK, NULL, &caller->mask_at_end);
	caller->child_blocked = sigismember(&caller->mask_at_end, SIGCHLD);
}

/* The body of a thread that runs one command. */
static AFTER_UNWIND void *
call_system(
	void *argument)
{
	struct caller *caller;

	caller = argument;
	if (callers_disable_cancel)
		pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);

	/* The mask is looked at however the thread ends. */
	pthread_cleanup_push(note_mask, caller);
	caller->status = zed_system(caller->command);
	pthread_cleanup_pop(1);

	return NULL;
}

/* Starts a thread that runs a command. */
static void
start_caller(
	struct caller *caller,
	const char *command)
{
	int error;

	caller->command = command;
	caller->status = -1;
	caller->child_blocked = -1;
	error = pthread_create(&caller->thread, NULL, call_system, caller);
	check(error == 0, "pthread_create");
}

/* Waits, for a few seconds at most, until so many commands are running. */
static void
wait_until_running(
	unsigned count)
{
	unsigned running;
	int round;

	/* The count is system()'s own. */
	for (round = 0; round < 500; round++) {
		running = __atomic_load_n(&system_running, __ATOMIC_ACQUIRE);
		if (running == count)
			return;
		pause_milliseconds(10);
	}

	check(0, "the commands did not start");
}

/* Runs one case in a process and a process group of its own. */
static void
run_case(
	const char *name,
	void (*body)(void),
	int *bad)
{
	struct rlimit no_core;
	struct rlimit processor;
	pid_t child;
	pid_t reaped;
	int status;
	int error;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("FAIL: cannot start %s\n", name);
		*bad = 1;
		return;
	}

	/* The case's own process. */
	if (child == 0) {
		/* Without its own group a command would signal the test's caller. */
		error = setpgid(0, 0);
		if (error != 0)
			_exit(2);

		/* A command that dies of SIGQUIT leaves no core file. */
		no_core.rlim_cur = 0;
		no_core.rlim_max = 0;
		setrlimit(RLIMIT_CORE, &no_core);

		/* A process that waits for a lock for ever is killed, whatever it blocks. */
		processor.rlim_cur = 20;
		processor.rlim_max = 20;
		setrlimit(RLIMIT_CPU, &processor);
		set_action(SIGINT, SIG_DFL);
		set_action(SIGQUIT, SIG_DFL);

		body();
		fflush(stdout);
		_exit(failures != 0);
	}

	/* A case that was killed by a signal failed as well. */
	reaped = waitpid(child, &status, 0);
	if (reaped != child || status != 0) {
		printf("FAIL: case '%s' (wait status %d)\n", name, status);
		*bad = 1;
		return;
	}

	printf("ok: %s\n", name);
}

/* A null command answers and touches no signal. */
static void
case_null(
	void)
{
	int answer;

	set_action(SIGINT, count_signal);
	answer = zed_system(NULL);
	check(answer == 1, "a null command reports the shell");
	check_action(SIGINT, count_signal, "a null command leaves SIGINT");
	check_action(SIGQUIT, SIG_DFL, "a null command leaves SIGQUIT");
}

/* A command that signals its process group does not end the caller. */
static void
case_group_signals(
	void)
{
	int status;

	/* The shell is in the group, so the signal ends it. */
	status = zed_system("kill -INT 0; exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "the shell dies of SIGINT");
	check_action(SIGINT, SIG_DFL, "SIGINT is put back");

	/* The same with SIGQUIT. */
	status = zed_system("kill -QUIT 0; exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGQUIT, "the shell dies of SIGQUIT");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back");
	check_no_child("no child is left");
}

/* A SIGCHLD handler that reaps any child does not take the shell's status. */
static void
case_reaping_handler(
	void)
{
	int status;
	int round;

	set_action(SIGCHLD, reap_any);

	/* The race needs many rounds to show. */
	for (round = 0; round < REAP_ROUNDS; round++) {
		status = zed_system("exit 3");
		if (status != EXITED_THREE) {
			check(0, "the status of exit 3 is 768");
			break;
		}
	}
}

/* The shell keeps an ignored signal ignored and gets the default otherwise. */
static void
case_dispositions(
	void)
{
	int status;

	/* Ignored by the caller: ignored by the shell, which goes on. */
	set_action(SIGINT, SIG_IGN);
	set_action(SIGQUIT, SIG_IGN);
	status = zed_system("kill -INT $$; kill -QUIT $$; exit 3");
	check(status == EXITED_THREE, "ignored signals stay ignored in the shell");
	check_action(SIGINT, SIG_IGN, "an ignored SIGINT is put back");
	check_action(SIGQUIT, SIG_IGN, "an ignored SIGQUIT is put back");

	/* Handled by the caller: the default in the shell. */
	set_action(SIGINT, count_signal);
	set_action(SIGQUIT, count_signal);
	status = zed_system("kill -INT $$; exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "a handled SIGINT is the default in the shell");
	status = zed_system("kill -QUIT $$; exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGQUIT, "a handled SIGQUIT is the default in the shell");
	check_action(SIGINT, count_signal, "the SIGINT handler is put back");
	check_action(SIGQUIT, count_signal, "the SIGQUIT handler is put back");
	check(signals_taken == 0, "no handler of the caller ran");

	/* The default in the caller: the default in the shell. */
	set_action(SIGINT, SIG_DFL);
	set_action(SIGQUIT, SIG_DFL);
	status = zed_system("kill -INT $$; exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "a default SIGINT is the default in the shell");
	check_action(SIGINT, SIG_DFL, "a default SIGINT is put back");
	check_action(SIGQUIT, SIG_DFL, "a default SIGQUIT is put back");
}

/* The caller's mask reaches the shell and is the caller's again afterwards. */
static void
case_blocked_child(
	void)
{
	char command[4096];
	char parent_command[4096];
	sigset_t blocked;
	sigset_t now;
	int status;

	/* A program run by the shell finds SIGCHLD as the caller had it. */
	snprintf(command, sizeof(command), "exec '%s' --blocked", self_path);
	status = zed_system(command);
	check(status == 0, "an unblocked SIGCHLD is unblocked in the shell");
	sigprocmask(SIG_BLOCK, NULL, &now);
	check(!sigismember(&now, SIGCHLD), "SIGCHLD is unblocked afterwards");

	/* The caller blocks it for as long as the command runs. */
	snprintf(parent_command, sizeof(parent_command), "exec '%s' --parent-blocks", self_path);
	status = zed_system(parent_command);
	check(status == 0, "SIGCHLD is blocked in the caller while the command runs");

	/* The same when the caller had blocked it. */
	sigemptyset(&blocked);
	sigaddset(&blocked, SIGCHLD);
	sigprocmask(SIG_BLOCK, &blocked, NULL);
	status = zed_system(command);
	check(status == 1 << 8, "a blocked SIGCHLD stays blocked in the shell");
	sigprocmask(SIG_BLOCK, NULL, &now);
	check(sigismember(&now, SIGCHLD), "SIGCHLD stays blocked afterwards");
}

/* The later command ends first: the signals stay ignored for the earlier one. */
static void
case_two_threads_first_leaves_last(
	void)
{
	struct caller first;
	struct caller second;
	int release[2];
	int result;
	ssize_t written;

	set_action(SIGINT, count_signal);
	result = pipe(release);
	check(result == 0, "pipe");
	dup2(release[0], 9);
	fcntl(release[1], F_SETFD, FD_CLOEXEC);

	/* The first command waits for a line; the second ends at once. */
	start_caller(&first, "read line <&9; exit 3");
	wait_until_running(1);
	start_caller(&second, "exit 3");
	pthread_join(second.thread, NULL);
	check(second.status == EXITED_THREE, "the second command's status");
	check_action(SIGINT, SIG_IGN, "SIGINT stays ignored while a command runs");

	/* The first ends and puts the handler back. */
	written = write(release[1], "\n", 1);
	check(written == 1, "release");
	pthread_join(first.thread, NULL);
	check(first.status == EXITED_THREE, "the first command's status");
	check_action(SIGINT, count_signal, "SIGINT is put back after the last command");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after the last command");
}

/* The earlier command ends first: the later one keeps the signals ignored. */
static void
case_two_threads_first_leaves_first(
	void)
{
	struct caller first;
	struct caller second;
	int first_release[2];
	int second_release[2];
	int result;
	ssize_t written;

	set_action(SIGINT, count_signal);
	result = pipe(first_release);
	check(result == 0, "pipe");
	result = pipe(second_release);
	check(result == 0, "pipe");
	dup2(first_release[0], 8);
	dup2(second_release[0], 9);
	fcntl(first_release[1], F_SETFD, FD_CLOEXEC);
	fcntl(second_release[1], F_SETFD, FD_CLOEXEC);

	/* Both commands wait for a line. */
	start_caller(&first, "read line <&8; exit 3");
	wait_until_running(1);
	start_caller(&second, "read line <&9; exit 3");
	wait_until_running(2);

	/* The first, which saved the actions, leaves while the second runs. */
	written = write(first_release[1], "\n", 1);
	check(written == 1, "release the first");
	pthread_join(first.thread, NULL);
	check(first.status == EXITED_THREE, "the first command's status");
	check_action(SIGINT, SIG_IGN, "SIGINT stays ignored for the second command");

	/* The second puts back what the first saved. */
	written = write(second_release[1], "\n", 1);
	check(written == 1, "release the second");
	pthread_join(second.thread, NULL);
	check(second.status == EXITED_THREE, "the second command's status");
	check_action(SIGINT, count_signal, "SIGINT is put back after the last command");
}

/* A caught signal that interrupts the wait does not lose the status. */
static void
case_interrupted_wait(
	void)
{
	struct itimerval timer;
	int status;

	set_action(SIGALRM, count_signal);
	memset(&timer, 0, sizeof(timer));
	timer.it_value.tv_usec = 10000;
	timer.it_interval.tv_usec = 10000;
	setitimer(ITIMER_REAL, &timer, NULL);
	status = zed_system("sleep 0.3; exit 3");
	memset(&timer, 0, sizeof(timer));
	setitimer(ITIMER_REAL, &timer, NULL);
	check(status == EXITED_THREE, "the status after interrupted waits");
	check(signals_taken > 0, "the wait was interrupted");
}

/* A fork that fails is reported and leaves the signals and the mask. */
static void
case_fork_failure(
	void)
{
	sigset_t now;
	int old_state;
	int status;

	set_action(SIGINT, count_signal);
	fork_fails = 1;
	errno = 0;
	status = zed_system("exit 3");
	check(status == -1 && errno == EAGAIN, "a failed fork is -1 with EAGAIN");
	check_action(SIGINT, count_signal, "SIGINT is put back after a failed fork");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after a failed fork");
	sigprocmask(SIG_BLOCK, NULL, &now);
	check(!sigismember(&now, SIGCHLD), "the mask is put back after a failed fork");
	pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old_state);
	check(old_state == PTHREAD_CANCEL_ENABLE, "cancellation is enabled again");
}

/* A process that ignores SIGCHLD has no status to report. */
static void
case_child_ignored(
	void)
{
	int status;

	set_action(SIGCHLD, SIG_IGN);
	errno = 0;
	status = zed_system("exit 3");
	check(status == -1 && errno == ECHILD, "an ignored SIGCHLD is -1 with ECHILD");
	check_action(SIGINT, SIG_DFL, "SIGINT is put back after ECHILD");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after ECHILD");
}

/*
 * A cancellation that is pending when a caught signal interrupts the wait is
 * taken there: the shell is killed and the signals are put back.
 */
static void
case_cancelled(
	void)
{
	struct caller caller;
	struct timespec limit;
	void *value;
	int error;
	int round;

	set_action(SIGINT, count_signal);
	set_action(SIGUSR1, count_signal);
	start_caller(&caller, "exec sleep 30");
	wait_until_running(1);
	pause_milliseconds(100);
	pthread_cancel(caller.thread);

	/* Interrupts the wait until the thread has ended. */
	value = NULL;
	error = ETIMEDOUT;
	for (round = 0; round < 500; round++) {
		pthread_kill(caller.thread, SIGUSR1);
		clock_gettime(CLOCK_REALTIME, &limit);
		limit.tv_nsec += 10000000L;
		if (limit.tv_nsec >= 1000000000L) {
			limit.tv_nsec -= 1000000000L;
			limit.tv_sec++;
		}
		error = pthread_timedjoin_np(caller.thread, &value, &limit);
		if (error != ETIMEDOUT)
			break;
	}

	check(error == 0 && value == PTHREAD_CANCELED, "the thread ends as cancelled");
	check(caller.child_blocked == 0, "the mask is put back after a cancellation");
	check_action(SIGINT, count_signal, "SIGINT is put back after a cancellation");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after a cancellation");
	check_no_child("the shell of a cancelled call is reaped");
}

/* A cancellation that does not interrupt the wait is taken when the shell ends. */
static void
case_cancelled_when_shell_ends(
	void)
{
	struct caller caller;
	char line[8];
	void *value;
	int finished[2];
	int result;
	ssize_t length;

	set_action(SIGINT, count_signal);
	result = pipe(finished);
	check(result == 0, "pipe");
	dup2(finished[1], 9);
	fcntl(finished[0], F_SETFL, O_NONBLOCK);

	/* The shell says that it came to its end. */
	start_caller(&caller, "sleep 0.5; echo done >&9");
	wait_until_running(1);
	pause_milliseconds(100);
	pthread_cancel(caller.thread);
	value = NULL;
	pthread_join(caller.thread, &value);

	check(value == PTHREAD_CANCELED, "the thread ends as cancelled when the shell ends");
	check(caller.status == -1, "system() does not return to a cancelled thread");
	length = read(finished[0], line, sizeof(line));
	check(length == 5, "the shell ran to its end");
	check(caller.child_blocked == 0, "the mask is put back when the shell ends");
	check_action(SIGINT, count_signal, "SIGINT is put back when the shell ends");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back when the shell ends");
	check_no_child("the ended shell is reaped");
}

/* A thread that disabled its cancellation gets the status. */
static void
case_cancel_disabled(
	void)
{
	struct caller caller;
	void *value;

	set_action(SIGINT, count_signal);
	callers_disable_cancel = 1;
	start_caller(&caller, "sleep 0.5; exit 3");
	wait_until_running(1);
	pause_milliseconds(100);
	pthread_cancel(caller.thread);
	value = PTHREAD_CANCELED;
	pthread_join(caller.thread, &value);

	check(value == NULL, "the thread is not cancelled");
	check(caller.status == EXITED_THREE, "the status reaches a thread that disabled cancellation");
	check(caller.child_blocked == 0, "the mask is put back with cancellation disabled");
	check_action(SIGINT, count_signal, "SIGINT is put back with cancellation disabled");
	check_no_child("the shell is reaped with cancellation disabled");
}

/* Starts a process with the C library's fork; its body ends it by returning. */
static pid_t
start_forked(
	void (*body)(void))
{
	pid_t child;

	fflush(stdout);
	child = test_fork();
	check(child >= 0, "fork");
	if (child != 0)
		return child;

	/* A process that hangs is ended by the alarm. */
	failures = 0;
	alarm(10);
	body();
	fflush(stdout);
	_exit(failures != 0);
}

/* Waits for a process of start_forked() and returns its wait status. */
static int
wait_forked(
	pid_t child)
{
	pid_t reaped;
	int status;

	status = -1;
	reaped = waitpid(child, &status, 0);
	check(reaped == child, "the forked process is reaped");
	return status;
}

/* What a process forked beside a running command finds, and what its own system() leaves. */
static void
forked_body(
	void)
{
	int status;

	/* The command is not this process's, so nothing is ignored for it. */
	check_action(SIGINT, count_signal, "SIGINT has the caller's action in the forked process");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT has the caller's action in the forked process");

	/* A command of its own runs and puts the actions back. */
	status = zed_system("exit 3");
	check(status == EXITED_THREE, "a command of the forked process runs");
	check_action(SIGINT, count_signal, "SIGINT is put back in the forked process");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back in the forked process");
}

/* A process forked while another thread's command runs is not in a system(). */
static void
case_other_thread_forks(
	void)
{
	struct caller caller;
	pid_t child;
	int release[2];
	int result;
	int status;
	ssize_t written;

	set_action(SIGINT, count_signal);
	result = pipe(release);
	check(result == 0, "pipe");
	dup2(release[0], 9);
	fcntl(release[1], F_SETFD, FD_CLOEXEC);

	/* Forks while the command waits for a line. */
	start_caller(&caller, "read line <&9; exit 3");
	wait_until_running(1);
	child = start_forked(forked_body);
	status = wait_forked(child);
	check(status == 0, "the forked process is as the caller was");
	check_action(SIGINT, SIG_IGN, "SIGINT stays ignored in the process of the command");

	/* The command ends as if nothing was forked. */
	written = write(release[1], "\n", 1);
	check(written == 1, "release");
	pthread_join(caller.thread, NULL);
	check(caller.status == EXITED_THREE, "the status of the command");
	check_action(SIGINT, count_signal, "SIGINT is put back after the command");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after the command");
}

/* The body of a thread that runs one short command after another. */
static void *
call_system_often(
	void *argument)
{
	const int *stop;
	int stopped;
	int status;

	/* Runs commands until the case says that it is done. */
	stop = argument;
	for (;;) {
		stopped = __atomic_load_n(stop, __ATOMIC_ACQUIRE);
		if (stopped)
			break;
		status = zed_system("exit 3");
		check(status == EXITED_THREE, "the status of a command beside forks");
	}

	return NULL;
}

/* A fork finds the state of system() whole whenever it comes. */
static void
case_fork_at_any_moment(
	void)
{
	pthread_t thread;
	pid_t child;
	int stop;
	int round;
	int status;
	int error;

	set_action(SIGINT, count_signal);
	sigaction_slow = 1;
	stop = 0;
	error = pthread_create(&thread, NULL, call_system_often, &stop);
	check(error == 0, "pthread_create");

	/* Forks again and again while the commands come and go. */
	for (round = 0; round < FORK_ROUNDS; round++) {
		child = start_forked(forked_body);
		status = wait_forked(child);
		check(status == 0, "a process forked beside commands that come and go");
		if (failures != 0)
			break;
	}

	/* The last command leaves the actions as they were. */
	__atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
	pthread_join(thread, NULL);
	check_action(SIGINT, count_signal, "SIGINT is put back after all commands");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back after all commands");
}

/* A SIGINT that comes before the child is the shell ends it and does not run the caller's handler. */
static void
case_interrupted_child(
	void)
{
	int reported[2];
	int result;
	int status;
	char byte;
	ssize_t length;

	result = pipe(reported);
	check(result == 0, "pipe");
	dup2(reported[1], 9);
	fcntl(reported[0], F_SETFL, O_NONBLOCK);

	/* The handler says that it ran, in whichever process. */
	set_action(SIGINT, report_signal);
	fork_interrupts = 1;
	status = zed_system("exit 3");
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "SIGINT ends the child before it is the shell");
	length = read(reported[0], &byte, 1);
	check(length < 0, "no handler of the caller runs in the child");

	/* The same signal is ignored when the caller ignores it. */
	set_action(SIGINT, SIG_IGN);
	status = zed_system("exit 3");
	check(status == EXITED_THREE, "an ignored SIGINT does not end the child");
}

/* Forks from the signal that interrupts the wait of a command. */
static void
fork_in_handler(
	int signo)
{
	(void)signo;
	handler_child = test_fork();
}

/*
 * A handler forks while system() waits, and the child returns from it into
 * system().  The command is not the child's, and the next one of the child
 * still ignores SIGINT and puts it back.
 */
static void
case_handler_forks(
	void)
{
	int status;

	set_action(SIGUSR1, fork_in_handler);
	set_action(SIGINT, count_signal);
	errno = 0;
	status = zed_system("kill -USR1 $PPID; sleep 0.3; exit 3");
	check(handler_child >= 0, "the handler forked");

	/* The child reports with its exit status. */
	if (handler_child == 0) {
		failures = 0;
		check(status == -1 && errno == ECHILD, "the child has no status of its parent's command");
		check_action(SIGINT, count_signal, "SIGINT has the caller's action in the child");

		/* A command of its own signals the child, which goes on. */
		status = zed_system("kill -INT $PPID; exit 3");
		check(status == EXITED_THREE, "the status of the child's own command");
		check(signals_taken == 0, "the child ignores SIGINT while its command runs");
		check_action(SIGINT, count_signal, "SIGINT is put back in the child");
		fflush(stdout);
		_exit(failures != 0);
	}

	/* The parent's command went on as if nothing was forked. */
	check(status == EXITED_THREE, "the status in the process that forked");
	check_action(SIGINT, count_signal, "SIGINT is put back in the process that forked");
	status = wait_forked(handler_child);
	check(status == 0, "the child of the handler");
}

/* What a process finds that was forked after its program set an action of its own. */
static void
own_action_body(
	void)
{
	check_action(SIGINT, report_signal, "the action set while the command ran stays in the forked process");
	check_action(SIGQUIT, SIG_DFL, "SIGQUIT is put back in the forked process");
}

/* An action set by another thread while a command runs is the program's own in a forked process. */
static void
case_handler_set_meanwhile(
	void)
{
	struct caller caller;
	pid_t child;
	int release[2];
	int result;
	int status;
	ssize_t written;

	set_action(SIGINT, count_signal);
	result = pipe(release);
	check(result == 0, "pipe");
	dup2(release[0], 9);
	fcntl(release[1], F_SETFD, FD_CLOEXEC);

	/* Sets the action, then forks, while the command waits for a line. */
	start_caller(&caller, "read line <&9; exit 3");
	wait_until_running(1);
	set_action(SIGINT, report_signal);
	child = start_forked(own_action_body);
	status = wait_forked(child);
	check(status == 0, "the forked process has the new action");

	/* Lets the command end. */
	written = write(release[1], "\n", 1);
	check(written == 1, "release");
	pthread_join(caller.thread, NULL);
	check(caller.status == EXITED_THREE, "the status of the command");
}

/* Notes when a program's handler of the child ran. */
static void
note_child_handler(
	void)
{
	child_steps++;
	child_handler_step = child_steps;
}

/*
 * A handler of the child may call into the loader, so the loader is told it is
 * in the child, which releases its lock, before any handler runs.
 */
static void
case_loader_lock_released_first(
	void)
{
	pid_t child;
	int status;

	atfork_handlers[0].child = note_child_handler;
	atfork_count = 1;
	child = test_fork();
	check(child >= 0, "fork");

	/* The child reports with its exit status. */
	if (child == 0) {
		failures = 0;
		check(child_loader_step == 1, "the loader is told first");
		check(child_handler_step == 2, "the handler runs after the loader");
		fflush(stdout);
		_exit(failures != 0);
	}
	status = wait_forked(child);
	check(status == 0, "the child's order");
}

/* The handlers of the forking process: capital letters before the fork, small ones after. */
static void
prepare_first(
	void)
{
	note_fork_step('A');
}

static void
prepare_second(
	void)
{
	note_fork_step('B');
}

static void
parent_first(
	void)
{
	note_fork_step('a');
}

static void
parent_second(
	void)
{
	note_fork_step('b');
}

/*
 * A handler may wait for a mutex whose holder calls into the loader, so the
 * loader's lock is taken after every prepare handler and released before every
 * parent handler.
 */
static void
case_loader_lock_inside_handlers(
	void)
{
	pid_t child;
	int same;

	atfork_handlers[0].prepare = prepare_first;
	atfork_handlers[0].parent = parent_first;
	atfork_handlers[1].prepare = prepare_second;
	atfork_handlers[1].parent = parent_second;
	atfork_count = 2;
	child = test_fork();
	if (child == 0)
		_exit(0);
	check(child > 0, "fork");
	wait_forked(child);

	/* The prepare handlers run last registered first, the others in their order. */
	same = strcmp(fork_order, "BALUab") == 0;
	check(same, "the order of the loader's lock and the handlers");
}
