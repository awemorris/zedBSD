/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wake of init's loops by the end of a child (child-wake.c, BUG-715).
 */

#ifndef USERLAND_BASE_INIT_CHILD_WAKE_H
#define USERLAND_BASE_INIT_CHILD_WAKE_H

#include <sys/types.h>

/* What child_wake_wait reports: the descriptor is readable, and a child ended. */
#define CHILD_WAKE_LISTENER	1
#define CHILD_WAKE_CHILD	2

/*
 * Receives a child that is not the one being waited for.  The status is the
 * one waitpid gave; the context is the caller's.
 */
typedef void (*child_wake_collect_fn)(pid_t child, int status, void *context);

/* Makes the self-pipe and takes SIGCHLD with a handler that writes to it. */
int child_wake_open(void);

/* Waits up to the time for the descriptor (or -1) to be readable or a child to end. */
int child_wake_wait(int listener, int milliseconds);

/* Collects every child that has ended; reports whether the given one was among them. */
int child_wake_reap(pid_t target, child_wake_collect_fn collect, void *context);

/* Gives the self-pipe and the SIGCHLD disposition back (for the test). */
void child_wake_close(void);

#endif /* USERLAND_BASE_INIT_CHILD_WAKE_H */
