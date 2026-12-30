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
 * file gives it the calendar's part.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

/* How many requests a minute Google's calendars take from one account. */
#define CS_GOOGLE_BUDGET	300U

static unsigned calendar_budget(unsigned service);

static struct ol_daemon_kind kind = {
	.name = "calendar",
	.use = KL_ONLINE_USE_CALENDAR,
	.parallel = 1U,
	.budget = calendar_budget,
	.queue = &cs_queue_ops,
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

/* Gives the requests a minute of a service's account; 0: no limit of ours. */
static unsigned
calendar_budget(
	unsigned service)
{
	/* Google counts requests by the minute. */
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return CS_GOOGLE_BUDGET;

	/* Succeeded: the others say when to wait. */
	return 0U;
}
