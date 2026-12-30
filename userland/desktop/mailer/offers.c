/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the page of a new account knows of the system's online accounts
 * (mailer.h): the services the system can add, and for each service an
 * account signed in whose mail is off.  It is one connection to the account
 * daemon (libkeiland's kl_online_accounts_*) that lists the accounts and
 * lists them again when they change.  The library's thread only posts an
 * event to the window; the answers are taken on the window's thread.  No
 * address is kept besides those the page names, and no token is asked.
 */

#include "mailer.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The connection, the list awaited and what the last list said. */
struct ml_offers_link {
	struct kl_online_accounts *accounts;
	struct kl_app *app;
	uint32_t request;		/* the latest list asked for; 0: none awaited */
	struct ml_offers offers;
};

static void offers_wake(void *context);
static void offers_list(struct ml_offers_link *link);
static void offers_read(struct ml_offers *offers, const struct kl_online_answer *answer);

/*
 * Connects to the online accounts of the system and asks for their list.
 * Returns 0 with *link set, ENOTSUP on a system without online accounts, or
 * another error number.
 */
int
ml_offers_open(
	struct kl_app *app,
	struct ml_offers_link **link)
{
	struct kl_online_accounts_options options;
	struct ml_offers_link *made;
	int error;

	/* The link. */
	*link = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->app = app;

	/* The library's thread wakes the window through the application. */
	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	options.notify = offers_wake;
	options.context = app;
	error = kl_online_accounts_open(&options, &made->accounts);
	if (error != 0) {
		free(made);
		return error;
	}

	/* The list: every account, whatever its uses. */
	error = kl_online_accounts_list(made->accounts, 0U, &made->request);
	if (error != 0) {
		kl_online_accounts_close(made->accounts);
		free(made);
		return error;
	}

	/* Succeeded: the window is woken when the answer comes. */
	*link = made;
	return 0;
}

/*
 * Takes every answer waiting.  Returns 1 and copies it to offers when what
 * the page is to know is no longer what offers says, and 0 otherwise.
 */
int
ml_offers_take(
	struct ml_offers_link *link,
	struct ml_offers *offers)
{
	struct kl_online_answer *answer;
	int differs;
	int taken;

	/* Each answer, read and freed. */
	for (;;) {
		answer = NULL;
		taken = kl_online_accounts_take(link->accounts, &answer);
		if (taken == 0)
			break;

		/* The list awaited; one that failed leaves what was known. */
		if (answer->kind == KL_ONLINE_ANSWER_ACCOUNTS && answer->request == link->request) {
			link->request = 0U;
			if (answer->result == KL_ONLINE_OK)
				offers_read(&link->offers, answer);
		}

		/* The accounts changed: listed again. */
		if (answer->kind == KL_ONLINE_ANSWER_CHANGED)
			offers_list(link);

		/* A lost connection answers nothing more; CHANGED comes once it is back. */
		if (answer->kind == KL_ONLINE_ANSWER_LOST)
			link->request = 0U;

		kl_online_answer_free(answer);
	}

	/* Told only when it is other than what the page has. */
	differs = memcmp(offers, &link->offers, sizeof(*offers));
	if (differs == 0)
		return 0;
	*offers = link->offers;
	return 1;
}

/*
 * Ends the connection, before the application its thread wakes is closed;
 * NULL is none.
 */
void
ml_offers_close(
	struct ml_offers_link *link)
{
	/* None. */
	if (link == NULL)
		return;

	/* The library's thread ends here. */
	kl_online_accounts_close(link->accounts);
	free(link);
}

/* Wakes the window's loop, on the library's thread: an event posted, and nothing else. */
static void
offers_wake(
	void *context)
{
	struct kl_app *app;

	/* A refused post (no memory) leaves the answer for the next one. */
	app = context;
	(void)kl_app_post(app, ML_POST_OFFERS, NULL);
}

/* Asks for the list again; only the latest list asked for is read. */
static void
offers_list(
	struct ml_offers_link *link)
{
	int error;

	/* Every account. */
	error = kl_online_accounts_list(link->accounts, 0U, &link->request);
	if (error != 0) {
		ml_log("OFFERS list error=%d", error);
		link->request = 0U;
	}
}

/* Keeps what a list says: the services that can be added, and for each the first account whose mail is off. */
static void
offers_read(
	struct ml_offers *offers,
	const struct kl_online_answer *answer)
{
	const struct kl_online_account *account;
	unsigned service;
	size_t index;

	/* What can be added. */
	memset(offers, 0, sizeof(*offers));
	offers->known = 1;
	offers->services = answer->services;

	/* The accounts whose mail is off, in the list's order. */
	for (index = 0; index < answer->account_count; index++) {
		account = answer->accounts[index];
		service = account->service;
		if (service == 0U || service > KL_ONLINE_SERVICE_APPLE)
			continue;
		if ((account->uses & KL_ONLINE_USE_MAIL) != 0U)
			continue;
		if (offers->off[service][0] != '\0')
			continue;
		(void)snprintf(offers->off[service], sizeof(offers->off[service]), "%s", account->address);
	}
}
