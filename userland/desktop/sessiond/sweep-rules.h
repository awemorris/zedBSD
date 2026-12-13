/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How long a session's leftover processes are given to go after SIGTERM
 * (sweep-rules.c).  The caller supplies the three things that touch the
 * system (send a signal, ask whether any process is left, wait a little),
 * so the host tests run the rule alone with a clock of their own.
 */

#ifndef SESSIOND_SWEEP_RULES_H
#define SESSIOND_SWEEP_RULES_H

/* How long the processes may take to end after SIGTERM before SIGKILL, in milliseconds. */
#define SESSIOND_SWEEP_LIMIT_MS		2000LL

/* How often a process left is looked for, in milliseconds. */
#define SESSIOND_SWEEP_STEP_MS		50LL

struct sessiond_sweep_ops {
	/* Sends the signal to the user's processes. */
	void (*send)(void *context, int signal_number);

	/* Returns 1 while a process of the user is left, 0 when none is. */
	int (*remains)(void *context);

	/* Waits for the given milliseconds. */
	void (*pause)(void *context, long long milliseconds);

	/* Reads a clock that only goes forward, in milliseconds. */
	long long (*now)(void *context);
};

void sessiond_sweep_run(const struct sessiond_sweep_ops *ops, void *context);

#endif
