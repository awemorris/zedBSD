/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * calendarsync's part of the waiting changes: how each kind of change is
 * delivered, and the account's service asked for it (cs_queue_ops).
 *
 * A change the service cannot carry out yet is refused and stays blocked.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/join.h"

#include <stdio.h>
#include <syslog.h>

static unsigned queue_how(void *context, const struct ol_change *change);
static void queue_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned queue_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static const struct cs_service *queue_service(struct ol_worker *worker);
static void queue_refuse(struct ol_outcome *outcome);

/* How the changes of a calendar are sent. */
const struct ol_queue_ops cs_queue_ops = {
	queue_how,
	queue_send,
	queue_probe,
	queue_now,
	queue_same,
	queue_conflict,
	queue_join,
	NULL
};

/*
 * A new event carries a mark the service keeps; an answer to an invitation
 * tells people, so it is asked about first; the others may be sent again.
 */
static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;

	if (change->op == CE_OP_CREATE)
		return OL_HOW_KEYED;
	if (change->op == CE_OP_ANSWER)
		return OL_HOW_PROBE;

	/* Succeeded: the same request gives the same result. */
	return OL_HOW_REPEAT;
}

/* Sends one change. */
static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;

	(void)item;
	(void)length;

	service = queue_service(context);
	if (change->op != CE_OP_CREATE || service == NULL || service->create == NULL) {
		queue_refuse(outcome);
		return;
	}
	service->create(context, change, settle, outcome);

	/* Neither the event nor the calendar is named in the log. */
	syslog(LOG_INFO, "calendarsync: change op=%u result=%u status=%d", change->op, outcome->kind, outcome->status);
}

/*
 * Tells whether a change that may have arrived did: a new event that is not
 * found may only not be listed yet, so it is never said to be absent.
 */
static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;

	service = queue_service(context);
	if (change->op != CE_OP_CREATE || service == NULL || service->created == NULL) {
		queue_refuse(outcome);
		return OL_PROBE_LATER;
	}
	service->created(context, change, settle, outcome);
	if (outcome->kind == OL_DONE && settle->gone == 0 && settle->key != NULL)
		return OL_PROBE_DONE;

	/* Succeeded: not seen so far. */
	return OL_PROBE_LATER;
}

/* The object of a change as the service has it now. */
static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;

	service = queue_service(context);
	if (change->op != CE_OP_CREATE || service == NULL || service->created == NULL) {
		queue_refuse(outcome);
		return;
	}
	service->created(context, change, settle, outcome);
}

/* A new event is there when one with the change's mark is. */
static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;

	if (change->op != CE_OP_CREATE)
		return 0;

	/* Succeeded: whether it was found. */
	return settle->gone == 0 && settle->key != NULL;
}

/*
 * The service refused a second event of one mark, and it is not listed: the
 * same request goes again, and the queue stops after a few times.
 */
static unsigned
queue_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)settle;

	if (change->op != CE_OP_CREATE) {
		queue_refuse(outcome);
		return OL_CONFLICT_BLOCK;
	}

	/* Succeeded: sent once more. */
	return OL_CONFLICT_AGAIN;
}

/* Two changes of one object made into one, as Calendar's rules say. */
static int
queue_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	int joined;

	(void)context;

	joined = ce_change_join(earlier, later);

	/* Succeeded: whether earlier holds both now. */
	return joined;
}

/* The service of the worker's account; NULL: none. */
static const struct cs_service *
queue_service(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct cs_service *service;

	account = ol_worker_account(worker);
	service = cs_service_of(account->service);

	/* Succeeded: the row of the account's service. */
	return service;
}

/* The change stays in the queue, blocked, for the user to see. */
static void
queue_refuse(
	struct ol_outcome *outcome)
{
	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "refused");
}
