/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * init
 */

#ifndef KERN_KERN_INIT_H
#define KERN_KERN_INIT_H

#include <stdbool.h>

/* Starts init, and before it the thread that writes the volumes out when init ends. */
int
kern_init_start(
	const char *path);

/*
 * Handles the end of init (process 1): stops the other processes, says why
 * init ended, writes the volumes out, and restarts the machine as a panic
 * does, or leaves it up and idle when init ended within a minute of its
 * start.  A system sleep under way is waited for before anything else is
 * done.  Called once, by init's last thread at the start of its teardown,
 * in thread context with no lock held.  It does not return.
 */
void
kern_init_ended(
	void) __attribute__((noreturn));

/* Tells whether init has ended.  Any context, no lock. */
bool
kern_init_has_ended(
	void);

#endif
