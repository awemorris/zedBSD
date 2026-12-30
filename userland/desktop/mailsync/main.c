/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * mailsync: the resident that keeps the mail of the accounts in use, in
 * tables that Mail's window reads.  The common loop of libonline does the
 * accounts, the threads and the control socket; this file tells it what mail
 * is.
 *
 * Changes to the mail are not sent yet: one that is put in an account's
 * incoming/ is refused and stays, blocked, for a later version to send.
 */

#include "userland/desktop/mailsync/round.h"

#include "userland/desktop/libonline/queue.h"

#include <keiland/keiland_online_account.h>

#include <stdio.h>
#include <string.h>

#define MAIN_FRONT_MS		(60LL * 1000LL)
#define MAIN_BACK_MS		(5LL * 60LL * 1000LL)
#define MAIN_BATTERY_MS		(15LL * 60LL * 1000LL)

/* The requests an account makes at once. */
#define MAIN_PARALLEL		2U

static unsigned change_how(void *context, const struct ol_change *change);
static void change_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned change_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void change_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int change_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned change_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);

static const struct ol_queue_ops change_refused = {
	change_how,
	change_send,
	change_probe,
	change_now,
	change_same,
	change_conflict,
	NULL,
	NULL
};

/*
 * Runs mailsync until no account uses mail; the exit statuses are those of
 * the common loop.
 */
int
main(
	int argc,
	char **argv)
{
	struct ol_daemon_kind kind;
	int status;

	/* What mail is to the common loop. */
	memset(&kind, 0, sizeof(kind));
	kind.name = "mail";
	kind.use = KL_ONLINE_USE_MAIL;
	kind.services = mail_services(&kind.service_count);
	kind.parallel = MAIN_PARALLEL;
	kind.queue = &change_refused;
	kind.begin = mail_begin;
	kind.round = mail_round;
	kind.end = mail_end;
	kind.front_ms = MAIN_FRONT_MS;
	kind.back_ms = MAIN_BACK_MS;
	kind.battery_ms = MAIN_BATTERY_MS;

	status = ol_daemon_main(&kind, argc, argv);

	/* Succeeded: the loop's own status. */
	return status;
}

static unsigned
change_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	return OL_HOW_REPEAT;
}

/* No change is sent yet. */
static void
change_send(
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

	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
}

static unsigned
change_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;

	outcome->kind = OL_DONE;
	return OL_PROBE_NOT_DONE;
}

static void
change_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;

	outcome->kind = OL_FAILED;
}

static int
change_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;

	return 0;
}

static unsigned
change_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;

	return OL_CONFLICT_BLOCK;
}
