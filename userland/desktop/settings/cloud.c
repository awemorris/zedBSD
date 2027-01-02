/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the Cloud page asks of the system's online accounts and keeps of
 * them (libkeiland's kl_online_accounts_*).
 *
 * The connection is opened when the page is first shown or the Welcome
 * starts.  The library's own thread wakes Settings' loop with a post to the
 * application; the loop then takes every answer (se_cloud_poll) on the
 * thread that draws.  Each answer is copied into app->cloud and freed at
 * once.  The library says when the accounts changed, and the list is then
 * asked for again.  Settings never takes a token or a password of an account
 * here, and logs no address.  What the sync daemons say is followed apart
 * (cloud-sync.c).
 */

#include "settings.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The code of the event that wakes the loop (the window's dispatch drops it; the loop then polls). */
#define CLOUD_POSTED		0x636c6f75U

static void cloud_add_due(struct se_app *app);
static void cloud_wake(void *context);
static void cloud_list(struct se_app *app);
static void cloud_apply(struct se_app *app, const struct kl_online_answer *answer);
static void cloud_take_list(struct se_cloud *cloud, const struct kl_online_answer *answer);
static unsigned cloud_offered(unsigned service, unsigned uses, unsigned offered);
static void cloud_copy(struct se_cloud_account *account, const struct kl_online_account *from);
static void cloud_end(struct se_app *app, const struct kl_online_answer *answer);
static void cloud_lost(struct se_cloud *cloud);

/*
 * Connects to the online accounts and asks for their list, once; a system
 * without them leaves the page saying so (and the Welcome without its step).
 */
void
se_cloud_open(
	struct se_app *app)
{
	struct kl_online_accounts_options options;
	struct se_cloud *cloud;
	int error;

	/* Once a run. */
	cloud = &app->cloud;
	if (cloud->listing != SE_CLOUD_NOT_OPENED)
		return;

	/* The library's thread wakes the loop through the application. */
	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	options.notify = cloud_wake;
	options.context = app->kl_app;
	error = kl_online_accounts_open(&options, &cloud->handle);
	if (error != 0) {
		se_log("CLOUD open error=%d", error);
		cloud->handle = NULL;
		cloud->listing = SE_CLOUD_UNREADABLE;
		if (error == ENOTSUP)
			cloud->listing = SE_CLOUD_UNSUPPORTED;
		return;
	}

	/* The list. */
	cloud->listing = SE_CLOUD_READING;
	cloud_list(app);
}

/*
 * Takes every answer the library has, and marks the frame due when there
 * was one.
 */
void
se_cloud_poll(
	struct se_app *app)
{
	struct kl_online_answer *answer;
	int taken;

	/* What the sync daemons say, followed from the same page. */
	se_cloud_sync_poll(app);

	/* Nothing to take before the page was shown, or without accounts: a request to add one is given up there. */
	if (app->cloud.handle == NULL) {
		cloud_add_due(app);
		return;
	}

	/* Each answer, copied and freed. */
	for (;;) {
		answer = NULL;
		taken = kl_online_accounts_take(app->cloud.handle, &answer);
		if (taken == 0)
			break;
		cloud_apply(app, answer);
		kl_online_answer_free(answer);
		app->dirty = 1;
	}

	/* The list may be in now, for a popup asked for before it. */
	cloud_add_due(app);
}

/*
 * Closes the popup and the connection (before the application it wakes).
 */
void
se_cloud_close(
	struct se_app *app)
{
	/* A sign-in that waits is given up, and a removal under way. */
	se_cloud_dialog_end(app);
	se_cloud_leave_end(app);

	/* The daemons' watcher ends here, before the application it wakes. */
	se_cloud_sync_close(app);
	se_cloud_files_free(app);

	/* The library's thread ends here. */
	if (app->cloud.handle == NULL)
		return;
	kl_online_accounts_close(app->cloud.handle);
	app->cloud.handle = NULL;
}

/*
 * Turns one use of an account on or off, unless a change of it still waits
 * or its service cannot be used that way.  The page shows the use asked
 * until the answer comes.
 */
void
se_cloud_set_use(
	struct se_app *app,
	unsigned index,
	unsigned use)
{
	struct se_cloud *cloud;
	struct se_cloud_account *account;
	unsigned uses;
	unsigned parts;
	int error;

	/* An account of the list, with a connection to ask. */
	cloud = &app->cloud;
	if (cloud->handle == NULL || index >= cloud->count)
		return;

	/* One change of it at a time, of a use its service has. */
	account = &cloud->accounts[index];
	if (account->request != 0U || (account->offered & use) == 0U)
		return;

	/* A use turned off whose daemon keeps a copy is asked about first. */
	if ((account->uses & use) != 0U) {
		parts = se_cloud_leave_found(account->id) & use;
		if (parts != 0U) {
			se_cloud_leave_begin(app, SE_CLOUD_LEAVE_OFF, account->id, account->address, account->service, parts, use);
			return;
		}
	}

	/* The uses with that one turned over. */
	uses = account->uses ^ use;
	account->note = 0U;
	error = kl_online_accounts_set_uses(cloud->handle, account->id, uses, &account->request);
	if (error != 0) {
		se_log("CLOUD uses error=%d", error);
		account->request = 0U;
		account->note = KL_ONLINE_FAILED;
	} else {
		account->wanted = uses;
		se_log("CLOUD uses account=%u uses=0x%x", index, uses);
	}

	/* The switch moves at once. */
	app->dirty = 1;
}

/*
 * Tells which service a request "cloud add SERVICE" names: 0 for any other
 * request.  The words are microsoft-work, microsoft-personal, google and
 * apple.
 */
unsigned
se_cloud_add_word(
	const char *request)
{
	static const struct {
		const char *word;
		unsigned service;
	} words[] = {
		{ "cloud add microsoft-work", KL_ONLINE_SERVICE_MICROSOFT_WORK },
		{ "cloud add microsoft-personal", KL_ONLINE_SERVICE_MICROSOFT_PERSONAL },
		{ "cloud add google", KL_ONLINE_SERVICE_GOOGLE },
		{ "cloud add apple", KL_ONLINE_SERVICE_APPLE }
	};
	size_t index;
	int differs;

	/* The whole request must be one of the words. */
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++) {
		differs = strcmp(request, words[index].word);
		if (differs == 0)
			return words[index].service;
	}

	/* Not such a request. */
	return 0U;
}

/*
 * Shows the Cloud page and opens the popup that adds an account of a service,
 * now or once the list of the accounts is in.  A popup already open is left
 * as it is, with the page under it, and the request is given up.
 */
void
se_cloud_add_show(
	struct se_app *app,
	unsigned service)
{
	/* A popup holds what the person typed or waits for. */
	se_log("CLOUD add service=%u", service);
	if (app->dialog.open != 0)
		return;

	/* The page, then the popup: going to a page closes popups, so the popup comes after. */
	se_ui_go(app, SE_PAGE_CLOUD);
	app->cloud.adding = service;
	cloud_add_due(app);
	app->dirty = 1;
}

/*
 * Takes away the words that a request failed once their time is over.
 */
void
se_cloud_tick(
	struct se_app *app,
	uint64_t now)
{
	struct se_cloud_account *account;
	unsigned index;

	/* The list of files, fetched or given up when its time comes. */
	se_cloud_files_tick(app, now);

	/* Each account that says so. */
	for (index = 0U; index < app->cloud.count; index++) {
		account = &app->cloud.accounts[index];
		if (account->failed_until == 0U || now < account->failed_until)
			continue;
		account->failed_until = 0U;
		app->dirty = 1;
	}
}

/*
 * Reports how long the loop may sleep until the next such words go, in
 * milliseconds; -1 when none is shown.
 */
int
se_cloud_wait(
	const struct se_app *app,
	uint64_t now)
{
	const struct se_cloud_account *account;
	unsigned index;
	int shortest;
	int left;

	/* The list of files' next fetch, or the end of the wait for one. */
	shortest = se_cloud_files_wait(app, now);

	/* The soonest of those that say so. */
	for (index = 0U; index < app->cloud.count; index++) {
		account = &app->cloud.accounts[index];
		if (account->failed_until == 0U)
			continue;
		left = 0;
		if (account->failed_until > now)
			left = (int)(account->failed_until - now);
		if (shortest < 0 || left < shortest)
			shortest = left;
	}

	/* The soonest, or nothing to wait for. */
	return shortest;
}

/*
 * Opens the popup asked for, once the list is in.  The request is given up
 * when the page was left, when another popup is open, when there is no list
 * to be had, and when this system cannot add the service.
 */
static void
cloud_add_due(
	struct se_app *app)
{
	struct se_cloud *cloud;
	unsigned service;

	/* Nothing asked for. */
	cloud = &app->cloud;
	if (cloud->adding == 0U)
		return;

	/* Only over the accounts of the page. */
	if (app->page != SE_PAGE_CLOUD || cloud->files.view != 0U || app->dialog.open != 0) {
		cloud->adding = 0U;
		return;
	}

	/* No list will come. */
	if (cloud->listing == SE_CLOUD_UNSUPPORTED || cloud->listing == SE_CLOUD_UNREADABLE) {
		cloud->adding = 0U;
		return;
	}

	/* The list is still on its way: the request is kept. */
	if (cloud->listing != SE_CLOUD_LISTED)
		return;

	/* A service this system cannot add keeps its words on the page. */
	service = cloud->adding;
	cloud->adding = 0U;
	if ((cloud->services & (1U << service)) == 0U)
		return;

	/* The popup. */
	se_cloud_dialog_add(app, service);
	app->dirty = 1;
}

/* Wakes the loop from the library's thread; without an application there is no loop to wake. */
static void
cloud_wake(
	void *context)
{
	/* A post the window's dispatch drops. */
	if (context == NULL)
		return;
	(void)kl_app_post(context, CLOUD_POSTED, NULL);
}

/* Asks for the list of the accounts; only the latest list asked for is taken. */
static void
cloud_list(
	struct se_app *app)
{
	struct se_cloud *cloud;
	int error;

	/* Every account, whatever its uses. */
	cloud = &app->cloud;
	error = kl_online_accounts_list(cloud->handle, 0U, &cloud->list_request);
	if (error != 0) {
		se_log("CLOUD list error=%d", error);
		cloud->list_request = 0U;
		if (cloud->listing != SE_CLOUD_LISTED)
			cloud->listing = SE_CLOUD_UNREADABLE;
	}
}

/* Takes one answer of the library. */
static void
cloud_apply(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud *cloud;
	int taken;

	/* By its kind. */
	cloud = &app->cloud;
	switch (answer->kind) {
	case KL_ONLINE_ANSWER_ACCOUNTS:
		if (answer->request == cloud->list_request) {
			cloud_take_list(cloud, answer);
			se_cloud_leave_refresh(app);
		}
		taken = se_cloud_leave_online(app, answer);
		if (taken == 0)
			se_cloud_dialog_answer(app, answer);
		break;
	case KL_ONLINE_ANSWER_OPEN:
		se_cloud_dialog_answer(app, answer);
		break;
	case KL_ONLINE_ANSWER_END:
		taken = se_cloud_leave_online(app, answer);
		if (taken != 0)
			break;
		cloud_end(app, answer);
		se_cloud_dialog_answer(app, answer);
		break;
	case KL_ONLINE_ANSWER_CHANGED:
		cloud_list(app);
		break;
	case KL_ONLINE_ANSWER_LOST:
		cloud_lost(cloud);
		se_cloud_dialog_lost(app);
		se_cloud_leave_lost(app);
		break;
	default:
		break;
	}
}

/*
 * Takes the list asked for: the accounts, keeping each one's waiting change
 * and note, and the services that can be added.  A list that failed keeps
 * what was listed before.
 */
static void
cloud_take_list(
	struct se_cloud *cloud,
	const struct kl_online_answer *answer)
{
	struct se_cloud_account old[SE_CLOUD_ACCOUNTS];
	struct se_cloud_account *account;
	unsigned old_count;
	unsigned index;
	unsigned before;
	size_t count;
	int differs;

	/* The list asked for has come. */
	cloud->list_request = 0U;
	if (answer->result != KL_ONLINE_OK) {
		se_log("CLOUD list result=%u", answer->result);
		if (cloud->listing != SE_CLOUD_LISTED)
			cloud->listing = SE_CLOUD_UNREADABLE;
		return;
	}

	/* The list before, for what of it goes on. */
	old_count = cloud->count;
	memcpy(old, cloud->accounts, sizeof(old));

	/* As many accounts as the page keeps. */
	count = answer->account_count;
	if (count > SE_CLOUD_ACCOUNTS)
		count = SE_CLOUD_ACCOUNTS;

	/* Each account, with its waiting change and its note when it was listed. */
	for (index = 0U; index < count; index++) {
		account = &cloud->accounts[index];
		cloud_copy(account, answer->accounts[index]);
		for (before = 0U; before < old_count; before++) {
			differs = strcmp(old[before].id, account->id);
			if (differs != 0)
				continue;
			account->request = old[before].request;
			account->wanted = old[before].wanted;
			account->note = old[before].note;
			account->failed_until = old[before].failed_until;
			break;
		}
	}

	/* The list is in. */
	cloud->count = (unsigned)count;
	cloud->services = answer->services;
	cloud->listing = SE_CLOUD_LISTED;
	se_log("CLOUD accounts=%u services=0x%x", cloud->count, cloud->services);
}

/* Copies one account of an answer, its texts cut to the page's room. */
static void
cloud_copy(
	struct se_cloud_account *account,
	const struct kl_online_account *from)
{
	/* Its identity and texts. */
	memset(account, 0, sizeof(*account));
	(void)snprintf(account->id, sizeof(account->id), "%s", from->id);
	(void)snprintf(account->address, sizeof(account->address), "%s", from->address);
	(void)snprintf(account->name, sizeof(account->name), "%s", from->name);

	/* Its service and state. */
	account->service = from->service;
	account->uses = from->uses;
	account->offered = cloud_offered(from->service, from->uses, from->offered);
	account->state = from->state;
	account->used = from->used;
}

/*
 * Gives the uses an account's switches are drawn for.  No program of the
 * system keeps the mail of an Apple account (Mail reads it with IMAP as an
 * account of its own), so that use is not offered; one that is on can be
 * turned off.
 */
static unsigned
cloud_offered(
	unsigned service,
	unsigned uses,
	unsigned offered)
{
	/* An Apple account whose mail is off. */
	if (service == KL_ONLINE_SERVICE_APPLE && (uses & KL_ONLINE_USE_MAIL) == 0U)
		return offered & ~(unsigned)KL_ONLINE_USE_MAIL;

	/* What the service has. */
	return offered;
}

/* Takes the end of a change of an account's uses. */
static void
cloud_end(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud *cloud;
	struct se_cloud_account *account;
	unsigned index;

	/* The account whose change this ends. */
	cloud = &app->cloud;
	for (index = 0U; index < cloud->count; index++) {
		if (cloud->accounts[index].request == answer->request)
			break;
	}

	/* An end nobody waits for (no request is 0). */
	if (answer->request == 0U || index == cloud->count)
		return;
	account = &cloud->accounts[index];
	account->request = 0U;
	se_log("CLOUD uses account=%u result=%u", index, answer->result);

	/* Done: the uses are the ones asked. */
	if (answer->result == KL_ONLINE_OK) {
		account->uses = account->wanted;
		account->offered = cloud_offered(account->service, account->uses, account->offered);
		return;
	}

	/* The service wants the user's consent first: it is asked about. */
	if (answer->result == KL_ONLINE_SIGN_IN) {
		se_cloud_dialog_more(app, index, account->wanted);
		return;
	}

	/* Anything else is said under the account. */
	account->note = answer->result;
}

/* Forgets what waited: a lost connection answers nothing more, and the list is asked again when it is back. */
static void
cloud_lost(
	struct se_cloud *cloud)
{
	unsigned index;

	/* Each switch goes back to what was last listed. */
	se_log("CLOUD lost");
	cloud->list_request = 0U;
	for (index = 0U; index < cloud->count; index++)
		cloud->accounts[index].request = 0U;
}
