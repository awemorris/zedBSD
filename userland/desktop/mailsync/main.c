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

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/fetch.h"
#include "userland/desktop/mailsync/keep.h"
#include "userland/desktop/mediastorage/json.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define MAIN_FRONT_MS		(60LL * 1000LL)
#define MAIN_BACK_MS		(5LL * 60LL * 1000LL)
#define MAIN_BATTERY_MS		(15LL * 60LL * 1000LL)

/* The requests an account makes at once. */
#define MAIN_PARALLEL		2U

/*
 * The weight of Gmail's requests an account spends in a minute: half of the
 * service's limit per person, which other machines of the person share.
 */
#define MAIN_GMAIL_UNITS	3000U

/* How often the power and the network are looked at. */
#define MAIN_TICK_MS		(60LL * 1000LL)

static unsigned service_budget(unsigned service);
static int window_urgent(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);
static int window_search(struct ol_worker *worker, struct mj_value *json, struct mj_value **answer);
static int64_t machine_tick(struct ol_daemon *daemon, struct kl_system *system, int64_t now);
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
	kind.budget = service_budget;
	kind.queue = &change_ops;
	kind.begin = mail_begin;
	kind.round = mail_round;
	kind.end = mail_end;
	kind.unsent = mail_unsent;
	kind.keep = mail_keep;
	kind.forget = mail_forget;
	kind.front_ms = MAIN_FRONT_MS;
	kind.back_ms = MAIN_BACK_MS;
	kind.battery_ms = MAIN_BATTERY_MS;
	kind.urgent = window_urgent;
	kind.tick = machine_tick;
	kind.program = "mailer";

	status = ol_daemon_main(&kind, argc, argv);

	/* Succeeded: the loop's own status. */
	return status;
}

/* The weight a service's requests may have in a minute; 0: no limit of ours. */
static unsigned
service_budget(
	unsigned service)
{
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return MAIN_GMAIL_UNITS;

	/* Succeeded: the others say their own limits by refusing. */
	return 0U;
}

/*
 * The window's asks, on the daemon's main thread: they are only queued, so
 * that no conversation waits for the disk or the service.
 */
static int
window_urgent(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	const char *key;
	int error;

	if (op != MB_ASK_BODY && op != MB_ASK_SEARCH)
		return ENOTSUP;
	if (worker == NULL || json == NULL)
		return EINVAL;

	/* A search answers with its serial. */
	if (op == MB_ASK_SEARCH) {
		error = window_search(worker, json, answer);
		return error;
	}

	key = ol_json_text(json, "key");
	if (key == NULL)
		return EINVAL;
	error = mail_ask_body(worker, key);
	return error;
}

/* Queues a search and makes its answer, {"error":0,"serial":n}. */
static int
window_search(
	struct ol_worker *worker,
	struct mj_value *json,
	struct mj_value **answer)
{
	struct mj_value *root;
	const char *text;
	int64_t serial;
	int error;

	text = ol_json_text(json, "text");
	if (text == NULL)
		return EINVAL;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	serial = 0;
	error = mail_ask_search(worker, text, &serial);
	if (error == 0)
		error = ol_json_set_integer(root, "error", 0);
	if (error == 0)
		error = ol_json_set_integer(root, "serial", serial);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: the daemon sends it and releases it. */
	*answer = root;
	return 0;
}

/* Tells the threads of bodies what the machine runs on and whether it has a network. */
static int64_t
machine_tick(
	struct ol_daemon *daemon,
	struct kl_system *system,
	int64_t now)
{
	struct kl_power_state power;
	struct kl_network_state network;
	int mains;
	int connected;

	(void)daemon;

	memset(&power, 0, sizeof(power));
	kl_system_power_get_state(system, &power);
	mains = power.source == KL_POWER_SOURCE_AC;
	mail_fetch_mains(mains);

	memset(&network, 0, sizeof(network));
	kl_system_network_get_state(system, &network);
	connected = network.connected != 0U;
	mail_fetch_network(connected);

	/* Succeeded: looked at again in a while. */
	return now + MAIN_TICK_MS;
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
