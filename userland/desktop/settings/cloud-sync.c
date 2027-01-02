/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the Cloud page follows of the sync daemons installed (libonline's
 * ol_watch): each use's status, which the card says in one line
 * (se_cloud_sync_line), and the requests to sync now and to stop or start
 * an account's syncing.  A desktop without these daemons links
 * cloud-sync-none.c instead.
 */

#include "settings.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The code of the event that wakes the loop (the window's dispatch drops it; the loop then polls). */
#define CLOUD_SYNC_POSTED	0x636c7379U

/* The most bytes of a number or a time said in a sync line. */
#define CLOUD_NUMBER		32U

/* The daemons' names, sockets and programs, by use (mail, calendar, storage). */
static const char *const cloud_kinds[SE_CLOUD_KINDS] = { "mail", "calendar", "cloud" };
static const char *const cloud_programs[SE_CLOUD_KINDS] = {
	KEILAND_LIBEXECDIR "/mailsync",
	KEILAND_LIBEXECDIR "/calendarsync",
	KEILAND_LIBEXECDIR "/cloudsync"
};

static void cloud_sync_wake(void *context);
static void cloud_sync_answer(struct se_app *app, uint32_t request, const char *json);
static void cloud_sync_send(struct se_app *app, unsigned index, unsigned op, int enabled_uses);
static const struct ol_status_account *cloud_sync_entry(const struct ol_status *status, const char *id);
static void cloud_sync_time(int64_t when, int64_t now, char *words, size_t size);
static void cloud_sync_count(const char *pattern, uint64_t count, const char *app_name, char *text, size_t size);
static void cloud_sync_number(int64_t number, char *text, size_t size);
static int cloud_sync_work(const struct ol_status_account *entry, char *text, size_t size);
static void cloud_sync_word(const char *word, int with_next, char *text, size_t size);

/*
 * Follows the sync daemons installed, once: which uses have their daemon
 * here, and the watcher of those.  Without any daemon, or when the watcher
 * cannot be opened, the cards say nothing of syncing.
 */
void
se_cloud_sync_open(
	struct se_app *app)
{
	struct se_cloud_sync *sync;
	const char *kinds[SE_CLOUD_KINDS];
	unsigned part;
	int missing;
	int error;

	/* Once a run. */
	sync = &app->cloud.sync;
	if (sync->opened != 0U)
		return;
	sync->opened = 1U;

	/* The daemons that are installed. */
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		missing = access(cloud_programs[part], X_OK);
		if (missing != 0)
			continue;
		sync->installed |= 1U << part;
		sync->parts[sync->count] = part;
		kinds[sync->count] = cloud_kinds[part];
		sync->count++;
	}

	/* A system without them. */
	if (sync->count == 0U)
		return;

	/* The watcher's thread wakes the loop through the application. */
	error = ol_watch_open(kinds, sync->count, "settings", cloud_sync_wake, app->kl_app, &sync->watch);
	if (error != 0) {
		se_log("CLOUD watch error=%d", error);
		sync->watch = NULL;
		sync->installed = 0U;
		return;
	}
	se_log("CLOUD watch daemons=0x%x", sync->installed);
}

/*
 * Asks the running daemons of an account's uses to sync it now.
 */
void
se_cloud_sync_now(
	struct se_app *app,
	unsigned index)
{
	/* Only the daemons of the uses turned on have the account. */
	cloud_sync_send(app, index, OL_OP_SYNC, 1);
}

/*
 * Stops the syncing of an account, or starts it again when it is stopped:
 * every running daemon is told, so that a use turned on later starts the
 * same way.  Nothing is removed.
 */
void
se_cloud_sync_pause(
	struct se_app *app,
	unsigned index)
{
	int paused;
	unsigned op;

	/* An account of the list. */
	if (index >= app->cloud.count)
		return;

	/* The one not the account's state now. */
	paused = se_cloud_sync_paused(app, &app->cloud.accounts[index]);
	op = OL_OP_PAUSE;
	if (paused != 0)
		op = OL_OP_RESUME;
	cloud_sync_send(app, index, op, 0);
}

/*
 * Tells whether a daemon of one of an account's uses runs.
 */
int
se_cloud_sync_running(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	const struct se_cloud_sync *sync;
	unsigned part;

	/* Any use turned on whose daemon answers. */
	sync = &app->cloud.sync;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((account->uses & (1U << part)) == 0U)
			continue;
		if (sync->status[part].running != 0)
			return 1;
	}

	/* None runs. */
	return 0;
}

/*
 * Tells whether a running daemon says that it has stopped syncing an
 * account.
 */
int
se_cloud_sync_paused(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	const struct se_cloud_sync *sync;
	const struct ol_status_account *entry;
	unsigned part;

	/* Any running daemon's word. */
	sync = &app->cloud.sync;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if (sync->status[part].running == 0)
			continue;
		entry = cloud_sync_entry(&sync->status[part], account->id);
		if (entry == NULL)
			continue;
		if (entry->paused != 0)
			return 1;
	}

	/* None says so. */
	return 0;
}

/*
 * Says one use of an account in one line: what its daemon's status shows,
 * the first of these that holds.  Returns SE_CLOUD_LINE_NONE for an account
 * that waits for a sign-in (the card's own words say it), _BAD for a line in
 * the colour of a fault, _PLAIN for the others.
 */
int
se_cloud_sync_line(
	const struct se_cloud_account *account,
	unsigned part,
	const struct ol_status *status,
	int64_t now,
	char *text,
	size_t size)
{
	static const struct ol_status_account nothing = {
		.total = -1,
		.work = { .list_total = -1, .up_percent = -1, .down_percent = -1, .percent = -1 }
	};
	const struct ol_status_account *entry;
	const char *use_name;
	const char *pattern;
	char when[CLOUD_NUMBER];
	char first[CLOUD_NUMBER];
	char second[CLOUD_NUMBER];
	char items[CLOUD_NUMBER];
	const char *phase;
	const char *word;
	int held;
	int keeping;
	int paused;
	int differs;
	int syncing;
	int waiting;
	int worked;

	/* A sign-in is asked for on the card itself. */
	text[0] = '\0';
	if (account->state == KL_ONLINE_SIGN_IN)
		return SE_CLOUD_LINE_NONE;

	/* A daemon that does not run says nothing else. */
	if (status->running == 0) {
		(void)snprintf(text, size, "%s", kl_tr("Syncing is not running"));
		return SE_CLOUD_LINE_PLAIN;
	}

	/* An account the daemon has not taken up yet shows as one never synced. */
	entry = cloud_sync_entry(status, account->id);
	if (entry == NULL)
		entry = &nothing;
	phase = entry->phase;
	word = entry->error;

	/* The account is being removed from the daemon. */
	held = strcmp(phase, "held");
	keeping = strcmp(phase, "keeping");
	if (held == 0 || keeping == 0) {
		(void)snprintf(text, size, "%s", kl_tr("Getting ready to remove"));
		return SE_CLOUD_LINE_PLAIN;
	}

	/* Stopped, with what waits for it, or a list left half way. */
	paused = entry->paused;
	differs = strcmp(phase, "paused");
	if (differs == 0)
		paused = 1;
	if (paused != 0 && entry->pending > 0U) {
		pattern = kl_trn("Off \xc2\xb7 {1} change kept", "Off \xc2\xb7 {1} changes kept", (unsigned long)entry->pending);
		cloud_sync_count(pattern, entry->pending, NULL, text, size);
		return SE_CLOUD_LINE_PLAIN;
	}
	if (paused != 0 && entry->work.listing != 0) {
		cloud_sync_number(entry->work.list_done, items, sizeof(items));
		(void)kl_tr_format(text, size, kl_tr("Off - the list is not complete ({1} items)"), items, (const char *)NULL);
		return SE_CLOUD_LINE_PLAIN;
	}
	if (paused != 0) {
		(void)snprintf(text, size, "%s", kl_tr("Off"));
		return SE_CLOUD_LINE_PLAIN;
	}

	/* Changes the service did not take, to be seen in the use's app. */
	if (entry->blocked > 0U) {
		use_name = kl_tr("Mail");
		if (part == 1U)
			use_name = kl_tr("Calendar");
		if (part == 2U)
			use_name = kl_tr("Files");
		pattern = kl_trn("{1} change could not be saved. Open {2} to check it.", "{1} changes could not be saved. Open {2} to check them.", (unsigned long)entry->blocked);
		cloud_sync_count(pattern, entry->blocked, use_name, text, size);
		return SE_CLOUD_LINE_BAD;
	}

	/* The service does not let the account be used this way. */
	differs = strcmp(phase, "denied");
	if (differs != 0)
		differs = strcmp(word, "denied");
	if (differs == 0) {
		(void)snprintf(text, size, "%s", kl_tr("This cannot be used with this account."));
		return SE_CLOUD_LINE_BAD;
	}

	/* The service has no room left. */
	differs = strcmp(phase, "full");
	if (differs != 0)
		differs = strcmp(word, "full");
	if (differs == 0) {
		(void)snprintf(text, size, "%s", kl_tr("The service is out of storage."));
		return SE_CLOUD_LINE_BAD;
	}

	/* The daemon's own record was damaged, and it fetches everything again. */
	differs = strcmp(word, "damaged");
	if (differs == 0) {
		(void)snprintf(text, size, "%s", kl_tr("The record on this computer was damaged, so it is being fetched again."));
		return SE_CLOUD_LINE_BAD;
	}

	/* A record or a folder the daemon cannot use, for the reason it gives. */
	differs = strcmp(phase, "broken");
	if (differs == 0) {
		if (word[0] != '\0') {
			cloud_sync_word(word, 1, text, size);
			return SE_CLOUD_LINE_BAD;
		}
		(void)snprintf(text, size, "%s", kl_tr("It cannot be saved on this computer. Check the free space."));
		return SE_CLOUD_LINE_BAD;
	}

	/* The cloud's folder could not be made here, or holds too much. */
	differs = strcmp(word, "mount");
	if (differs == 0) {
		cloud_sync_word("mount", 1, text, size);
		return SE_CLOUD_LINE_BAD;
	}
	differs = strcmp(word, "crowded");
	if (differs == 0) {
		cloud_sync_word("crowded", 0, text, size);
		return SE_CLOUD_LINE_BAD;
	}

	/* No network: a list left half way, else when it last worked, if it ever did. */
	differs = strcmp(phase, "offline");
	if (differs != 0)
		differs = strcmp(word, "offline");
	if (differs == 0 && entry->work.listing != 0) {
		cloud_sync_number(entry->work.list_done, items, sizeof(items));
		(void)kl_tr_format(text, size, kl_tr("Offline - the list is not complete ({1} items)"), items, (const char *)NULL);
		return SE_CLOUD_LINE_PLAIN;
	}
	if (differs == 0 && entry->last == 0) {
		(void)snprintf(text, size, "%s", kl_tr("Offline"));
		return SE_CLOUD_LINE_PLAIN;
	}
	if (differs == 0) {
		cloud_sync_time(entry->last, now, when, sizeof(when));
		(void)kl_tr_format(text, size, kl_tr("Offline (last synced {1})"), when, (const char *)NULL);
		return SE_CLOUD_LINE_PLAIN;
	}

	/* A list of the service, or files being sent and fetched. */
	worked = cloud_sync_work(entry, text, size);
	if (worked != 0)
		return SE_CLOUD_LINE_PLAIN;

	/* What else is under way. */
	syncing = 0;
	differs = strcmp(phase, "syncing");
	if (differs == 0)
		syncing = 1;
	waiting = 0;
	differs = strcmp(phase, "waiting");
	if (differs == 0)
		waiting = 1;

	/* How far a long synchronization is (the storage's total is of bytes, not of items), or what is being sent. */
	if (syncing != 0 && part != 2U && entry->total > 0) {
		(void)snprintf(first, sizeof(first), "%lld", (long long)entry->done);
		(void)snprintf(second, sizeof(second), "%lld", (long long)entry->total);
		(void)kl_tr_format(text, size, kl_tr("Syncing ({1} of {2})"), first, second, (const char *)NULL);
		return SE_CLOUD_LINE_PLAIN;
	}
	if ((syncing != 0 || waiting != 0) && entry->pending > 0U) {
		pattern = kl_trn("Sending {1} change", "Sending {1} changes", (unsigned long)entry->pending);
		cloud_sync_count(pattern, entry->pending, NULL, text, size);
		return SE_CLOUD_LINE_PLAIN;
	}

	/* Never through once: trying again after the service's failure, else getting ready. */
	differs = strcmp(word, "service");
	if (entry->last == 0 && waiting != 0 && differs == 0) {
		(void)snprintf(text, size, "%s", kl_tr("Trying again"));
		return SE_CLOUD_LINE_PLAIN;
	}
	if (entry->last == 0) {
		(void)snprintf(text, size, "%s", kl_tr("Getting ready"));
		return SE_CLOUD_LINE_PLAIN;
	}

	/* A short check of a use that has been through before. */
	if (syncing != 0) {
		(void)snprintf(text, size, "%s", kl_tr("Syncing"));
		return SE_CLOUD_LINE_PLAIN;
	}

	/* At rest: when it last synced. */
	cloud_sync_time(entry->last, now, when, sizeof(when));
	(void)kl_tr_format(text, size, kl_tr("Last synced {1}"), when, (const char *)NULL);

	/* Succeeded: the line says when. */
	return SE_CLOUD_LINE_PLAIN;
}

/*
 * Takes the daemons' new statuses and the answers to the page's requests,
 * and marks the frame due when something changed.
 */
void
se_cloud_sync_poll(
	struct se_app *app)
{
	struct se_cloud_sync *sync;
	char account[SE_CLOUD_ID];
	char *json;
	size_t kind;
	uint32_t request;
	unsigned slot;
	int changed;
	int stored;
	int taken;
	int heard;
	int files;
	int consumed;

	/* Nothing followed. */
	sync = &app->cloud.sync;
	if (sync->watch == NULL)
		return;

	/* Each daemon's status; a change of the storage's, or of its store, ages the list of files. */
	heard = 0;
	files = 0;
	for (slot = 0U; slot < sync->count; slot++) {
		changed = ol_watch_get(sync->watch, slot, &sync->status[sync->parts[slot]]);
		if (changed != 0) {
			app->dirty = 1;
			heard = 1;
			if (sync->parts[slot] == 2U)
				files = 1;
		}
		for (;;) {
			stored = ol_watch_store_changed(sync->watch, slot, account);
			if (stored == 0)
				break;
			if (sync->parts[slot] == 2U)
				files = 1;
		}
	}
	if (files != 0)
		se_cloud_files_changed(app);

	/* What the statuses say of copies left behind, and of a copy being made. */
	if (heard != 0)
		se_cloud_leave_refresh(app);

	/* Each answer: a removal's, the list of files', else a button's of the page. */
	for (;;) {
		json = NULL;
		taken = ol_watch_answer(sync->watch, &kind, &request, &json);
		if (taken == 0)
			break;
		consumed = se_cloud_leave_reply(app, sync->parts[kind], request, json);
		if (consumed == 0)
			consumed = se_cloud_files_reply(app, sync->parts[kind], request, json);
		if (consumed == 0)
			cloud_sync_answer(app, request, json);
		free(json);
	}
}

/*
 * Gives the name of one use's daemon: of its socket and of the directory it
 * keeps.
 */
const char *
se_cloud_sync_kind(
	unsigned part)
{
	/* The uses in their bits' order. */
	return cloud_kinds[part];
}

/*
 * Sends a request of a removal or of the files view to one use's daemon;
 * returns 0 and the request's number, or ENOTCONN when the daemon is not
 * installed or not followed, or another error of sending.  The answer goes
 * to se_cloud_leave_reply or se_cloud_files_reply.
 */
int
se_cloud_sync_ask(
	struct se_app *app,
	unsigned part,
	unsigned op,
	const char *json,
	uint32_t *request)
{
	struct se_cloud_sync *sync;
	unsigned slot;
	int error;

	/* The daemon's slot in the watcher. */
	sync = &app->cloud.sync;
	if (sync->watch == NULL)
		return ENOTCONN;
	for (slot = 0U; slot < sync->count; slot++) {
		if (sync->parts[slot] == part)
			break;
	}
	if (slot == sync->count)
		return ENOTCONN;

	/* Sent; the daemon answers later. */
	error = ol_watch_send(sync->watch, slot, op, json, request);
	se_log("CLOUD sync ask op=%u daemon=%u error=%d", op, part, error);
	return error;
}

/*
 * Stops following the daemons (the watcher's thread ends) and forgets what
 * they said.
 */
void
se_cloud_sync_close(
	struct se_app *app)
{
	/* The thread that wakes the loop. */
	if (app->cloud.sync.watch != NULL)
		ol_watch_close(app->cloud.sync.watch);
	memset(&app->cloud.sync, 0, sizeof(app->cloud.sync));
}

/* Wakes the loop from the watcher's thread; without an application there is no loop to wake. */
static void
cloud_sync_wake(
	void *context)
{
	/* A post the window's dispatch drops. */
	if (context == NULL)
		return;
	(void)kl_app_post(context, CLOUD_SYNC_POSTED, NULL);
}

/* Takes one answer: a refusal is said under the account for a while. */
static void
cloud_sync_answer(
	struct se_app *app,
	uint32_t request,
	const char *json)
{
	struct se_cloud_sync *sync;
	struct mj_value *root;
	struct se_cloud_account *account;
	int64_t error;
	unsigned index;
	unsigned at;
	int read;
	int differs;

	/* The answer's error, 0 when it could be done. */
	error = 0;
	root = NULL;
	read = ol_json_parse(json, strlen(json), &root);
	if (read != 0)
		return;
	(void)ol_json_integer(root, "error", &error);
	mj_free(root);
	if (error == 0)
		return;

	/* The request it answers. */
	sync = &app->cloud.sync;
	for (at = 0U; at < SE_CLOUD_SENT; at++) {
		if (sync->sent[at].request == request)
			break;
	}
	if (at == SE_CLOUD_SENT || request == 0U)
		return;

	/* Its account, when it is still listed. */
	for (index = 0U; index < app->cloud.count; index++) {
		account = &app->cloud.accounts[index];
		differs = strcmp(account->id, sync->sent[at].id);
		if (differs != 0)
			continue;
		account->failed_until = app->now + SE_CLOUD_FAILED_MS;
		se_log("CLOUD sync account=%u error=%lld", index, (long long)error);
		app->dirty = 1;
		break;
	}
}

/*
 * Sends a request for an account to the running daemons: only to those of
 * the uses turned on when enabled_uses is set, else to all.
 */
static void
cloud_sync_send(
	struct se_app *app,
	unsigned index,
	unsigned op,
	int enabled_uses)
{
	struct se_cloud_sync *sync;
	const struct se_cloud_account *account;
	struct se_cloud_sent *sent;
	char json[SE_CLOUD_ID + 16U];
	uint32_t request;
	unsigned slot;
	unsigned part;
	int error;

	/* An account of the list, with daemons followed. */
	sync = &app->cloud.sync;
	if (sync->watch == NULL || index >= app->cloud.count)
		return;
	account = &app->cloud.accounts[index];

	/* The account named; its identity is the system's own, so it needs no escaping. */
	(void)snprintf(json, sizeof(json), "{\"account\":\"%s\"}", account->id);

	/* Each running daemon. */
	for (slot = 0U; slot < sync->count; slot++) {
		part = sync->parts[slot];
		if (sync->status[part].running == 0)
			continue;
		if (enabled_uses != 0 && (account->uses & (1U << part)) == 0U)
			continue;
		error = ol_watch_send(sync->watch, slot, op, json, &request);
		if (error != 0) {
			se_log("CLOUD sync account=%u error=%d", index, error);
			app->cloud.accounts[index].failed_until = app->now + SE_CLOUD_FAILED_MS;
			continue;
		}
		sent = &sync->sent[sync->next % SE_CLOUD_SENT];
		sent->request = request;
		(void)snprintf(sent->id, sizeof(sent->id), "%s", account->id);
		sync->next++;
		se_log("CLOUD sync account=%u op=%u daemon=%u", index, op, part);
	}

	/* The page says what happens when it is heard. */
	app->dirty = 1;
}

/* Finds an account in a daemon's status; NULL when it has none. */
static const struct ol_status_account *
cloud_sync_entry(
	const struct ol_status *status,
	const char *id)
{
	size_t index;
	int differs;

	/* Each account the daemon reported. */
	for (index = 0U; index < status->count; index++) {
		differs = strcmp(status->accounts[index].id, id);
		if (differs == 0)
			return &status->accounts[index];
	}

	/* The daemon has not taken it up. */
	return NULL;
}

/* Writes a time of a sync: today's by the time alone, another day's by the date. */
static void
cloud_sync_time(
	int64_t when,
	int64_t now,
	char *words,
	size_t size)
{
	const struct tm *local;
	struct tm then_parts;
	struct tm now_parts;
	const struct tm *today;
	time_t then;
	time_t current;
	int same;

	/* The local time of it. */
	words[0] = '\0';
	then = (time_t)when;
	local = localtime_r(&then, &then_parts);
	if (local == NULL)
		return;

	/* Whether it is today's. */
	current = (time_t)now;
	today = localtime_r(&current, &now_parts);
	same = 0;
	if (today != NULL && today->tm_year == local->tm_year && today->tm_yday == local->tm_yday)
		same = 1;
	if (same != 0) {
		(void)strftime(words, size, "%H:%M", local);
		return;
	}
	(void)strftime(words, size, "%Y-%m-%d", local);
}

/* Writes a sentence in its plural form with the count at {1}, and an application's name at {2} when given. */
static void
cloud_sync_count(
	const char *pattern,
	uint64_t count,
	const char *app_name,
	char *text,
	size_t size)
{
	char number[CLOUD_NUMBER];

	/* The number, written into the form of the language. */
	(void)snprintf(number, sizeof(number), "%llu", (unsigned long long)count);
	(void)kl_tr_format(text, size, pattern, number, app_name, (const char *)NULL);
}

/* Writes a count with a comma between each three digits. */
static void
cloud_sync_number(
	int64_t number,
	char *text,
	size_t size)
{
	char digits[CLOUD_NUMBER];
	size_t length;
	size_t used;
	size_t at;

	/* The digits by themselves; a count is never below zero. */
	if (number < 0)
		number = 0;
	(void)snprintf(digits, sizeof(digits), "%lld", (long long)number);
	length = strlen(digits);

	/* Copies them, with a comma before each group of three from the end. */
	used = 0U;
	for (at = 0U; at < length && used + 2U < size; at++) {
		if (at != 0U && (length - at) % 3U == 0U)
			text[used++] = ',';
		text[used++] = digits[at];
	}

	text[used] = '\0';
}

/*
 * Says the work under way of an account: a list of the service (going, or
 * waiting for the service), else the files being sent and fetched.  Returns
 * 1 when text was written.
 */
static int
cloud_sync_work(
	const struct ol_status_account *entry,
	char *text,
	size_t size)
{
	const struct ol_work *work;
	const char *measured;
	const char *counted;
	char done_words[CLOUD_NUMBER];
	char all_words[CLOUD_NUMBER];
	char percent_words[CLOUD_NUMBER];
	int64_t done;
	int64_t all;
	int percent;
	int waiting;
	int failed;

	/* A list under way goes before the files, which may be moving beside it. */
	work = &entry->work;
	if (work->listing != 0) {
		cloud_sync_number(work->list_done, done_words, sizeof(done_words));

		/* The service did not answer, and the list goes on when it does. */
		waiting = strcmp(entry->phase, "waiting");
		failed = strcmp(entry->error, "service");
		if (waiting == 0 && failed == 0) {
			(void)kl_tr_format(text, size, kl_tr("Waiting for the service ({1} items so far)"), done_words, (const char *)NULL);
			return 1;
		}

		/* The whole of the last list, when there was one, says how far this is. */
		percent = ol_work_list_percent(work);
		if (percent >= 0) {
			cloud_sync_number(work->list_total, all_words, sizeof(all_words));
			(void)snprintf(percent_words, sizeof(percent_words), "%d", percent);
			(void)kl_tr_format(text, size, kl_tr("Listing {1} of about {2} items ({3}%)"), done_words, all_words, percent_words, (const char *)NULL);
			return 1;
		}

		/* Succeeded: only the items known so far. */
		(void)kl_tr_format(text, size, kl_tr("Listing {1} items"), done_words, (const char *)NULL);
		return 1;
	}

	/* Nothing being sent or fetched. */
	if (work->up_all <= 0 && work->down_all <= 0)
		return 0;

	/* The words of the way, and its files and percent of bytes; both ways are counted together. */
	if (work->down_all <= 0) {
		done = work->up_files;
		all = work->up_all;
		percent = work->up_percent;
		measured = kl_tr("Uploading {1} of {2} ({3}%)");
		counted = kl_tr("Uploading {1} of {2}");
	} else if (work->up_all <= 0) {
		done = work->down_files;
		all = work->down_all;
		percent = work->down_percent;
		measured = kl_tr("Downloading {1} of {2} ({3}%)");
		counted = kl_tr("Downloading {1} of {2}");
	} else {
		done = work->up_files + work->down_files;
		all = work->up_all + work->down_all;
		percent = work->percent;
		measured = kl_tr("Syncing {1} of {2} ({3}%)");
		counted = kl_tr("Syncing {1} of {2}");
	}

	/* The files through of all of them. */
	cloud_sync_number(done, done_words, sizeof(done_words));
	cloud_sync_number(all, all_words, sizeof(all_words));

	/* Without a percent of the bytes only the files are counted. */
	if (percent < 0) {
		(void)kl_tr_format(text, size, counted, done_words, all_words, (const char *)NULL);
		return 1;
	}
	(void)snprintf(percent_words, sizeof(percent_words), "%d", percent);
	(void)kl_tr_format(text, size, measured, done_words, all_words, percent_words, (const char *)NULL);

	/* Succeeded: the files and the percent are said. */
	return 1;
}

/* Writes the sentence of one of the system's fixed reason words, with what to do when asked. */
static void
cloud_sync_word(
	const char *word,
	int with_next,
	char *text,
	size_t size)
{
	const struct ol_word *entry;

	/* The word's sentences, translated. */
	entry = ol_word_find(word);
	if (with_next == 0) {
		(void)snprintf(text, size, "%s", kl_tr(entry->reason));
		return;
	}
	(void)snprintf(text, size, "%s %s", kl_tr(entry->reason), kl_tr(entry->next));
}
