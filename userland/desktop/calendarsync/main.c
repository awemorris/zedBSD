/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * calendarsync: the daemon that keeps the calendars of online accounts in each
 * account's table, under $HOME/.local/share/keiland/calendar/<account>/.  The
 * compositor starts it when an account is used for calendars.
 *
 * The loop, the account threads and the control socket are libonline's; this
 * file gives it the calendar's part.  Changes are not sent yet, so every
 * change put into the queue is refused and stays blocked.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include <stdio.h>
#include <string.h>

static unsigned queue_how(void *context, const struct ol_change *change);
static void queue_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned queue_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);

static const struct ol_queue_ops queue_ops = {
	queue_how,
	queue_send,
	queue_probe,
	queue_now,
	queue_same,
	queue_conflict,
	NULL,
	NULL
};

static struct ol_daemon_kind kind = {
	.name = "calendar",
	.use = KL_ONLINE_USE_CALENDAR,
	.parallel = 1U,
	.queue = &queue_ops,
	.begin = cs_begin,
	.round = cs_round,
	.end = cs_end,
	.front_ms = 60000,
	.back_ms = 900000,
	.battery_ms = 1800000
};

/*
 * Runs the daemon until it is told to end or no account needs it.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The services' addresses, then libonline's loop. */
	kind.services = cs_services(&kind.service_count);
	status = ol_daemon_main(&kind, argc, argv);

	/* Succeeded: the loop's own exit status. */
	return status;
}

/* A change sent twice gives the same result. */
static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	/* Succeeded: nothing is sent anyway. */
	return OL_HOW_REPEAT;
}

/* Refuses every change: none is sent yet. */
static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)item;
	(void)length;
	(void)settle;

	/* The change stays in the queue, blocked, for the user to see. */
	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "refused");
}

/* Nothing was ever sent. */
static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;

	/* Succeeded: the service has none of it. */
	outcome->kind = OL_DONE;
	return OL_PROBE_NOT_DONE;
}

/* The object at the service is not asked for. */
static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;

	/* Failing keeps the change as it is. */
	outcome->kind = OL_FAILED;
}

/* No change is in the service's object. */
static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;

	/* Succeeded: it is not there. */
	return 0;
}

/* A conflict leaves the change for the user. */
static unsigned
queue_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;

	/* Succeeded: blocked. */
	return OL_CONFLICT_BLOCK;
}
