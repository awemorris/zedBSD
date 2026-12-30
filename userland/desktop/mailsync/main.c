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
 * The changes of Mail that wait are sent by change.c, with what each account
 * keeps.  A service without the requests for them refuses each one, which
 * stays, blocked.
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
static int change_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static struct mail_change *change_of(void *context);

static const struct ol_queue_ops change_ops = {
	change_how,
	change_send,
	change_probe,
	change_now,
	change_same,
	change_conflict,
	change_join,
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
	kind.queue = &change_ops;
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

/* The queue's operations: context is the account's worker. */
static unsigned
change_how(
	void *context,
	const struct ol_change *change)
{
	unsigned how;

	/* Looks at the change only: called before the account begins. */
	(void)context;
	how = mail_change_how(NULL, change);
	return how;
}

/* Makes the request of a change. */
static void
change_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state;

	state = change_of(context);
	if (state == NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
		return;
	}
	mail_change_send(state, change, item, length, settle, outcome);
}

/* Asks whether a change whose answer was lost was made. */
static unsigned
change_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state;
	unsigned answer;

	state = change_of(context);
	if (state == NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
		return OL_PROBE_LATER;
	}
	answer = mail_change_probe(state, change, settle, outcome);
	return answer;
}

/* Asks what the service has of the message. */
static void
change_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state;

	state = change_of(context);
	if (state == NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
		return;
	}
	mail_change_now(state, change, settle, outcome);
}

/* Tells whether the service already has the change. */
static int
change_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct mail_change *state;
	int same;

	state = change_of(context);
	if (state == NULL)
		return 0;
	same = mail_change_same(state, change, settle);
	return same;
}

/* Settles a conflict. */
static unsigned
change_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state;
	unsigned decided;

	state = change_of(context);
	if (state == NULL)
		return OL_CONFLICT_BLOCK;
	decided = mail_change_conflict(state, change, settle, outcome);
	return decided;
}

/* Joins two changes of a message. */
static int
change_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	int joined;

	/* Looks at the changes only, as how does. */
	(void)context;
	joined = mail_change_join(NULL, earlier, later);
	return joined;
}

/* What the changes of the worker's account work with; NULL before it begins. */
static struct mail_change *
change_of(
	void *context)
{
	struct mail_account *account;
	struct mail_change *state;

	account = mail_account_of(context);
	if (account == NULL)
		return NULL;
	state = mail_account_change(account);
	return state;
}
