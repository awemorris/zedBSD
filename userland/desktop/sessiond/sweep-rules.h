/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How long what is left of a session is waited for (sweep-rules.c): the
 * user's processes that are asked to end and then killed, and a session
 * told to end that does not.  The caller supplies the things that touch the
 * system (send a signal, ask whether any process is left, wait a little,
 * read a clock), so the host tests run the rules alone with a clock of
 * their own.
 */

#ifndef SESSIOND_SWEEP_RULES_H
#define SESSIOND_SWEEP_RULES_H

/* How long the processes may take to end after SIGTERM before SIGKILL, in milliseconds. */
#define SESSIOND_SWEEP_LIMIT_MS		2000LL

/* How long the processes may take to be gone after SIGKILL, in milliseconds. */
#define SESSIOND_SWEEP_KILL_MS		3000LL

/* How often a process left is looked for, in milliseconds. */
#define SESSIOND_SWEEP_STEP_MS		50LL

/*
 * How long a session told to end may take before it is killed, and how long
 * the kill may take, in milliseconds.  The first leaves room for an ordinary
 * end that is slow (a compositor giving a GPU back): only one that hangs is
 * killed.
 */
#define SESSIOND_LEAVE_LIMIT_MS		20000LL
#define SESSIOND_LEAVE_KILL_MS		3000LL

/* What the wait for a session told to end does next. */
enum sessiond_leave_step {
	SESSIOND_LEAVE_WAIT,
	SESSIOND_LEAVE_KILL,
	SESSIOND_LEAVE_GIVE_UP
};

/* The wait for one session told to end: whether it was told and killed, and when. */
struct sessiond_leave {
	int asked;
	int killed;
	long long asked_ms;
	long long killed_ms;
};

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

int sessiond_sweep_run(const struct sessiond_sweep_ops *ops, void *context, long long ask_ms);	/* ask_ms: the time after SIGTERM before SIGKILL; 0: SIGKILL at once */
void sessiond_leave_ask(struct sessiond_leave *leave, long long now_ms);
enum sessiond_leave_step sessiond_leave_step(struct sessiond_leave *leave, long long now_ms);

#endif
