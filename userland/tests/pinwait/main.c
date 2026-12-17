/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A pin wait test: a system call that sleeps holding a pin on a page of
 * the process (a read from an empty pipe into the page, a poll whose
 * descriptor array lives in the page, a write from the page to a full
 * pipe) must not stall anything else.  A thread that faults on the
 * pinned page, or changes the protection of a page, forks or unmaps in
 * the same address space, has to finish while the pin is still held.
 *
 *   pinwait [CASE ...]
 *
 * The cases, run in this order when none is named:
 *
 *   A   mlock() of a pinned page, then munmap() and mprotect() of other
 *       pages.
 *   C   mlock() of a pinned page, then fork(), then a first write to a
 *       page nobody touched.
 *   B   the pinned page lost its mapping to mprotect(PROT_NONE) and
 *       mprotect(PROT_READ | PROT_WRITE); a user read of it, then munmap().
 *       Only meaningful while a protection change leaves a page unmapped.
 *   B2  as B, with a system call (clock_gettime) storing into the page
 *       instead of a user read.  Only meaningful while B is.
 *   P1  as B, but the page comes back read-only: it must be readable and
 *       a write to it must raise SIGSEGV.  Only meaningful while B is.
 *   P2  a page shared with a fork child is pinned by the parent; the
 *       child's read must map it, and the child's write must copy it
 *       without the parent seeing the change.  Only meaningful while B
 *       is.
 *   T5  (named only) a thread running pselect() on one page while another
 *       thread changes the protection of the page, T5=N for N rounds
 *       (default 10000).  A hang here cannot be killed, so it needs a
 *       timeout from outside.  Only meaningful while B is.
 *
 * Three kinds of process take part.  The control process (this program's
 * main) starts, times and judges everything.  The subject is its child:
 * it maps the pages, starts the worker threads and then only reads a
 * command from a pipe, runs it and reports through a pipe.  In case P2
 * the subject also has a fork child, which works the same way.  Between
 * the trigger and the release a subject thread does nothing but its
 * command: no mmap, munmap, mprotect, fork, thread creation or exit, no
 * malloc and no stdio, because any of them could be the thing that
 * stalls and so end the test by itself.
 *
 * Each case prints "PINWAIT <case> PASS" or "PINWAIT <case> FAIL <reason>"
 * and the milliseconds each command took.  When every named case passed it
 * prints "PINWAIT ALL PASS" and exits 0, else "PINWAIT ALL FAIL" and
 * exits 1.  A command that has not returned 10 seconds after the release
 * ends the case with "stuck"; the subject is then killed, which an
 * uninterruptible wait ignores.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The size of a page the checks assume. */
#define PW_PAGE 4096U

/* The worker threads of the subject, and the actor number of the fork child. */
#define PW_WORKERS 6U
#define PW_ACTOR_CHILD 6U
#define PW_ACTORS 7U

/* The spare pages a case unmaps or protects. */
#define PW_SPARES 8U

/* The bytes of stack each thread touches before it is told to start. */
#define PW_STACK_TOUCH 32768U
#define PW_STACK_SIZE 262144U

/* A command must return within this many milliseconds of being sent. */
#define PW_LIMIT_MS 500LL

/* How long a command may take after the release before the case is stuck. */
#define PW_STUCK_MS 10000LL

/* How long the subject may take to get ready. */
#define PW_READY_MS 10000LL

/* How long a pinned system call is left sleeping before the release. */
#define PW_HOLD_MS 2000LL

/* Passed to pw_pump() to wait for the subject to be ready rather than for a report. */
#define PW_STOP_READY (-2)

/* Passed to pw_pump() to wait for the time only. */
#define PW_STOP_NONE (-1)

/* The default number of rounds of case T5. */
#define PW_T5_ROUNDS 10000UL

/* The bytes a system call moves through a pinned page. */
#define PW_IO_BYTES 16U

/* The values the pages are filled with. */
#define PW_FILL_A 0xa5U
#define PW_FILL_B 0x6bU
#define PW_FILL_P 0x5aU
#define PW_FILL_Q 0x58U
#define PW_STORE_Q 0x59U

/* The offsets inside page B and page P the commands use. */
#define PW_B_CLOCK 1024U
#define PW_B_READ 2048U
#define PW_P_READ 100U
#define PW_P_WRITE 200U

/* The offsets of the three descriptor sets inside the T5 page. */
#define PW_T5_READ 0U
#define PW_T5_WRITE 512U
#define PW_T5_EXCEPT 1024U

/* The cases. */
enum pw_case {
	PW_CASE_A,
	PW_CASE_C,
	PW_CASE_B,
	PW_CASE_B2,
	PW_CASE_P1,
	PW_CASE_P2,
	PW_CASE_T5,
	PW_CASE_COUNT
};

/* The commands a subject thread or the subject's fork child runs. */
enum pw_op {
	PW_OP_NONE,
	PW_OP_EXIT,
	PW_OP_READ_A,
	PW_OP_READ_P,
	PW_OP_POLL_B,
	PW_OP_MLOCK_A,
	PW_OP_UNMAP_SPARE,
	PW_OP_FORK,
	PW_OP_REAP,
	PW_OP_WRITE_Z,
	PW_OP_FLIP_B,
	PW_OP_FLIP_P,
	PW_OP_LOAD_B,
	PW_OP_CLOCK_B,
	PW_OP_PROBE_P,
	PW_OP_PIPE_Q,
	PW_OP_LOAD_Q,
	PW_OP_FLIP_Q,
	PW_OP_STORE_Q,
	PW_OP_T5_SELECT,
	PW_OP_T5_FLIP
};

/*
 * The actors of each case: the worker that runs each command, by the name
 * the case gives its role.  The same worker numbers mean different roles in
 * different cases.
 */
#define PW_A_READER 0U
#define PW_A_LOCKER 1U
#define PW_A_UNMAPPER 2U

#define PW_C_READER 0U
#define PW_C_LOCKER 1U
#define PW_C_FORKER 2U
#define PW_C_TOUCHER 3U
#define PW_C_REAPER 4U

#define PW_B_POLLER 0U
#define PW_B_FLIPPER 1U
#define PW_B_ACCESSOR 2U
#define PW_B_UNMAPPER 3U

#define PW_P1_READER 0U
#define PW_P1_FLIPPER 1U
#define PW_P1_PROBER 2U

#define PW_P2_WRITER 0U
#define PW_P2_CHECKER 1U

#define PW_T5_SELECTOR 0U
#define PW_T5_FLIPPER 1U

/* What a subject sends the control process: one report per command, and one when ready. */
struct pw_report {
	unsigned char actor;
	unsigned char code;
	unsigned char pad[2];
	int result;
	int value;
};

/*
 * The place a subject thread reads its next command into.
 *
 * Each actor has a page of its own: a thread sleeps in read() with a pin
 * on this page, and no other thread touches it.
 */
union pw_slot {
	volatile unsigned char command;
	unsigned char page[PW_PAGE];
};

/*
 * One case being run by the control process.
 *
 * It keeps when each command was sent and when its report came, which
 * is everything the judgement needs.
 */
struct pw_run {
	unsigned case_id;
	pid_t subject;
	pid_t child;
	unsigned ready;
	unsigned ready_wanted;
	int released;
	long long release_ms;
	int pipe_ok;
	unsigned long t5_rounds;
	int sent[PW_ACTORS];
	int arrived[PW_ACTORS];
	int timed[PW_ACTORS];
	long long sent_ms[PW_ACTORS];
	long long arrived_ms[PW_ACTORS];
	struct pw_report report[PW_ACTORS];
	char reason[160];
};

/* The command pipes, one per actor and one for the subject's main thread. */
static int pw_cmd_pipe[PW_ACTORS + 1U][2];

/* The report pipe, written by the subject and its child, read by the control process. */
static int pw_report_pipe[2];

/* The pipes the blocking calls read from: A and C, B, P1. */
static int pw_data_pipe[3][2];

/* A pipe filled to the brim, and how many bytes that took. */
static int pw_full_pipe[2];
static size_t pw_full_bytes;

/* The bytes a pipe read is given, and the check of them. */
static const unsigned char pw_pattern[PW_IO_BYTES] = {
	0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
	0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50
};

/* The pages the subject works on; each is one page with an unmapped guard page after it. */
static unsigned char *pw_page_a;
static unsigned char *pw_page_b;
static unsigned char *pw_page_p;
static unsigned char *pw_page_q;
static unsigned char *pw_page_z;
static unsigned char *pw_page_t5;
static unsigned char *pw_spare[PW_SPARES];

/* The next spare page a command takes. */
static volatile unsigned pw_spare_next;

/* The child the subject forked, to be collected by a later command. */
static volatile pid_t pw_forked;

/* Set by the selecting thread of case T5 to stop the protection changes. */
static volatile int pw_t5_stop;

/* The number of rounds of case T5 the subject runs. */
static volatile unsigned long pw_t5_rounds;

/* Where a SIGSEGV is taken back to: the one place that expects one at a time. */
static sigjmp_buf pw_segv_env;

/* The command pages. */
static union pw_slot pw_slots[PW_ACTORS + 1U] __attribute__((aligned(PW_PAGE)));

/* The names of the actors of each case, for the output. */
static const char *const pw_names[PW_CASE_COUNT][PW_ACTORS] = {
	{ "reader", "locker", "unmapper", "-", "-", "-", "-" },
	{ "reader", "locker", "forker", "toucher", "reaper", "-", "-" },
	{ "poller", "flipper", "accessor", "unmapper", "-", "-", "-" },
	{ "poller", "flipper", "clock", "unmapper", "-", "-", "-" },
	{ "reader", "flipper", "prober", "-", "-", "-", "-" },
	{ "writer", "checker", "-", "-", "-", "-", "child" },
	{ "selector", "flipper", "-", "-", "-", "-", "-" }
};

static long long pw_now_ms(void);
static void pw_touch_stack(void);
static unsigned char *pw_map_page(void);
static void pw_segv_handler(int signo);
static void pw_report_send(unsigned actor, unsigned code, int result, int value);
static int pw_errno_result(int status);
static int pw_t5_arm(void);
static void pw_execute(unsigned actor, unsigned op);
static void *pw_worker_main(void *argument);
static void pw_child_main(void);
static void pw_subject_main(unsigned case_id);
static int pw_make_pipes(void);
static void pw_close_pipes(void);
static int pw_fill_pipe(void);
static void pw_fail(struct pw_run *run, const char *format, ...);
static int pw_pump(struct pw_run *run, long long until_ms, int stop_actor);
static void pw_send(struct pw_run *run, unsigned actor, unsigned op);
static int pw_start(struct pw_run *run, unsigned case_id);
static int pw_read_exact(int fd, unsigned char *buffer, size_t count, long long timeout_ms);
static void pw_release(struct pw_run *run);
static void pw_judge_timed(struct pw_run *run);
static void pw_judge_values(struct pw_run *run);
static void pw_finish(struct pw_run *run);
static void pw_detail(struct pw_run *run, char *text, size_t size);
static void pw_run_a(struct pw_run *run);
static void pw_run_c(struct pw_run *run);
static void pw_run_b(struct pw_run *run, unsigned case_id);
static void pw_run_p1(struct pw_run *run);
static void pw_run_p2(struct pw_run *run);
static void pw_run_t5(struct pw_run *run);
static int pw_run_case(unsigned case_id, unsigned long t5_rounds);
static int pw_case_by_name(const char *text, unsigned long *t5_rounds);

/* The names of the cases on the command line. */
static const char *const pw_case_names[PW_CASE_COUNT] = {
	"A", "C", "B", "B2", "P1", "P2", "T5"
};

/*
 * Runs the named cases, or the default ones, and reports.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned selected[PW_CASE_COUNT];
	unsigned long t5_rounds;
	unsigned count;
	unsigned index;
	int failed;
	int case_id;

	/* The cases that run when none is named. */
	count = 0;
	t5_rounds = PW_T5_ROUNDS;

	/* Reads the command line. */
	for (index = 1; index < (unsigned)argc; index++) {
		case_id = pw_case_by_name(argv[index], &t5_rounds);
		if (case_id < 0) {
			printf("PINWAIT usage: pinwait [A C B B2 P1 P2 T5[=rounds]]\n");
			return 2;
		}
		selected[count] = (unsigned)case_id;
		count++;
	}

	/* Without names, runs everything but the stress case. */
	if (count == 0) {
		selected[0] = PW_CASE_A;
		selected[1] = PW_CASE_C;
		selected[2] = PW_CASE_B;
		selected[3] = PW_CASE_B2;
		selected[4] = PW_CASE_P1;
		selected[5] = PW_CASE_P2;
		count = 6;
	}

	/* A write to a pipe nobody reads is an error to report, not a signal. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* Runs each case in a subject of its own. */
	failed = 0;
	for (index = 0; index < count; index++)
		failed += pw_run_case(selected[index], t5_rounds);

	/* Reports the run. */
	if (failed != 0) {
		printf("PINWAIT ALL FAIL %d cases\n", failed);
		return 1;
	}
	printf("PINWAIT ALL PASS\n");

	/* Succeeded: every case passed. */
	return 0;
}

/* Reads a case name, with the rounds of T5 when given as T5=N: the case or -1. */
static int
pw_case_by_name(
	const char *text,
	unsigned long *t5_rounds)
{
	unsigned index;
	unsigned long value;
	char *end;

	/* T5 may carry a round count. */
	if (text[0] == 'T' && text[1] == '5' && text[2] == '=') {
		errno = 0;
		value = strtoul(text + 3, &end, 10);
		if (errno != 0 || end == text + 3 || *end != '\0' || value == 0)
			return -1;
		*t5_rounds = value;
		return (int)PW_CASE_T5;
	}

	/* Looks the name up. */
	for (index = 0; index < PW_CASE_COUNT; index++) {
		if (strcmp(text, pw_case_names[index]) == 0)
			return (int)index;
	}

	/* Not a case. */
	return -1;
}

/* Reports the monotonic clock in milliseconds. */
static long long
pw_now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + now.tv_nsec / 1000000L;
}

/* Touches the stack down to the depth a command and a signal frame may need. */
static void
pw_touch_stack(
	void)
{
	volatile unsigned char buffer[PW_STACK_TOUCH];
	unsigned index;

	/* Writes a byte into every 512 bytes, so every page under the stack exists. */
	for (index = 0; index < PW_STACK_TOUCH; index += 512U)
		buffer[index] = 1;

	/* Reads one byte back, so the writes are not dropped as unused. */
	if (buffer[0] != 1)
		_exit(8);
}

/* Maps one page, then an unmapped page after it so no neighbour merges with it. */
static unsigned char *
pw_map_page(
	void)
{
	void *page;
	void *guard;

	/* Maps the page and ends the subject when that fails. */
	page = mmap(NULL, PW_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED)
		_exit(3);

	/* Maps the guard that stands beside it with no access. */
	guard = mmap(NULL, PW_PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (guard == MAP_FAILED)
		_exit(3);

	/* Succeeded. */
	return (unsigned char *)page;
}

/* Takes a SIGSEGV back to the place that expected it. */
static void
pw_segv_handler(
	int signo)
{
	(void)signo;
	siglongjmp(pw_segv_env, 1);
}

/* Sends one report to the control process. */
static void
pw_report_send(
	unsigned actor,
	unsigned code,
	int result,
	int value)
{
	struct pw_report report;
	ssize_t count;

	/* Fills the report; a pipe takes it whole. */
	memset(&report, 0, sizeof(report));
	report.actor = (unsigned char)actor;
	report.code = (unsigned char)code;
	report.result = result;
	report.value = value;
	count = write(pw_report_pipe[1], &report, sizeof(report));
	if (count != (ssize_t)sizeof(report))
		_exit(4);
}

/* Turns a call's status into 0 for success or the errno it left. */
static int
pw_errno_result(
	int status)
{
	int saved;

	/* Zero is success. */
	if (status == 0)
		return 0;

	/* A failure carries its errno, or -1 when none was set. */
	saved = errno;
	if (saved == 0)
		return -1;

	/* Reports the errno. */
	return saved;
}

/*
 * Sets the three descriptor sets of case T5 up again: 1, or 0 when the page
 * had no access and the write raised SIGSEGV.
 */
static int
pw_t5_arm(
	void)
{
	fd_set *read_set;
	fd_set *write_set;
	fd_set *except_set;

	/* Locates the three sets. */
	read_set = (fd_set *)(pw_page_t5 + PW_T5_READ);
	write_set = (fd_set *)(pw_page_t5 + PW_T5_WRITE);
	except_set = (fd_set *)(pw_page_t5 + PW_T5_EXCEPT);

	/* A write to a page with no access is taken back here. */
	if (sigsetjmp(pw_segv_env, 1) != 0)
		return 0;

	/* Puts the idle pipe in two sets and the full pipe in the third; none is ever ready. */
	FD_ZERO(read_set);
	FD_ZERO(write_set);
	FD_ZERO(except_set);
	FD_SET(pw_data_pipe[2][0], read_set);
	FD_SET(pw_full_pipe[1], write_set);
	FD_SET(pw_data_pipe[2][0], except_set);

	/* Succeeded: the sets are ready. */
	return 1;
}

/* Runs one command in the subject or its child and reports what happened. */
static void
pw_execute(
	unsigned actor,
	unsigned op)
{
	struct pollfd *poll_fd;
	struct timespec timeout;
	fd_set *read_set;
	fd_set *write_set;
	fd_set *except_set;
	unsigned long round;
	unsigned long flips;
	unsigned long timeouts;
	volatile unsigned char *byte;
	ssize_t count;
	pid_t pid;
	pid_t waited;
	int status;
	int first;
	int second;
	int value;
	int armed;

	/* Runs the command asked for. */
	switch (op) {
	case PW_OP_READ_A:
		/* Sleeps in a read from an empty pipe into page A: a write pin on it. */
		count = read(pw_data_pipe[0][0], pw_page_a, PW_IO_BYTES);
		status = 0;
		if (count != (ssize_t)PW_IO_BYTES)
			status = count < 0 ? pw_errno_result(-1) : -2;
		else if (memcmp(pw_page_a, pw_pattern, PW_IO_BYTES) != 0)
			status = -3;
		pw_report_send(actor, 'k', status, (int)count);
		break;

	case PW_OP_READ_P:
		/* Sleeps in a read from an empty pipe into page P. */
		count = read(pw_data_pipe[2][0], pw_page_p, PW_IO_BYTES);
		status = 0;
		if (count != (ssize_t)PW_IO_BYTES)
			status = count < 0 ? pw_errno_result(-1) : -2;
		else if (memcmp(pw_page_p, pw_pattern, PW_IO_BYTES) != 0)
			status = -3;
		pw_report_send(actor, 'k', status, (int)count);
		break;

	case PW_OP_POLL_B:
		/* Sleeps in a poll whose descriptor array lives in page B. */
		poll_fd = (struct pollfd *)pw_page_b;
		poll_fd->fd = pw_data_pipe[1][0];
		poll_fd->events = POLLIN;
		poll_fd->revents = 0;
		status = ppoll(poll_fd, 1, NULL, NULL);
		value = poll_fd->revents;
		pw_report_send(actor, 'k', status == 1 ? 0 : -2, value);
		break;

	case PW_OP_MLOCK_A:
		/* Locks page A, which another thread has pinned inside a read. */
		status = mlock(pw_page_a, PW_PAGE);
		pw_report_send(actor, 'k', pw_errno_result(status), 0);
		break;

	case PW_OP_UNMAP_SPARE:
		/* Unmaps one spare page and makes the next one read-only. */
		first = munmap(pw_spare[pw_spare_next], PW_PAGE);
		pw_spare_next = pw_spare_next + 1U;
		first = pw_errno_result(first);
		second = mprotect(pw_spare[pw_spare_next], PW_PAGE, PROT_READ);
		pw_spare_next = pw_spare_next + 1U;
		second = pw_errno_result(second);
		pw_report_send(actor, 'k', first != 0 ? first : second, 0);
		break;

	case PW_OP_FORK:
		/* Forks; the child leaves at once. */
		pid = fork();
		if (pid == 0)
			_exit(0);
		pw_forked = pid;
		pw_report_send(actor, 'k', pid > 0 ? 0 : pw_errno_result(-1), (int)pid);
		break;

	case PW_OP_REAP:
		/* Collects the child the subject forked. */
		waited = waitpid(pw_forked, &status, 0);
		first = 0;
		if (waited != pw_forked || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			first = -2;
		pw_report_send(actor, 'k', first, 0);
		break;

	case PW_OP_WRITE_Z:
		/* Writes the first byte of a page nobody has touched. */
		byte = pw_page_z;
		byte[0] = 1;
		pw_report_send(actor, 'k', 0, 0);
		break;

	case PW_OP_FLIP_B:
		/* Takes the mapping of page B away and gives the protection back. */
		first = mprotect(pw_page_b, PW_PAGE, PROT_NONE);
		first = pw_errno_result(first);
		second = mprotect(pw_page_b, PW_PAGE, PROT_READ | PROT_WRITE);
		second = pw_errno_result(second);
		pw_report_send(actor, 'k', first != 0 ? first : second, 0);
		break;

	case PW_OP_FLIP_P:
		/* Takes the mapping of page P away and gives back read access only. */
		first = mprotect(pw_page_p, PW_PAGE, PROT_NONE);
		first = pw_errno_result(first);
		second = mprotect(pw_page_p, PW_PAGE, PROT_READ);
		second = pw_errno_result(second);
		pw_report_send(actor, 'k', first != 0 ? first : second, 0);
		break;

	case PW_OP_LOAD_B:
		/* Reads one byte of page B in user mode. */
		byte = pw_page_b;
		value = byte[PW_B_READ];
		pw_report_send(actor, 'k', 0, value);
		break;

	case PW_OP_CLOCK_B:
		/* Has the kernel store the time into page B. */
		status = clock_gettime(CLOCK_MONOTONIC, (struct timespec *)(pw_page_b + PW_B_CLOCK));
		pw_report_send(actor, 'k', pw_errno_result(status), 0);
		break;

	case PW_OP_PROBE_P:
		/* Reads page P, then writes it, expecting the write to raise SIGSEGV. */
		byte = pw_page_p;
		value = byte[PW_P_READ];
		first = 'W';
		if (sigsetjmp(pw_segv_env, 1) == 0) {
			byte[PW_P_WRITE] = 0x77;
		} else {
			first = 'S';
		}
		pw_report_send(actor, (unsigned)first, 0, value);
		break;

	case PW_OP_PIPE_Q:
		/* Sleeps in a write of page Q to a full pipe: a read pin on it. */
		count = write(pw_full_pipe[1], pw_page_q, PW_IO_BYTES);
		pw_report_send(actor, 'k', count == (ssize_t)PW_IO_BYTES ? 0 : -2, (int)count);
		break;

	case PW_OP_LOAD_Q:
		/* Reads the first byte of page Q. */
		byte = pw_page_q;
		value = byte[0];
		pw_report_send(actor, 'k', 0, value);
		break;

	case PW_OP_FLIP_Q:
		/* Takes the mapping of page Q away and gives the protection back. */
		first = mprotect(pw_page_q, PW_PAGE, PROT_NONE);
		first = pw_errno_result(first);
		second = mprotect(pw_page_q, PW_PAGE, PROT_READ | PROT_WRITE);
		second = pw_errno_result(second);
		pw_report_send(actor, 'k', first != 0 ? first : second, 0);
		break;

	case PW_OP_STORE_Q:
		/* Writes the first byte of page Q and reads it back. */
		byte = pw_page_q;
		byte[0] = PW_STORE_Q;
		value = byte[0];
		pw_report_send(actor, 'k', 0, value);
		break;

	case PW_OP_T5_SELECT:
		/* Runs pselect on the three sets in page T5 over and over. */
		timeouts = 0;
		for (round = 0; round < pw_t5_rounds; round++) {
			/* Sets the three descriptor sets up again, unless the page has no access just now. */
			armed = pw_t5_arm();
			if (!armed)
				continue;

			/* Waits one millisecond on the three sets, which pins their pages. */
			read_set = (fd_set *)(pw_page_t5 + PW_T5_READ);
			write_set = (fd_set *)(pw_page_t5 + PW_T5_WRITE);
			except_set = (fd_set *)(pw_page_t5 + PW_T5_EXCEPT);
			timeout.tv_sec = 0;
			timeout.tv_nsec = 1000000L;
			status = pselect(pw_full_pipe[1] + 1, read_set, write_set, except_set, &timeout, NULL);
			if (status >= 0)
				timeouts++;
		}
		pw_t5_stop = 1;
		pw_report_send(actor, 'k', 0, (int)(timeouts & 0x7fffffffUL));
		break;

	case PW_OP_T5_FLIP:
		/* Takes the mapping of page T5 away and gives it back until told to stop. */
		flips = 0;
		first = 0;
		second = 0;
		while (!pw_t5_stop) {
			first = mprotect(pw_page_t5, PW_PAGE, PROT_NONE);
			second = mprotect(pw_page_t5, PW_PAGE, PROT_READ | PROT_WRITE);
			if (first != 0 || second != 0)
				break;
			flips++;
		}
		pw_report_send(actor, 'k', first != 0 || second != 0 ? -2 : 0, (int)(flips & 0x7fffffffUL));
		break;

	default:
		/* An unknown command is reported as an error. */
		pw_report_send(actor, 'k', -9, (int)op);
		break;
	}
}

/* Runs the commands of one subject thread. */
static void *
pw_worker_main(
	void *argument)
{
	unsigned actor;
	unsigned char op;
	ssize_t count;

	/* Touches the stack, then says it is ready. */
	actor = (unsigned)(unsigned long)argument;
	pw_touch_stack();
	pw_report_send(actor, 'R', 0, 0);

	/* Runs one command at a time until the subject ends. */
	for (;;) {
		count = read(pw_cmd_pipe[actor][0], (void *)&pw_slots[actor].command, 1);
		if (count < 0 && errno == EINTR)
			continue;
		if (count != 1)
			_exit(5);
		op = pw_slots[actor].command;
		pw_execute(actor, op);
	}

	/* Not reached. */
	return NULL;
}

/* Runs the commands of the subject's fork child. */
static void
pw_child_main(
	void)
{
	unsigned char op;
	ssize_t count;

	/* Copies the pages the loop writes before the case starts, then says it is ready. */
	pw_touch_stack();
	pw_slots[PW_ACTOR_CHILD].command = 0;
	pw_report_send(PW_ACTOR_CHILD, 'R', 0, (int)getpid());

	/* Runs one command at a time until told to leave. */
	for (;;) {
		count = read(pw_cmd_pipe[PW_ACTOR_CHILD][0], (void *)&pw_slots[PW_ACTOR_CHILD].command, 1);
		if (count < 0 && errno == EINTR)
			continue;
		if (count != 1)
			_exit(5);
		op = pw_slots[PW_ACTOR_CHILD].command;
		if (op == PW_OP_EXIT)
			_exit(0);
		pw_execute(PW_ACTOR_CHILD, op);
	}
}

/* Prepares everything a case needs, then runs the commands of the main thread. */
static void
pw_subject_main(
	unsigned case_id)
{
	struct sigaction action;
	pthread_attr_t attribute;
	pthread_t thread;
	unsigned index;
	pid_t pid;
	int error;
	struct pollfd *poll_fd;
	ssize_t count;

	/* Touches the stack. */
	pw_touch_stack();

	/* Takes SIGSEGV back to the place that expects one. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = pw_segv_handler;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGSEGV, &action, NULL);
	(void)sigaction(SIGBUS, &action, NULL);

	/* Maps the pages, each with a guard after it. */
	pw_page_a = pw_map_page();
	pw_page_b = pw_map_page();
	pw_page_p = pw_map_page();
	pw_page_q = pw_map_page();
	pw_page_t5 = pw_map_page();
	for (index = 0; index < PW_SPARES; index++)
		pw_spare[index] = pw_map_page();

	/* Page Z is mapped and left alone, so its first write is a first fault. */
	pw_page_z = pw_map_page();

	/* Fills the pages so that each exists, and sets up the descriptor array of page B. */
	memset(pw_page_a, (int)PW_FILL_A, PW_PAGE);
	memset(pw_page_b, (int)PW_FILL_B, PW_PAGE);
	memset(pw_page_p, (int)PW_FILL_P, PW_PAGE);
	memset(pw_page_q, (int)PW_FILL_Q, PW_PAGE);
	memset(pw_page_t5, 0, PW_PAGE);
	for (index = 0; index < PW_SPARES; index++)
		pw_spare[index][0] = 1;
	poll_fd = (struct pollfd *)pw_page_b;
	poll_fd->fd = pw_data_pipe[1][0];
	poll_fd->events = POLLIN;
	poll_fd->revents = 0;

	/* Writes every global a command writes, so its page is already private. */
	pw_spare_next = 0;
	pw_forked = 0;
	pw_t5_stop = 0;
	for (index = 0; index <= PW_ACTORS; index++)
		pw_slots[index].command = 0;

	/* Case P2 forks the child that shares page Q, before any thread exists. */
	if (case_id == PW_CASE_P2) {
		pid = fork();
		if (pid < 0)
			_exit(6);
		if (pid == 0) {
			pw_child_main();
			_exit(0);
		}
	}

	/* Starts the workers, each with a stack of its own size. */
	error = pthread_attr_init(&attribute);
	if (error != 0)
		_exit(7);
	error = pthread_attr_setstacksize(&attribute, PW_STACK_SIZE);
	if (error != 0)
		_exit(7);
	for (index = 0; index < PW_WORKERS; index++) {
		error = pthread_create(&thread, &attribute, pw_worker_main, (void *)(unsigned long)index);
		if (error != 0)
			_exit(7);
	}

	/* Waits for the control process to end the subject. */
	for (;;) {
		count = read(pw_cmd_pipe[PW_ACTORS][0], (void *)&pw_slots[PW_ACTORS].command, 1);
		if (count < 0 && errno == EINTR)
			continue;
		_exit(0);
	}
}

/* Makes the pipes of a case, one filled to the brim: 0 or -1. */
static int
pw_make_pipes(
	void)
{
	unsigned index;
	int status;

	/* Makes the command pipes, the report pipe and the data pipes. */
	for (index = 0; index <= PW_ACTORS; index++) {
		status = pipe(pw_cmd_pipe[index]);
		if (status != 0)
			return -1;
	}
	status = pipe(pw_report_pipe);
	if (status != 0)
		return -1;
	for (index = 0; index < 3U; index++) {
		status = pipe(pw_data_pipe[index]);
		if (status != 0)
			return -1;
	}
	status = pipe(pw_full_pipe);
	if (status != 0)
		return -1;

	/* Fills the full pipe. */
	status = pw_fill_pipe();
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Closes the pipes of a case. */
static void
pw_close_pipes(
	void)
{
	unsigned index;

	/* Closes every end. */
	for (index = 0; index <= PW_ACTORS; index++) {
		(void)close(pw_cmd_pipe[index][0]);
		(void)close(pw_cmd_pipe[index][1]);
	}
	(void)close(pw_report_pipe[0]);
	(void)close(pw_report_pipe[1]);
	for (index = 0; index < 3U; index++) {
		(void)close(pw_data_pipe[index][0]);
		(void)close(pw_data_pipe[index][1]);
	}
	(void)close(pw_full_pipe[0]);
	(void)close(pw_full_pipe[1]);
}

/*
 * Fills a pipe until a write would block, and counts the bytes.
 *
 * The flag that makes the writes fail instead of block belongs to the open
 * file, so it is cleared again before the subject inherits the pipe.
 */
static int
pw_fill_pipe(
	void)
{
	static unsigned char chunk[PW_PAGE];
	ssize_t count;
	int flags;
	int status;

	/* Makes the write end fail instead of block. */
	flags = fcntl(pw_full_pipe[1], F_GETFL, 0);
	if (flags < 0)
		return -1;
	status = fcntl(pw_full_pipe[1], F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return -1;

	/* Writes whole chunks of a byte that is not the page pattern, until the pipe is full. */
	memset(chunk, 0xff, sizeof(chunk));
	pw_full_bytes = 0;
	for (;;) {
		count = write(pw_full_pipe[1], chunk, sizeof(chunk));
		if (count < 0)
			break;
		pw_full_bytes += (size_t)count;
	}
	if (errno != EAGAIN)
		return -1;

	/* A pipe that took nothing is not a full pipe. */
	if (pw_full_bytes == 0)
		return -1;

	/* Makes the write end block again. */
	status = fcntl(pw_full_pipe[1], F_SETFL, flags);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Records the first reason a case failed. */
static void
pw_fail(
	struct pw_run *run,
	const char *format,
	...)
{
	va_list arguments;

	/* Keeps the first reason only. */
	if (run->reason[0] != '\0')
		return;
	va_start(arguments, format);
	(void)vsnprintf(run->reason, sizeof(run->reason), format, arguments);
	va_end(arguments);
}

/*
 * Waits for reports until a time, or until the one waited for has come.
 *
 * Every report that arrives is recorded with the time it was read, so the
 * judgement never depends on when this function was called.  Returns 1 when
 * the wait was satisfied (or, for PW_STOP_NONE, the time passed) and 0 on a
 * timeout or a lost pipe.
 */
static int
pw_pump(
	struct pw_run *run,
	long long until_ms,
	int stop_actor)
{
	struct pollfd poll_fd;
	struct pw_report report;
	long long remaining;
	ssize_t count;
	int status;

	/* Reads reports until the wait is satisfied or the time is up. */
	for (;;) {
		/* Ends the wait when what it waited for has come. */
		if (stop_actor == PW_STOP_READY && run->ready >= run->ready_wanted)
			return 1;
		if (stop_actor >= 0 && run->arrived[stop_actor])
			return 1;

		/* Waits for a report for as long as is left. */
		remaining = until_ms - pw_now_ms();
		if (remaining < 0)
			remaining = 0;
		poll_fd.fd = pw_report_pipe[0];
		poll_fd.events = POLLIN;
		poll_fd.revents = 0;
		status = poll(&poll_fd, 1, (int)remaining);
		if (status < 0 && errno == EINTR)
			continue;
		if (status < 0)
			return 0;

		/* The time is up. */
		if (status == 0) {
			if (stop_actor == PW_STOP_NONE)
				return 1;
			return 0;
		}

		/* Reads one report whole. */
		count = read(pw_report_pipe[0], &report, sizeof(report));
		if (count != (ssize_t)sizeof(report))
			return 0;

		/* A ready report counts the subject's threads and learns the child's pid. */
		if (report.code == 'R') {
			run->ready++;
			if (report.actor == PW_ACTOR_CHILD)
				run->child = (pid_t)report.value;
			continue;
		}

		/* Any other report answers a command. */
		if (report.actor < PW_ACTORS) {
			run->report[report.actor] = report;
			run->arrived_ms[report.actor] = pw_now_ms();
			run->arrived[report.actor] = 1;
		}
	}
}

/* Sends one command to an actor and notes the time. */
static void
pw_send(
	struct pw_run *run,
	unsigned actor,
	unsigned op)
{
	unsigned char byte;
	ssize_t count;

	/* Forgets the answer to the actor's last command, and notes the time of this one. */
	run->arrived[actor] = 0;
	run->sent[actor] = 1;
	run->sent_ms[actor] = pw_now_ms();

	/* Writes the command code to the actor's pipe. */
	byte = (unsigned char)op;
	count = write(pw_cmd_pipe[actor][1], &byte, 1);
	if (count != 1)
		pw_fail(run, "cannot send a command to %s", pw_names[run->case_id][actor]);
}

/* Makes the pipes, forks the subject and waits for it to be ready: 0 or -1. */
static int
pw_start(
	struct pw_run *run,
	unsigned case_id)
{
	long long now;
	pid_t pid;
	int status;

	/* Starts the run's record. */
	memset(run, 0, sizeof(*run));
	run->case_id = case_id;
	run->t5_rounds = pw_t5_rounds;
	run->ready_wanted = PW_WORKERS;
	if (case_id == PW_CASE_P2)
		run->ready_wanted = PW_WORKERS + 1U;

	/* Makes the pipes the subject inherits. */
	status = pw_make_pipes();
	if (status != 0) {
		pw_fail(run, "cannot make the pipes");
		return -1;
	}

	/* Forks the subject, which prepares everything and then waits for commands. */
	(void)fflush(stdout);
	pid = fork();
	if (pid < 0) {
		pw_fail(run, "cannot fork the subject");
		return -1;
	}
	if (pid == 0) {
		pw_subject_main(case_id);
		_exit(0);
	}
	run->subject = pid;

	/* Waits until every thread of the subject has touched its stack and said so. */
	now = pw_now_ms();
	status = pw_pump(run, now + PW_READY_MS, PW_STOP_READY);
	if (!status) {
		pw_fail(run, "the subject did not get ready");
		return -1;
	}

	/* Succeeded: the subject is ready for commands. */
	return 0;
}

/* Reads exactly count bytes from a pipe, giving up after a time: 0 or -1. */
static int
pw_read_exact(
	int fd,
	unsigned char *buffer,
	size_t count,
	long long timeout_ms)
{
	struct pollfd poll_fd;
	size_t done;
	ssize_t got;
	int status;

	/* Reads until all of it has come. */
	done = 0;
	while (done < count) {
		poll_fd.fd = fd;
		poll_fd.events = POLLIN;
		poll_fd.revents = 0;
		status = poll(&poll_fd, 1, (int)timeout_ms);
		if (status < 0 && errno == EINTR)
			continue;
		if (status <= 0)
			return -1;
		got = read(fd, buffer + done, count - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}

	/* Succeeded. */
	return 0;
}

/* Lets the sleeping system calls go, and notes the time. */
static void
pw_release(
	struct pw_run *run)
{
	unsigned char buffer[PW_PAGE];
	unsigned char received[PW_IO_BYTES];
	unsigned char byte;
	size_t left;
	size_t chunk;
	ssize_t count;
	unsigned index;
	int status;

	/* Releases only once. */
	if (run->released)
		return;
	run->released = 1;
	run->release_ms = pw_now_ms();

	/* Gives each sleeping system call the bytes it waits for. */
	if (run->case_id == PW_CASE_A || run->case_id == PW_CASE_C) {
		count = write(pw_data_pipe[0][1], pw_pattern, PW_IO_BYTES);
		if (count != (ssize_t)PW_IO_BYTES)
			pw_fail(run, "cannot release the reader");
	} else if (run->case_id == PW_CASE_B || run->case_id == PW_CASE_B2) {
		byte = 'x';
		count = write(pw_data_pipe[1][1], &byte, 1);
		if (count != 1)
			pw_fail(run, "cannot release the poller");
	} else if (run->case_id == PW_CASE_P1) {
		count = write(pw_data_pipe[2][1], pw_pattern, PW_IO_BYTES);
		if (count != (ssize_t)PW_IO_BYTES)
			pw_fail(run, "cannot release the reader");
	} else if (run->case_id == PW_CASE_P2) {
		/* Empties the full pipe, which lets the writer's 16 bytes in behind the filler. */
		left = pw_full_bytes;
		while (left > 0) {
			chunk = left < sizeof(buffer) ? left : sizeof(buffer);
			status = pw_read_exact(pw_full_pipe[0], buffer, chunk, PW_STUCK_MS);
			if (status != 0) {
				pw_fail(run, "cannot empty the full pipe");
				return;
			}
			left -= chunk;
		}

		/* The writer's bytes must be page Q as the child's write did not change it. */
		status = pw_read_exact(pw_full_pipe[0], received, PW_IO_BYTES, PW_STUCK_MS);
		if (status != 0) {
			pw_fail(run, "the writer's bytes did not come");
			return;
		}
		run->pipe_ok = 1;
		for (index = 0; index < PW_IO_BYTES; index++) {
			if (received[index] != PW_FILL_Q)
				run->pipe_ok = 0;
		}
	}
}

/* Judges the commands that had to return in time. */
static void
pw_judge_timed(
	struct pw_run *run)
{
	unsigned actor;
	long long elapsed;

	/* Each timed command must have returned before the release, and quickly. */
	for (actor = 0; actor < PW_ACTORS; actor++) {
		if (!run->timed[actor])
			continue;
		if (!run->sent[actor]) {
			pw_fail(run, "%s was not sent its command", pw_names[run->case_id][actor]);
			continue;
		}
		if (!run->arrived[actor]) {
			pw_fail(run, "%s never returned", pw_names[run->case_id][actor]);
			continue;
		}
		elapsed = run->arrived_ms[actor] - run->sent_ms[actor];
		if (run->arrived_ms[actor] >= run->release_ms) {
			pw_fail(run, "%s returned only after the release (%lld ms)", pw_names[run->case_id][actor], elapsed);
			continue;
		}
		if (elapsed > PW_LIMIT_MS)
			pw_fail(run, "%s took %lld ms", pw_names[run->case_id][actor], elapsed);
	}
}

/* Judges what the commands reported. */
static void
pw_judge_values(
	struct pw_run *run)
{
	unsigned actor;

	/* Every command that returned must have succeeded. */
	for (actor = 0; actor < PW_ACTORS; actor++) {
		if (!run->sent[actor] || !run->arrived[actor])
			continue;
		if (run->case_id == PW_CASE_P1 && actor == PW_P1_PROBER)
			continue;
		if (run->report[actor].result != 0) {
			pw_fail(run, "%s failed (result %d, value %d)", pw_names[run->case_id][actor], run->report[actor].result, run->report[actor].value);
		}
	}

	/* Case-specific values. */
	if (run->case_id == PW_CASE_B && run->arrived[PW_B_ACCESSOR]) {
		if (run->report[PW_B_ACCESSOR].value != (int)PW_FILL_B)
			pw_fail(run, "the read of page B gave %d", run->report[PW_B_ACCESSOR].value);
	}
	if ((run->case_id == PW_CASE_B || run->case_id == PW_CASE_B2) && run->arrived[PW_B_POLLER]) {
		if (run->report[PW_B_POLLER].value != POLLIN)
			pw_fail(run, "the poll reported events %d", run->report[PW_B_POLLER].value);
	}
	if (run->case_id == PW_CASE_P1 && run->arrived[PW_P1_READER]) {
		/* The kernel stores into the pinned frame whatever the page's protection is now. */
		if (run->report[PW_P1_READER].value != (int)PW_IO_BYTES)
			pw_fail(run, "the reader got %d bytes", run->report[PW_P1_READER].value);
	}
	if (run->case_id == PW_CASE_P1 && run->arrived[PW_P1_PROBER]) {
		if (run->report[PW_P1_PROBER].code != 'S')
			pw_fail(run, "the write to the read-only page did not raise SIGSEGV");
		if (run->report[PW_P1_PROBER].value != (int)PW_FILL_P)
			pw_fail(run, "the read of page P gave %d", run->report[PW_P1_PROBER].value);
	}
	if (run->case_id == PW_CASE_P2) {
		if (run->arrived[PW_P2_CHECKER] && run->report[PW_P2_CHECKER].value != (int)PW_FILL_Q)
			pw_fail(run, "the parent's page Q changed to %d", run->report[PW_P2_CHECKER].value);
		if (!run->pipe_ok)
			pw_fail(run, "the bytes the parent wrote were not page Q's");
	}
}

/* Describes the time each command took. */
static void
pw_detail(
	struct pw_run *run,
	char *text,
	size_t size)
{
	unsigned actor;
	size_t used;
	int written;

	/* Lists each command that was sent. */
	text[0] = '\0';
	used = 0;
	for (actor = 0; actor < PW_ACTORS; actor++) {
		if (!run->sent[actor])
			continue;
		if (run->arrived[actor]) {
			written = snprintf(text + used, size - used, " %s=%lldms%s", pw_names[run->case_id][actor], run->arrived_ms[actor] - run->sent_ms[actor], run->case_id != PW_CASE_T5 && run->arrived_ms[actor] >= run->release_ms ? "(after release)" : "");
		} else {
			written = snprintf(text + used, size - used, " %s=none", pw_names[run->case_id][actor]);
		}
		if (written < 0 || (size_t)written >= size - used)
			return;
		used += (size_t)written;
	}

	/* Case T5 also tells how many rounds ran and how many of the waits timed out unfaulted. */
	if (run->case_id == PW_CASE_T5 && run->arrived[PW_T5_SELECTOR]) {
		(void)snprintf(text + used, size - used, " rounds=%lu timeouts=%d", run->t5_rounds, run->report[PW_T5_SELECTOR].value);
	}
}

/* Releases, waits for the late commands, judges, ends the subject and prints the verdict. */
static void
pw_finish(
	struct pw_run *run)
{
	char detail[512];
	unsigned char byte;
	long long deadline;
	long long now;
	unsigned actor;
	pid_t waited;
	int stuck;
	int status;
	int arrived;
	int exited;

	/* Lets the sleepers go. */
	pw_release(run);

	/* Waits for every command that was sent, up to the stuck limit after the release. */
	stuck = 0;
	deadline = run->release_ms + PW_STUCK_MS;
	for (actor = 0; actor < PW_ACTORS; actor++) {
		if (!run->sent[actor] || run->arrived[actor])
			continue;
		arrived = pw_pump(run, deadline, (int)actor);
		if (!arrived)
			stuck = 1;
	}

	/* Case C collects the forked child after the release. */
	if (run->case_id == PW_CASE_C && run->arrived[PW_C_FORKER] && run->report[PW_C_FORKER].result == 0) {
		pw_send(run, PW_C_REAPER, PW_OP_REAP);
		arrived = pw_pump(run, pw_now_ms() + PW_STUCK_MS, PW_C_REAPER);
		if (!arrived)
			stuck = 1;
	}

	/* Judges the timing and then the values. */
	pw_judge_timed(run);
	pw_judge_values(run);
	if (stuck)
		pw_fail(run, "stuck");

	/* Ends the subject: asks the child and the subject to leave, or kills them when something is stuck. */
	if (run->subject <= 0) {
		/* There is no subject to end. */
	} else if (stuck) {
		if (run->child > 0)
			(void)kill(run->child, SIGKILL);
		(void)kill(run->subject, SIGKILL);
	} else {
		if (run->child > 0) {
			byte = PW_OP_EXIT;
			(void)write(pw_cmd_pipe[PW_ACTOR_CHILD][1], &byte, 1);
		}
		byte = PW_OP_EXIT;
		(void)write(pw_cmd_pipe[PW_ACTORS][1], &byte, 1);
	}

	/* Waits a few seconds for the subject to be gone. */
	deadline = pw_now_ms() + 5000LL;
	exited = 0;
	if (run->subject <= 0)
		exited = 1;
	while (!exited) {
		waited = waitpid(run->subject, &status, WNOHANG);
		if (waited == run->subject) {
			exited = 1;
			continue;
		}
		now = pw_now_ms();
		if (now >= deadline)
			break;
		(void)poll(NULL, 0, 10);
	}
	if (!exited) {
		pw_fail(run, "the subject (pid %ld) did not exit and was left behind", (long)run->subject);
		(void)kill(run->subject, SIGKILL);
	}

	/* Prints the verdict. */
	pw_detail(run, detail, sizeof(detail));
	if (run->reason[0] != '\0') {
		printf("PINWAIT %s FAIL %s |%s\n", pw_case_names[run->case_id], run->reason, detail);
		if (stuck)
			printf("PINWAIT %s note: a command that sleeps in the kernel ignores SIGKILL; the machine may need a reboot\n", pw_case_names[run->case_id]);
	} else {
		printf("PINWAIT %s PASS |%s\n", pw_case_names[run->case_id], detail);
	}
	(void)fflush(stdout);
}

/*
 * Case A: a reader sleeps with a pin on page A; mlock() of the page, then
 * munmap() and mprotect() of other pages, must all return before the
 * reader is released.
 */
static void
pw_run_a(
	struct pw_run *run)
{
	/* The locker and the unmapper must return in time. */
	run->timed[PW_A_LOCKER] = 1;
	run->timed[PW_A_UNMAPPER] = 1;

	/* Puts the reader to sleep with its pin on page A. */
	pw_send(run, PW_A_READER, PW_OP_READ_A);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);

	/* Has the locker lock the page, and gives it time to be inside the fault. */
	pw_send(run, PW_A_LOCKER, PW_OP_MLOCK_A);
	(void)pw_pump(run, pw_now_ms() + 300, PW_STOP_NONE);

	/* Has the unmapper change other pages while the lock's fault is under way. */
	pw_send(run, PW_A_UNMAPPER, PW_OP_UNMAP_SPARE);
	(void)pw_pump(run, pw_now_ms() + PW_HOLD_MS, PW_STOP_NONE);
}

/*
 * Case C: the lock's fault is under way when a fork and a first fault on
 * an untouched page are asked for; both must return before the release.
 */
static void
pw_run_c(
	struct pw_run *run)
{
	/* The forker and the toucher must return in time. */
	run->timed[PW_C_FORKER] = 1;
	run->timed[PW_C_TOUCHER] = 1;

	/* Puts the reader to sleep, then has the locker lock its page. */
	pw_send(run, PW_C_READER, PW_OP_READ_A);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);
	pw_send(run, PW_C_LOCKER, PW_OP_MLOCK_A);
	(void)pw_pump(run, pw_now_ms() + 300, PW_STOP_NONE);

	/* Has the forker fork while the lock's fault is under way. */
	pw_send(run, PW_C_FORKER, PW_OP_FORK);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);

	/* Has the toucher write a page nobody has touched, which a fork in progress would hold up. */
	pw_send(run, PW_C_TOUCHER, PW_OP_WRITE_Z);
	(void)pw_pump(run, pw_now_ms() + PW_HOLD_MS, PW_STOP_NONE);
}

/*
 * Cases B and B2: the poller sleeps in a poll whose array is in page B; the
 * page loses its mapping and gets its protection back; a read of it (B) or
 * a system call storing into it (B2) and a munmap() must return before the
 * release.
 */
static void
pw_run_b(
	struct pw_run *run,
	unsigned case_id)
{
	int returned;

	/* The flipper, the accessor and the unmapper must return in time. */
	run->timed[PW_B_FLIPPER] = 1;
	run->timed[PW_B_ACCESSOR] = 1;
	run->timed[PW_B_UNMAPPER] = 1;

	/* Puts the poller to sleep with its pin on page B. */
	pw_send(run, PW_B_POLLER, PW_OP_POLL_B);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);

	/* Takes the mapping of page B away and gives the protection back; nothing waits for this. */
	pw_send(run, PW_B_FLIPPER, PW_OP_FLIP_B);
	returned = pw_pump(run, pw_now_ms() + PW_LIMIT_MS, PW_B_FLIPPER);
	if (!returned)
		return;

	/* Accesses the page, in user mode or from the kernel. */
	if (case_id == PW_CASE_B)
		pw_send(run, PW_B_ACCESSOR, PW_OP_LOAD_B);
	else
		pw_send(run, PW_B_ACCESSOR, PW_OP_CLOCK_B);
	(void)pw_pump(run, pw_now_ms() + 300, PW_STOP_NONE);

	/* Has the unmapper change other pages while that access is under way. */
	pw_send(run, PW_B_UNMAPPER, PW_OP_UNMAP_SPARE);
	(void)pw_pump(run, pw_now_ms() + PW_HOLD_MS, PW_STOP_NONE);
}

/*
 * Case P1: page P comes back read-only while a reader holds a pin on it; a
 * read must map it, and a write must still be refused.
 */
static void
pw_run_p1(
	struct pw_run *run)
{
	int returned;

	/* The flipper and the prober must return in time. */
	run->timed[PW_P1_FLIPPER] = 1;
	run->timed[PW_P1_PROBER] = 1;

	/* Puts the reader to sleep with its pin on page P. */
	pw_send(run, PW_P1_READER, PW_OP_READ_P);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);

	/* Takes the mapping away and gives back read access only. */
	pw_send(run, PW_P1_FLIPPER, PW_OP_FLIP_P);
	returned = pw_pump(run, pw_now_ms() + PW_LIMIT_MS, PW_P1_FLIPPER);
	if (!returned)
		return;

	/* Reads the page, then writes it. */
	pw_send(run, PW_P1_PROBER, PW_OP_PROBE_P);
	(void)pw_pump(run, pw_now_ms() + PW_HOLD_MS, PW_STOP_NONE);
}

/*
 * Case P2: the parent has a pin on page Q, which it shares with its fork
 * child; the child loses and regains the mapping, reads the page and then
 * writes it.  The read must map the page, the write must copy it, and the
 * parent must still see its own value.
 */
static void
pw_run_p2(
	struct pw_run *run)
{
	long long elapsed;
	int returned;

	/* The checker must return in time. */
	run->timed[PW_P2_CHECKER] = 1;

	/* Puts the writer to sleep in a write of page Q to the full pipe. */
	pw_send(run, PW_P2_WRITER, PW_OP_PIPE_Q);
	(void)pw_pump(run, pw_now_ms() + 200, PW_STOP_NONE);

	/* The child takes the mapping of its page Q away and gives the protection back. */
	pw_send(run, PW_ACTOR_CHILD, PW_OP_FLIP_Q);
	returned = pw_pump(run, pw_now_ms() + PW_LIMIT_MS, (int)PW_ACTOR_CHILD);
	if (!returned) {
		pw_fail(run, "the child's protection change did not return");
		return;
	}
	if (run->report[PW_ACTOR_CHILD].result != 0) {
		pw_fail(run, "the child's protection change failed (result %d)", run->report[PW_ACTOR_CHILD].result);
		return;
	}

	/* The child reads the page. */
	pw_send(run, PW_ACTOR_CHILD, PW_OP_LOAD_Q);
	returned = pw_pump(run, pw_now_ms() + PW_LIMIT_MS, (int)PW_ACTOR_CHILD);
	if (!returned) {
		pw_fail(run, "the child's read of page Q did not return");
		return;
	}
	if (run->report[PW_ACTOR_CHILD].result != 0) {
		pw_fail(run, "the child's read of page Q failed (result %d)", run->report[PW_ACTOR_CHILD].result);
		return;
	}
	if (run->report[PW_ACTOR_CHILD].value != (int)PW_FILL_Q) {
		pw_fail(run, "the child read %d from page Q", run->report[PW_ACTOR_CHILD].value);
		return;
	}

	/* The child writes the page, which has to copy it. */
	pw_send(run, PW_ACTOR_CHILD, PW_OP_STORE_Q);
	returned = pw_pump(run, pw_now_ms() + PW_LIMIT_MS, (int)PW_ACTOR_CHILD);
	elapsed = run->arrived_ms[PW_ACTOR_CHILD] - run->sent_ms[PW_ACTOR_CHILD];
	if (!returned) {
		pw_fail(run, "the child's write to page Q did not return");
		return;
	}
	if (elapsed > PW_LIMIT_MS || run->report[PW_ACTOR_CHILD].value != (int)PW_STORE_Q) {
		pw_fail(run, "the child's write to page Q gave %d in %lld ms", run->report[PW_ACTOR_CHILD].value, elapsed);
		return;
	}

	/* The parent reads page Q, which must still hold its own value. */
	pw_send(run, PW_P2_CHECKER, PW_OP_LOAD_Q);
	(void)pw_pump(run, pw_now_ms() + PW_HOLD_MS, PW_STOP_NONE);
}

/*
 * Case T5: one thread runs pselect on a page while another changes the
 * protection of the page.  Nothing is released; the case passes when both
 * threads finish.
 */
static void
pw_run_t5(
	struct pw_run *run)
{
	int returned;

	/* Starts both threads together. */
	pw_send(run, PW_T5_SELECTOR, PW_OP_T5_SELECT);
	pw_send(run, PW_T5_FLIPPER, PW_OP_T5_FLIP);

	/* Waits for the selector to run its rounds, then for the flipper to notice. */
	returned = pw_pump(run, pw_now_ms() + 60000LL, (int)PW_T5_SELECTOR);
	if (!returned) {
		pw_fail(run, "stuck: the selector did not finish");
		return;
	}
	returned = pw_pump(run, pw_now_ms() + 10000LL, (int)PW_T5_FLIPPER);
	if (!returned)
		pw_fail(run, "stuck: the flipper did not finish");
}

/* Runs one case in a subject of its own: 0 when it passed, 1 when it failed. */
static int
pw_run_case(
	unsigned case_id,
	unsigned long t5_rounds)
{
	struct pw_run run;
	int status;
	int failed;

	/* Gives the subject its round count, which it inherits. */
	pw_t5_rounds = t5_rounds;

	/* Starts the subject; a case that cannot start fails at once. */
	status = pw_start(&run, case_id);
	if (status == 0) {
		/* Drives the case that was asked for. */
		switch (case_id) {
		case PW_CASE_A:
			pw_run_a(&run);
			break;
		case PW_CASE_C:
			pw_run_c(&run);
			break;
		case PW_CASE_B:
		case PW_CASE_B2:
			pw_run_b(&run, case_id);
			break;
		case PW_CASE_P1:
			pw_run_p1(&run);
			break;
		case PW_CASE_P2:
			pw_run_p2(&run);
			break;
		default:
			pw_run_t5(&run);
			break;
		}
	}

	/* Releases, judges, ends the subject and prints the verdict. */
	pw_finish(&run);
	pw_close_pipes();

	/* Reports whether the case failed. */
	failed = run.reason[0] != '\0';
	if (failed)
		return 1;

	/* Succeeded: the case passed. */
	return 0;
}
