/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wake of init's loops by the end of a child (BUG-715).
 *
 * A process whose parent ended is handed to init, and it stays a zombie
 * until init collects it.  The default disposition of SIGCHLD does not wake a
 * sleep, so init used to collect only when its loop came round once a
 * second.  A program that waits for such a process to be gone (the end of a
 * session, which looks for what is left of the user's processes) waited for
 * that second.
 *
 * Init now takes SIGCHLD with a handler that writes one byte to a pipe it
 * keeps, and its loops wait on that pipe together with the control socket.
 * The byte stays in the pipe when the signal comes between the collecting
 * and the wait, so no end of a child is lost.  SIGCHLD is neither ignored
 * nor given SA_NOCLDWAIT: init must still see each status itself.
 * SA_RESTART keeps init's blocking waitpid, read, write and accept calls from
 * failing with EINTR; poll is not restarted, which is what wakes the loops.
 */

#include "child-wake.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * The read end of the self-pipe; -1 while there is none.  The loops wait on
 * it and empty it.  It lives from child_wake_open to the end of the process.
 */
static int child_wake_read = -1;

/*
 * The write end of the self-pipe; -1 while there is none.  The signal
 * handler writes one byte to it, so it is read there and written only by
 * child_wake_open and child_wake_close.
 */
static volatile int child_wake_write = -1;

static void child_wake_handler(int number);
static int child_wake_drain(void);
static void child_wake_pause(int milliseconds);

/*
 * Makes the self-pipe and takes SIGCHLD.
 *
 * Reports 0 when SIGCHLD wakes the loops, or -1 (errno) when it could not be
 * arranged; the loops then still work, but only by their timeouts.
 */
int
child_wake_open(
	void)
{
	struct sigaction action;
	int descriptors[2];
	int error;

	/* The pipe never blocks init and is not given to the services it runs. */
	error = pipe2(descriptors, O_NONBLOCK | O_CLOEXEC);
	if (error != 0)
		return -1;

	child_wake_read = descriptors[0];
	child_wake_write = descriptors[1];

	/* The handler restarts what it interrupted, and a stop is not an end. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = child_wake_handler;
	(void)sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART | SA_NOCLDSTOP;
	error = sigaction(SIGCHLD, &action, NULL);
	if (error != 0) {
		error = errno;
		child_wake_close();
		errno = error;
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Waits for the end of a child or for the descriptor to be readable.
 *
 * The pipe is emptied before this returns, so what follows (collecting) sees
 * every child that ended up to now, and a child that ends later leaves a new
 * byte.  Reports the CHILD_WAKE_ bits that hold, 0 when the time is up or a
 * signal other than SIGCHLD interrupted the wait.  Without a pipe it waits on
 * the descriptor alone, or only for the time.
 */
int
child_wake_wait(
	int listener,
	int milliseconds)
{
	struct pollfd waited[2];
	nfds_t count;
	int ready;
	int result;
	int listener_index;
	int pipe_index;

	count = 0;
	listener_index = -1;
	pipe_index = -1;

	/* The control socket, when there is one. */
	if (listener >= 0) {
		listener_index = (int)count;
		waited[count].fd = listener;
		waited[count].events = POLLIN;
		waited[count].revents = 0;
		count++;
	}

	/* The self-pipe, when the signal was taken. */
	if (child_wake_read >= 0) {
		pipe_index = (int)count;
		waited[count].fd = child_wake_read;
		waited[count].events = POLLIN;
		waited[count].revents = 0;
		count++;
	}

	/* Nothing to wait on: only the time passes. */
	if (count == 0) {
		child_wake_pause(milliseconds);
		return 0;
	}

	ready = poll(waited, count, milliseconds);

	/* A signal, usually the SIGCHLD itself, ended the wait: its byte is taken here. */
	if (ready < 0) {
		if (errno == EINTR && pipe_index >= 0) {
			if (child_wake_drain())
				return CHILD_WAKE_CHILD;
		}
		return 0;
	}

	/* The time is up. */
	if (ready == 0)
		return 0;

	result = 0;

	/* A socket that cannot be waited on must not turn the loops into a spin. */
	if (listener_index >= 0) {
		if ((waited[listener_index].revents & (POLLERR | POLLNVAL)) != 0) {
			/* Waits for the children alone, as long as it was asked to. */
			if (pipe_index < 0) {
				child_wake_pause(milliseconds);
				return 0;
			}
			return child_wake_wait(-1, milliseconds);
		}
		if ((waited[listener_index].revents & (POLLIN | POLLHUP)) != 0)
			result |= CHILD_WAKE_LISTENER;
	}

	/* A child ended: empties the pipe before the caller collects it. */
	if (pipe_index >= 0) {
		if ((waited[pipe_index].revents & POLLIN) != 0) {
			if (child_wake_drain())
				result |= CHILD_WAKE_CHILD;
		}
	}

	return result;
}

/*
 * Collects every child that has ended.
 *
 * The given child is not passed to the collector; the others are.  Reports 1
 * when the given child was collected or is no longer init's (there is no
 * child at all), and 0 when it is still running.  Nothing waits here.
 */
int
child_wake_reap(
	pid_t target,
	child_wake_collect_fn collect,
	void *context)
{
	pid_t reaped;
	int status;
	int found;

	found = 0;

	/* Each child that has ended, the given one and the orphans alike. */
	for (;;) {
		status = 0;
		reaped = waitpid(-1, &status, WNOHANG);
		if (reaped < 0) {
			/* No child at all: the given one is gone too. */
			if (errno == ECHILD)
				return 1;
			if (errno == EINTR)
				continue;
			return found;
		}
		if (reaped == 0) {
			if (found)
				return 1;

			/* The given child may be gone without being seen here (not init's child). */
			reaped = waitpid(target, &status, WNOHANG);
			if (reaped == target)
				return 1;
			if (reaped < 0 && errno == ECHILD)
				return 1;
			return 0;
		}

		/* The child the caller waits for. */
		if (reaped == target) {
			found = 1;
			continue;
		}

		/* Another: a service that ended, or a process handed down to init. */
		if (collect != NULL)
			collect(reaped, status, context);
	}
}

/* Gives the self-pipe and the SIGCHLD disposition back. */
void
child_wake_close(
	void)
{
	struct sigaction action;
	int read_end;
	int write_end;

	/* The default disposition first, so nothing writes to a closed pipe. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGCHLD, &action, NULL);

	read_end = child_wake_read;
	write_end = child_wake_write;
	child_wake_read = -1;
	child_wake_write = -1;

	if (read_end >= 0)
		(void)close(read_end);
	if (write_end >= 0)
		(void)close(write_end);
}

/* Writes one byte to the self-pipe; errno is kept for what it interrupted. */
static void
child_wake_handler(
	int number)
{
	char byte;
	int saved;
	int descriptor;

	(void)number;
	saved = errno;
	byte = 1;
	descriptor = child_wake_write;

	/* A full pipe already holds a wake, so a failed write loses nothing. */
	if (descriptor >= 0)
		(void)write(descriptor, &byte, 1);

	errno = saved;
}

/* Empties the self-pipe; reports whether it held a byte. */
static int
child_wake_drain(
	void)
{
	char buffer[64];
	ssize_t count;
	int found;

	found = 0;

	/* Reads until the pipe holds nothing more (the descriptor does not block). */
	for (;;) {
		count = read(child_wake_read, buffer, sizeof(buffer));
		if (count > 0) {
			found = 1;
			continue;
		}
		if (count < 0 && errno == EINTR)
			continue;
		return found;
	}
}

/* Lets the time pass without a descriptor to wait on. */
static void
child_wake_pause(
	int milliseconds)
{
	struct timespec interval;

	if (milliseconds < 0)
		milliseconds = 0;
	interval.tv_sec = (time_t)(milliseconds / 1000);
	interval.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&interval, NULL);
}
