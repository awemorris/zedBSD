/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of init's wake by the end of a child (BUG-715):
 * userland/base/init/child-wake.c, unchanged.
 *
 * The test is made the subreaper of its descendants, so a process whose
 * parent ended is handed to the test as it is handed to init.
 */

#include "userland/base/init/child-wake.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* How many checks failed. */
static int failures;

/* The children the collector was handed, in order. */
static pid_t collected[64];

/* How many of collected hold a value. */
static int collected_count;

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* The monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

/* Lets the time pass; a signal does not shorten it. */
static void
delay_ms(
	int milliseconds)
{
	int64_t end;
	struct timespec interval;

	end = now_ms() + milliseconds;
	while (now_ms() < end) {
		interval.tv_sec = 0;
		interval.tv_nsec = 5 * 1000000L;
		nanosleep(&interval, NULL);
	}
}

/* The collector: keeps what it was handed. */
static void
collect(
	pid_t child,
	int status,
	void *context)
{
	(void)status;
	(void)context;
	if (collected_count < 64)
		collected[collected_count++] = child;
}

/* Reports whether the collector was handed the child. */
static int
was_collected(
	pid_t child)
{
	int index;

	for (index = 0; index < collected_count; index++) {
		if (collected[index] == child)
			return 1;
	}
	return 0;
}

/*
 * Forks; the test ends when it cannot.  A failed fork must not be reported as
 * a pid: a later kill(-1) would reach every process of the user.
 */
static pid_t
fork_or_exit(
	void)
{
	pid_t child;

	child = fork();
	if (child < 0) {
		printf("FAIL: fork: %s\n", strerror(errno));
		fflush(stdout);
		_exit(2);
	}

	/* The pid in the parent, 0 in the child. */
	return child;
}

/* Kills one child of the test and collects it; refuses anything but a pid. */
static void
end_child(
	pid_t child)
{
	/* 0 and negative numbers name groups of processes. */
	if (child <= 1) {
		printf("FAIL: %ld is no child to kill\n", (long)child);
		fflush(stdout);
		_exit(2);
	}

	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
}

/* Makes a child that exits after the time; reports its pid. */
static pid_t
spawn_exit_after(
	int milliseconds,
	int status)
{
	pid_t child;

	child = fork_or_exit();
	if (child == 0) {
		delay_ms(milliseconds);
		_exit(status);
	}
	return child;
}

/*
 * Makes a process that leaves a grandchild behind: the middle one ends at
 * once, the grandchild after the time.  Reports the pid of the middle one;
 * the grandchild's pid is written to the pipe.
 */
static pid_t
spawn_orphan(
	int milliseconds,
	pid_t *grandchild)
{
	int channel[2];
	pid_t middle;
	pid_t other;

	if (pipe(channel) != 0)
		exit(2);
	middle = fork_or_exit();
	if (middle == 0) {
		close(channel[0]);
		other = spawn_exit_after(milliseconds, 0);
		write(channel[1], &other, sizeof(other));
		_exit(0);
	}
	close(channel[1]);
	if (read(channel[0], grandchild, sizeof(*grandchild)) != (ssize_t)sizeof(*grandchild))
		exit(2);
	close(channel[0]);
	return middle;
}

/* Collects everything that is left, so the next test starts clean. */
static void
reap_everything(
	void)
{
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	delay_ms(5);
	child_wake_wait(-1, 0);
}

/* The loop of init: an orphan's end wakes it well before a second. */
static void
test_orphan_wakes(
	void)
{
	pid_t grandchild;
	pid_t middle;
	int64_t start;
	int64_t elapsed;
	int woke;
	int rounds;

	collected_count = 0;
	middle = spawn_orphan(150, &grandchild);

	start = now_ms();
	woke = 0;
	for (rounds = 0; rounds < 20; rounds++) {
		if (child_wake_wait(-1, 5000) & CHILD_WAKE_CHILD)
			woke = 1;
		child_wake_reap(middle, collect, NULL);
		if (was_collected(grandchild))
			break;
	}
	elapsed = now_ms() - start;

	CHECK(woke, "the end of a child is reported as CHILD_WAKE_CHILD");
	CHECK(was_collected(grandchild), "the orphan was collected");
	CHECK(elapsed >= 100, "the wait did not end before the orphan did");
	CHECK(elapsed < 900, "the orphan was collected well before a second");
	reap_everything();
}

/* A SIGCHLD that comes between the collecting and the wait is not lost. */
static void
test_no_lost_wake(
	void)
{
	pid_t child;
	int64_t start;
	int flags;

	/* Nothing to collect yet. */
	collected_count = 0;
	child_wake_reap(-2, collect, NULL);
	child_wake_wait(-1, 0);

	/* The child ends after the collecting and before the wait. */
	child = spawn_exit_after(0, 3);
	delay_ms(150);

	start = now_ms();
	flags = child_wake_wait(-1, 5000);
	CHECK((flags & CHILD_WAKE_CHILD) != 0, "the earlier SIGCHLD is still reported");
	CHECK(now_ms() - start < 100, "the wait returned at once");
	child_wake_reap(-2, collect, NULL);
	CHECK(was_collected(child), "the child that ended was collected");
	reap_everything();
}

/* One byte per wake is emptied: after it the wait blocks again. */
static void
test_pipe_is_emptied(
	void)
{
	pid_t child;
	int64_t start;
	int flags;

	child = spawn_exit_after(0, 0);
	delay_ms(100);
	flags = child_wake_wait(-1, 1000);
	CHECK((flags & CHILD_WAKE_CHILD) != 0, "the end is reported once");
	child_wake_reap(child, NULL, NULL);

	start = now_ms();
	flags = child_wake_wait(-1, 200);
	CHECK(flags == 0, "nothing is reported when nothing ended");
	CHECK(now_ms() - start >= 150, "the wait lasted its time");
	reap_everything();
}

/* Many SIGCHLDs with nobody reading do not block the handler, and are emptied at once. */
static void
test_pipe_full(
	void)
{
	int index;
	int64_t start;
	int flags;

	start = now_ms();
	for (index = 0; index < 100000; index++)
		kill(getpid(), SIGCHLD);
	CHECK(now_ms() - start < 20000, "a full pipe does not block the handler");

	/* The handler's failed write (the pipe is full) does not change errno. */
	errno = 4242;
	kill(getpid(), SIGCHLD);
	CHECK(errno == 4242, "the handler keeps errno when its write fails");

	flags = child_wake_wait(-1, 1000);
	CHECK((flags & CHILD_WAKE_CHILD) != 0, "the flood is reported");
	start = now_ms();
	flags = child_wake_wait(-1, 100);
	CHECK(flags == 0, "the flood was emptied in one wait");
	CHECK(now_ms() - start >= 80, "the wait lasted its time after the flood");
}

/* The wait that init does for one service also collects the others. */
static void
test_reap_collects_others(
	void)
{
	pid_t first;
	pid_t second;
	pid_t target;
	pid_t running;
	pid_t grandchild;
	pid_t middle;
	int found;

	/* The target ended, two others (one an orphan) ended too, one still runs. */
	collected_count = 0;
	target = spawn_exit_after(0, 0);
	first = spawn_exit_after(0, 1);
	middle = spawn_orphan(0, &grandchild);
	second = middle;
	running = spawn_exit_after(2000, 0);
	delay_ms(200);

	found = child_wake_reap(target, collect, NULL);
	CHECK(found == 1, "the target is found collected");
	CHECK(was_collected(first), "another ended child was collected");
	CHECK(was_collected(second), "the middle process was collected");
	CHECK(was_collected(grandchild), "the orphan was collected");
	CHECK(!was_collected(target), "the target is not given to the collector");
	CHECK(!was_collected(running), "a child that runs is left");

	/* The target still runs: not found, and the others are still collected. */
	collected_count = 0;
	target = spawn_exit_after(2000, 0);
	first = spawn_exit_after(0, 0);
	delay_ms(100);
	found = child_wake_reap(target, collect, NULL);
	CHECK(found == 0, "a target that runs is not found");
	CHECK(was_collected(first), "the others are collected while the target runs");

	/* A target that is not init's child at all counts as gone. */
	collected_count = 0;
	found = child_wake_reap(1, collect, NULL);
	CHECK(found == 1, "a pid that is not ours is gone");

	end_child(target);
	end_child(running);
	reap_everything();
}

/* The status of a child is kept for its parent: it is not collected behind init's back. */
static void
test_status_kept(
	void)
{
	pid_t child;
	int status;
	pid_t waited;

	child = spawn_exit_after(0, 7);
	delay_ms(100);
	waited = waitpid(child, &status, 0);
	CHECK(waited == child, "the status of an ended child can be waited for");
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7, "the status is the child's");
	reap_everything();
}

/* A blocking call is restarted, not failed, by the SIGCHLD of another child. */
static void
test_restart(
	void)
{
	pid_t slow;
	pid_t quick;
	pid_t waited;
	int status;
	int channel[2];
	char byte;
	ssize_t count;
	pid_t writer;

	/* waitpid for one child while another ends. */
	slow = spawn_exit_after(300, 5);
	quick = spawn_exit_after(50, 0);
	errno = 0;
	waited = waitpid(slow, &status, 0);
	CHECK(waited == slow, "a blocking waitpid is not interrupted by another child's end");
	CHECK(errno != EINTR, "errno is not EINTR after the waitpid");
	waitpid(quick, NULL, 0);

	/* read from a pipe that is written later, while a child ends. */
	if (pipe(channel) != 0)
		exit(2);
	writer = fork_or_exit();
	if (writer == 0) {
		delay_ms(300);
		write(channel[1], "x", 1);
		_exit(0);
	}
	quick = spawn_exit_after(50, 0);
	count = read(channel[0], &byte, 1);
	CHECK(count == 1, "a blocking read is not interrupted by a child's end");
	close(channel[0]);
	close(channel[1]);
	waitpid(writer, NULL, 0);
	waitpid(quick, NULL, 0);
	reap_everything();
}

/* The handler keeps errno, and the disposition is the one init needs. */
static void
test_disposition(
	void)
{
	struct sigaction current;
	int saved;

	memset(&current, 0, sizeof(current));
	sigaction(SIGCHLD, NULL, &current);
	CHECK(current.sa_handler != SIG_IGN, "SIGCHLD is not ignored");
	CHECK(current.sa_handler != SIG_DFL, "SIGCHLD has a handler");
	CHECK((current.sa_flags & SA_RESTART) != 0, "SA_RESTART is set");
	CHECK((current.sa_flags & SA_NOCLDSTOP) != 0, "SA_NOCLDSTOP is set");
	CHECK((current.sa_flags & SA_NOCLDWAIT) == 0, "SA_NOCLDWAIT is not set");

	errno = 4242;
	kill(getpid(), SIGCHLD);
	saved = errno;
	CHECK(saved == 4242, "the handler keeps errno");
	child_wake_wait(-1, 0);
}

/* The control socket is waited on with the children. */
static void
test_listener(
	void)
{
	int pair[2];
	int64_t start;
	int flags;
	pid_t child;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		exit(2);

	/* Nothing is ready: the time passes. */
	start = now_ms();
	flags = child_wake_wait(pair[0], 150);
	CHECK(flags == 0, "nothing is ready");
	CHECK(now_ms() - start >= 120, "the wait lasted its time");

	/* A request is ready. */
	write(pair[1], "x", 1);
	start = now_ms();
	flags = child_wake_wait(pair[0], 2000);
	CHECK(flags == CHILD_WAKE_LISTENER, "a readable socket is reported");
	CHECK(now_ms() - start < 100, "at once");

	/* Both. */
	child = spawn_exit_after(0, 0);
	delay_ms(100);
	flags = child_wake_wait(pair[0], 2000);
	CHECK(flags == (CHILD_WAKE_LISTENER | CHILD_WAKE_CHILD), "both are reported together");
	child_wake_reap(child, NULL, NULL);

	/* A socket that cannot be waited on does not make the wait spin. */
	close(pair[0]);
	start = now_ms();
	flags = child_wake_wait(pair[0], 150);
	CHECK(now_ms() - start >= 100, "a closed socket does not end the wait early");
	close(pair[1]);
	reap_everything();
}

/* Without the signal taken the loops still work by their times. */
static void
test_without_pipe(
	void)
{
	int pair[2];
	int64_t start;
	int flags;

	child_wake_close();

	start = now_ms();
	flags = child_wake_wait(-1, 120);
	CHECK(flags == 0, "no flags without a pipe");
	CHECK(now_ms() - start >= 100, "the time passes without a pipe");

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		exit(2);
	write(pair[1], "x", 1);
	flags = child_wake_wait(pair[0], 1000);
	CHECK(flags == CHILD_WAKE_LISTENER, "the socket is still waited on");
	close(pair[0]);
	close(pair[1]);

	CHECK(child_wake_open() == 0, "the wake can be opened again");
}

int
main(void)
{
	/* The orphans of the test's own children come to the test, as they come to init. */
	if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) {
		printf("FAIL: prctl: %s\n", strerror(errno));
		return 1;
	}

	if (child_wake_open() != 0) {
		printf("FAIL: child_wake_open: %s\n", strerror(errno));
		return 1;
	}

	test_disposition();
	test_status_kept();
	test_orphan_wakes();
	test_no_lost_wake();
	test_pipe_is_emptied();
	test_pipe_full();
	test_reap_collects_others();
	test_restart();
	test_listener();
	test_without_pipe();

	child_wake_close();

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
