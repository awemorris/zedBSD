/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests waitpid(), wait4(), waitid() and wait() of libc as cancellation
 * points, and the wait the library makes for a child of its own.
 *
 * The functions are cut out of src/libc/posix.c, and the question they ask the
 * thread library out of src/libc/pthread.c, by the shell script beside this
 * file, and included here; the functions are renamed with a zed_ prefix so that
 * they stand beside the host's.  The system call, the cancellation point and
 * the thread library's state are stand-ins that record what they were asked.
 *
 * The script builds the test twice.  With -DWITHOUT_PTHREAD the thread
 * library's function is not included, so that its weak reference is null, as in
 * a program without the thread library.
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

#include NUMBERS_INC

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The most system calls a case scripts. */
#define CALL_SLOTS 4

/* The child every wait reports. */
#define CHILD_PID 30

/* The waits under test. */
enum wait_kind {
	KIND_WAITPID,
	KIND_WAIT4,
	KIND_WAITID,
	KIND_WAIT,
	KIND_COUNT
};

/* One system call the code under test made. */
struct recorded_call {
	uint32_t number;
	uintptr_t args[6];
};

/* The thread's control block as far as the question of cancellation reads it. */
struct pthread_tcb {
	int cancel_state;
};

/* What the stand-ins of the thread library answer, and what was asked of them. */
volatile uint32_t threads_created;
static struct pthread_tcb tcb;
static int tcb_known;
static unsigned self_tcb_calls;
static unsigned ensure_main_calls;

/*
 * The answers of the system calls, call by call, as a raw call would give them:
 * a value, or the negated error.
 */
static long answers[CALL_SLOTS];
static struct recorded_call calls[CALL_SLOTS];
static unsigned call_count;

/* How often the cancellation point ran before and after the first system call. */
static unsigned cancel_before;
static unsigned cancel_after;

/* Makes the cancellation point return with errno changed, as one may. */
static int cancel_clobbers_errno;

intptr_t call(uint32_t number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
void cancel_point(void);
struct pthread_tcb *self_tcb(void);
void ensure_main(void);

/* Records a system call and answers the next scripted result. */
intptr_t
call(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	long answer;

	CHECK(call_count < CALL_SLOTS);
	calls[call_count].number = number;
	calls[call_count].args[0] = a0;
	calls[call_count].args[1] = a1;
	calls[call_count].args[2] = a2;
	calls[call_count].args[3] = a3;
	calls[call_count].args[4] = a4;
	calls[call_count].args[5] = a5;
	answer = answers[call_count];
	call_count++;

	/* An error is returned as the library's call() reports it. */
	if (answer < 0) {
		errno = (int)-answer;
		return -1;
	}

	/* Reports the value. */
	return answer;
}

/* Records a cancellation point. */
void
cancel_point(
	void)
{
	if (call_count == 0)
		cancel_before++;
	else
		cancel_after++;

	if (cancel_clobbers_errno != 0)
		errno = ENOSPC;
}

/* Reports the control block, unless the case says the thread has none. */
struct pthread_tcb *
self_tcb(
	void)
{
	self_tcb_calls++;
	if (tcb_known == 0)
		return NULL;

	/* Reports the control block of the case. */
	return &tcb;
}

/* Records a registration of the main thread, which no wait may make. */
void
ensure_main(
	void)
{
	ensure_main_calls++;
}

#define waitpid zed_waitpid
#define wait4 zed_wait4
#define waitid zed_waitid
#define wait zed_wait

/* The library declares the thread library's function weak. */
extern int __pthread_wait_cancelable(void) __attribute__((weak));

#include FUNCTIONS_INC

/* Starts a case: a second thread exists and the caller may be cancelled. */
static void
reset(
	void)
{
	unsigned index;

	threads_created = 1;
	tcb.cancel_state = PTHREAD_CANCEL_ENABLE;
	tcb_known = 1;
	self_tcb_calls = 0;
	ensure_main_calls = 0;
	call_count = 0;
	cancel_before = 0;
	cancel_after = 0;
	cancel_clobbers_errno = 0;
	for (index = 0; index < CALL_SLOTS; index++)
		answers[index] = CHILD_PID;
	memset(calls, 0, sizeof(calls));
	errno = 0;
}

/* Makes the wait of one kind, and reports what it returned. */
static long
run_wait(
	enum wait_kind kind)
{
	siginfo_t information;
	struct rusage usage;
	int status;

	/*
	 * Calls the function of the kind with a status it can write, and with
	 * options which are not zero, so that a second call can be compared.
	 */
	switch (kind) {
	case KIND_WAITPID:
		return zed_waitpid(CHILD_PID, &status, WNOHANG);
	case KIND_WAIT4:
		return zed_wait4(CHILD_PID, &status, WNOHANG, &usage);
	case KIND_WAITID:
		return zed_waitid(P_PID, CHILD_PID, &information, WEXITED);
	default:
		return zed_wait(&status);
	}
}

/* The system call a kind of wait makes. */
static uint32_t
number_of(
	enum wait_kind kind)
{
	if (kind == KIND_WAIT4)
		return KERN_SYS_wait4;
	if (kind == KIND_WAITID)
		return KERN_SYS_waitid;

	/* wait() is waitpid(). */
	return KERN_SYS_waitpid;
}

/* Checks a recorded call: its number, the flag and the arguments after it. */
static void
check_call(
	enum wait_kind kind,
	unsigned index,
	uintptr_t flag)
{
	unsigned flag_index;
	unsigned argument;

	flag_index = 3;
	if (kind == KIND_WAIT4 || kind == KIND_WAITID)
		flag_index = 4;

	CHECK(calls[index].number == number_of(kind));
	CHECK(calls[index].args[flag_index] == flag);
	for (argument = flag_index + 1; argument < 6; argument++)
		CHECK(calls[index].args[argument] == 0);
}

#if !defined(WITHOUT_PTHREAD)

/* The success of a wait reports the value the kernel gave. */
static long
success_value(
	enum wait_kind kind)
{
	if (kind == KIND_WAITID)
		return 0;

	/* The others report the child's ID. */
	return CHILD_PID;
}

/* The flag is sent only when another thread may cancel the caller. */
static void
test_flag(
	enum wait_kind kind)
{
	long result;

	reset();
	if (kind == KIND_WAITID)
		answers[0] = 0;
	result = run_wait(kind);
	CHECK(result == success_value(kind));
	CHECK(call_count == 1);
	check_call(kind, 0, KERN_WAIT_CANCELABLE);

	reset();
	tcb.cancel_state = PTHREAD_CANCEL_DISABLE;
	(void)run_wait(kind);
	CHECK(call_count == 1);
	check_call(kind, 0, 0);

	/* Before the first pthread_create() nothing is registered or asked. */
	reset();
	threads_created = 0;
	(void)run_wait(kind);
	check_call(kind, 0, 0);
	CHECK(ensure_main_calls == 0);
	CHECK(self_tcb_calls == 0);

	/* A thread the library does not know. */
	reset();
	tcb_known = 0;
	(void)run_wait(kind);
	check_call(kind, 0, 0);
	CHECK(ensure_main_calls == 0);
}

/* Only an interrupted wait is a cancellation point after the call. */
static void
test_cancel_after(
	enum wait_kind kind)
{
	long result;

	reset();
	if (kind == KIND_WAITID)
		answers[0] = 0;
	result = run_wait(kind);
	CHECK(result == success_value(kind));
	CHECK(cancel_before == 1);
	CHECK(cancel_after == 0);

	reset();
	answers[0] = -EINTR;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == EINTR);
	CHECK(call_count == 1);
	CHECK(cancel_after == 1);

	/* A cancellation point that returns with errno changed. */
	reset();
	answers[0] = -EINTR;
	cancel_clobbers_errno = 1;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == EINTR);

	reset();
	answers[0] = -ECHILD;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == ECHILD);
	CHECK(cancel_after == 0);
}

/* Checks that the second call differs from the first in the flag alone. */
static void
check_same_but_flag(
	enum wait_kind kind)
{
	unsigned flag_index;
	unsigned argument;

	flag_index = 3;
	if (kind == KIND_WAIT4 || kind == KIND_WAITID)
		flag_index = 4;

	/* Compares each of the other arguments. */
	for (argument = 0; argument < 6; argument++) {
		if (argument != flag_index)
			CHECK(calls[1].args[argument] == calls[0].args[argument]);
	}
}

/* An EINVAL with the flag is asked again once without it, for an older kernel. */
static void
test_older_kernel(
	enum wait_kind kind)
{
	long result;

	reset();
	answers[0] = -EINVAL;
	if (kind == KIND_WAITID)
		answers[1] = 0;
	result = run_wait(kind);
	CHECK(result == success_value(kind));
	CHECK(call_count == 2);
	check_call(kind, 0, KERN_WAIT_CANCELABLE);
	check_call(kind, 1, 0);
	check_same_but_flag(kind);

	/* A real EINVAL is reported after the second call. */
	reset();
	answers[0] = -EINVAL;
	answers[1] = -EINVAL;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == EINVAL);
	CHECK(call_count == 2);

	/* Without the flag there is nothing to take back. */
	reset();
	tcb.cancel_state = PTHREAD_CANCEL_DISABLE;
	answers[0] = -EINVAL;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == EINVAL);
	CHECK(call_count == 1);

	/* The second call may be interrupted like the first. */
	reset();
	answers[0] = -EINVAL;
	answers[1] = -EINTR;
	result = run_wait(kind);
	CHECK(result == -1);
	CHECK(errno == EINTR);
	CHECK(cancel_after == 1);
}

/* The wait of the library's own child is not cancelled and survives a signal. */
static void
test_nocancel(
	void)
{
	int status;
	pid_t result;

	reset();
	answers[0] = -EINTR;
	result = __waitpid_nocancel(CHILD_PID, &status, 0);
	CHECK(result == CHILD_PID);
	CHECK(call_count == 2);
	check_call(KIND_WAITPID, 0, 0);
	check_call(KIND_WAITPID, 1, 0);
	CHECK(cancel_before == 0);
	CHECK(cancel_after == 0);

	reset();
	answers[0] = -ECHILD;
	result = __waitpid_nocancel(CHILD_PID, &status, 0);
	CHECK(result == -1);
	CHECK(errno == ECHILD);
	CHECK(call_count == 1);
}

#else

/* Without the thread library no flag is sent. */
static void
test_without_pthread(
	enum wait_kind kind)
{
	reset();
	if (kind == KIND_WAITID)
		answers[0] = 0;
	(void)run_wait(kind);
	CHECK(call_count == 1);
	check_call(kind, 0, 0);
}

#endif

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	int kind;

	/* Runs the cases for each kind of wait. */
	for (kind = 0; kind < KIND_COUNT; kind++) {
#if !defined(WITHOUT_PTHREAD)
		test_flag((enum wait_kind)kind);
		test_cancel_after((enum wait_kind)kind);
		test_older_kernel((enum wait_kind)kind);
#else
		test_without_pthread((enum wait_kind)kind);
#endif
	}
#if !defined(WITHOUT_PTHREAD)
	test_nocancel();
#endif

	/* Succeeded: every check held. */
	return 0;
}
