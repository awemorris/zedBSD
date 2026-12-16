/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worker step machine of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-setup.h"

/*
 * Raises requests for the worker and wakes it.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_setup_request(
	struct ace_controller *ctl,
	unsigned what)
{
	(void)ctl;
	(void)what;
}

/*
 * Fills the cancel port that jobs give to the layers below.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_setup_cancel_init(
	struct ace_controller *ctl,
	struct ace_cancel *cancel)
{
	(void)ctl;
	(void)cancel;
}

/*
 * Runs one turn of the worker.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_setup_run(
	struct ace_controller *ctl)
{
	(void)ctl;
}

/*
 * Asks the worker to stop its job and waits until it is quiescent.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_setup_quiesce(
	struct ace_controller *ctl,
	unsigned timeout_ms)
{
	(void)ctl;
	(void)timeout_ms;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Ends the quiescent state and starts a job.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_setup_unquiesce(
	struct ace_controller *ctl,
	unsigned job)
{
	(void)ctl;
	(void)job;
}

/*
 * Changes the controller state and wakes the waiters.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_setup_set_state(
	struct ace_controller *ctl,
	enum ace_ctl_state state)
{
	(void)ctl;
	(void)state;
}

/*
 * Waits until prepare or start may proceed.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_setup_wait_ready(
	struct ace_controller *ctl,
	int capture,
	enum ace_ready_op op,
	unsigned timeout_ms)
{
	(void)ctl;
	(void)capture;
	(void)op;
	(void)timeout_ms;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Tells whether the worker was asked to stop or abandon its job.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_setup_cancel_requested(
	void *controller)
{
	(void)controller;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Decides the next state and job for an event.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_setup_next(
	const struct ace_setup_state *state,
	const struct ace_setup_event *event,
	struct ace_setup_action *action)
{
	(void)state;
	(void)event;
	(void)action;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Applies the ready rule to a state and the markers.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_setup_ready_rule(
	enum ace_ctl_state state,
	unsigned flags)
{
	(void)state;
	(void)flags;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
