/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Cloud page's removals: removing an account, turning a use of one off
 * and erasing copies no account uses any more, when the sync daemons keep
 * copies of them on this computer.
 *
 * One popup goes through the steps with the daemons (libonline's ops
 * UNSENT, HOLD, KEEP, FORGET, UNFORGET and RELEASE) and then asks the
 * account service:
 *
 *   CHECK    every daemon that keeps a copy says what has not reached the
 *            service; with nothing, turning off goes straight on
 *   CHOOSE   the user chooses (a copy first, without one, or nothing)
 *   HOLD     the daemons stop syncing
 *   RECOUNT  they count again; what grew since is asked about again
 *   KEEP     the daemons copy what can be copied into a folder of its own
 *   FORGET   they mark their copies to be erased
 *   ACCOUNT  the account service removes the account or turns the use off
 *            (VERIFY when its connection is lost)
 *
 * Any failure before ACCOUNT takes the marks back and releases the daemons,
 * and says why.  When a daemon does not answer, the account may be removed
 * with the copies left (STAY): a token written into each copy's directory
 * first makes any earlier mark of no effect.  A closed popup, a page left
 * or the window's end release what was held.  Nothing is erased here:
 * the daemons erase, after their own checks.
 */

#include "settings.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <sys/random.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* How long the daemons get to answer, how long a busy daemon is asked again to hold, and the time between two tries. */
#define LEAVE_WAIT_MS		90000U
#define LEAVE_BUSY_MS		15000U
#define LEAVE_RETRY_MS		1000U

/* How long a directory a daemon has just renamed is waited for before the removal goes on. */
#define LEAVE_STAY_MS		10000U

/* The most bytes of a directory's account record that is read, and the bytes of a "leave the copy" token. */
#define LEAVE_RECORD_MOST	65536U
#define LEAVE_TOKEN_BYTES	16U

static void leave_act(struct se_app *app, unsigned action);
static void leave_primary(struct se_app *app);
static void leave_choice(struct se_app *app);
static void leave_cancel(struct se_app *app);
static void leave_alarm(struct se_app *app);
static void leave_arm(struct se_app *app);
static void leave_check(struct se_app *app);
static void leave_checked(struct se_app *app);
static void leave_choose(struct se_app *app);
static void leave_body(struct se_app *app, char *body, size_t size);
static void leave_hold(struct se_app *app);
static void leave_recount(struct se_app *app);
static void leave_recounted(struct se_app *app);
static void leave_keep(struct se_app *app);
static void leave_forget(struct se_app *app);
static void leave_account(struct se_app *app);
static void leave_stay(struct se_app *app);
static void leave_mark(struct se_app *app);
static void leave_success(struct se_app *app);
static void leave_failed(struct se_app *app, const char *reason, int retry, int leaving);
static void leave_done(struct se_app *app, const char *message);
static void leave_close(struct se_app *app);
static void leave_rollback(struct se_app *app);
static void leave_counted(struct se_app *app, unsigned part, int error, struct mj_value *root);
static void leave_held(struct se_app *app, unsigned part, int error);
static void leave_kept(struct se_app *app, unsigned part, int error, struct mj_value *root);
static void leave_forgotten(struct se_app *app, unsigned part, int error);
static int leave_send(struct se_app *app, unsigned part, unsigned op, int use, const struct se_cloud_count *forget);
static void leave_title(const struct se_app *app, char *title, size_t size);
static void leave_reason(int error, char *words, size_t size);
static void leave_totals(const struct se_app *app, uint64_t *copy, uint64_t *lost, uint64_t *bytes);
static int leave_first_error(const struct se_app *app);
static int leave_directory(unsigned part, const char *id, char *path, size_t room, char *address, size_t address_room);
static int leave_record(const char *directory, const char *id, char *address, size_t address_room);
static int leave_write_stay(const char *directory);
static void leave_line(char *body, size_t size, const char *line);
static const struct ol_status_account *leave_entry(const struct se_app *app, unsigned part, const char *id);

/*
 * Tells which daemons keep a copy of an account on this computer (bits by
 * use): those whose directory has one recorded for it.
 */
unsigned
se_cloud_leave_found(
	const char *id)
{
	char path[PATH_MAX];
	unsigned part;
	unsigned parts;
	int found;

	/* Each daemon's directory. */
	parts = 0U;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		found = leave_directory(part, id, path, sizeof(path), NULL, 0U);
		if (found != 0)
			parts |= 1U << part;
	}

	/* The daemons with a copy. */
	return parts;
}

/*
 * Starts a removal of the daemons' copies named by parts: of the account
 * (mode REMOVE), of a use turned off (OFF, use its bit) or of copies no
 * account uses (ERASE).  It opens its own popup over whatever was open.
 */
void
se_cloud_leave_begin(
	struct se_app *app,
	unsigned mode,
	const char *id,
	const char *address,
	unsigned service,
	unsigned parts,
	unsigned use)
{
	struct se_cloud_leave *leave;
	char kept_id[SE_CLOUD_ID];
	char kept_address[SE_CLOUD_ADDRESS];

	/* Who, before the popup that may hold these texts goes. */
	(void)snprintf(kept_id, sizeof(kept_id), "%s", id);
	(void)snprintf(kept_address, sizeof(kept_address), "%s", address);

	/* Nothing of an earlier popup or removal is left. */
	se_cloud_dialog_end(app);
	se_cloud_leave_end(app);

	/* The removal. */
	leave = &app->cloud.leave;
	memset(leave, 0, sizeof(*leave));
	leave->mode = mode;
	leave->parts = parts;
	leave->use = use;
	leave->service = service;
	(void)snprintf(leave->id, sizeof(leave->id), "%s", kept_id);
	(void)snprintf(leave->address, sizeof(leave->address), "%s", kept_address);

	/* Its popup, then what the daemons say. */
	se_dialog_open(app, leave_act, NULL);
	leave_check(app);
}

/*
 * Takes a daemon's answer; returns 1 when it was one this removal awaited.
 */
int
se_cloud_leave_reply(
	struct se_app *app,
	unsigned part,
	uint32_t request,
	const char *json)
{
	struct se_cloud_leave *leave;
	struct mj_value *root;
	int64_t error;
	int read;

	/* Only one awaited. */
	leave = &app->cloud.leave;
	if (leave->state == SE_CLOUD_LEAVE_NONE || part >= SE_CLOUD_KINDS)
		return 0;
	if (request == 0U || leave->request[part] != request)
		return 0;
	leave->request[part] = 0U;

	/* What it says; an answer that cannot be read failed. */
	error = 0;
	root = NULL;
	read = ol_json_parse(json, strlen(json), &root);
	if (read != 0) {
		error = EIO;
		root = NULL;
	} else {
		(void)ol_json_integer(root, "error", &error);
	}
	se_log("CLOUD leave state=%u daemon=%u error=%lld", leave->state, part, (long long)error);

	/* By the step. */
	switch (leave->state) {
	case SE_CLOUD_LEAVE_CHECK:
	case SE_CLOUD_LEAVE_RECOUNT:
		leave_counted(app, part, (int)error, root);
		break;
	case SE_CLOUD_LEAVE_HOLD:
		leave_held(app, part, (int)error);
		break;
	case SE_CLOUD_LEAVE_KEEP:
		leave_kept(app, part, (int)error, root);
		break;
	case SE_CLOUD_LEAVE_FORGET:
		leave_forgotten(app, part, (int)error);
		break;
	default:
		break;
	}
	mj_free(root);
	app->dirty = 1;

	/* Succeeded: it was the removal's. */
	return 1;
}

/*
 * Takes the account service's answer this removal awaits; returns 1 when
 * the answer was its own.
 */
int
se_cloud_leave_online(
	struct se_app *app,
	const struct kl_online_answer *answer)
{
	struct se_cloud_leave *leave;
	const struct kl_online_account *account;
	size_t index;
	int differs;
	int there;

	/* Only the request awaited. */
	leave = &app->cloud.leave;
	if (leave->state == SE_CLOUD_LEAVE_NONE || leave->accounts == 0U)
		return 0;
	if (answer->request != leave->accounts)
		return 0;

	/* The end of the removal or of the change of uses. */
	if (leave->state == SE_CLOUD_LEAVE_ACCOUNT && answer->kind == KL_ONLINE_ANSWER_END) {
		leave->accounts = 0U;
		se_log("CLOUD leave account result=%u", answer->result);
		if (answer->result == KL_ONLINE_OK || answer->result == KL_ONLINE_GONE) {
			leave_success(app);
			return 1;
		}
		leave_rollback(app);
		leave_failed(app, kl_tr("The account could not be removed."), 1, 0);
		return 1;
	}

	/* The list asked for after the connection was lost. */
	if (leave->state != SE_CLOUD_LEAVE_VERIFY || answer->kind != KL_ONLINE_ANSWER_ACCOUNTS)
		return 0;
	leave->accounts = 0U;
	if (answer->result != KL_ONLINE_OK) {
		leave_done(app, kl_tr("The result could not be confirmed."));
		return 1;
	}

	/* Whether what was asked has happened. */
	there = 0;
	for (index = 0U; index < answer->account_count; index++) {
		account = answer->accounts[index];
		differs = strcmp(account->id, leave->id);
		if (differs != 0)
			continue;
		if (leave->mode == SE_CLOUD_LEAVE_REMOVE || (account->uses & leave->use) != 0U)
			there = 1;
		break;
	}

	/* Done, or taken back. */
	if (there == 0) {
		leave_success(app);
		return 1;
	}
	leave_rollback(app);
	leave_failed(app, kl_tr("The account could not be removed."), 1, 0);
	return 1;
}

/*
 * Follows a lost connection to the account service: a removal asked of it
 * is checked against the list.
 */
void
se_cloud_leave_lost(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	int error;

	/* Only one that awaits the account service. */
	leave = &app->cloud.leave;
	if (leave->state != SE_CLOUD_LEAVE_ACCOUNT)
		return;

	/* The list says whether it happened. */
	leave->state = SE_CLOUD_LEAVE_VERIFY;
	leave->accounts = 0U;
	error = kl_online_accounts_list(app->cloud.handle, 0U, &leave->accounts);
	if (error != 0)
		leave_done(app, kl_tr("The result could not be confirmed."));
}

/*
 * Takes what the daemons' statuses now say: the copies of accounts no
 * longer listed, and how far a copy being made has come.
 */
void
se_cloud_leave_refresh(
	struct se_app *app)
{
	const struct ol_status_account *entry;
	const struct ol_status *status;
	struct se_cloud *cloud;
	struct se_cloud_leave *leave;
	struct se_cloud_orphan *orphan;
	char path[PATH_MAX];
	char done_words[32];
	char total_words[32];
	char text[SE_DIALOG_ERROR_BYTES];
	int64_t done;
	int64_t total;
	size_t index;
	unsigned part;
	unsigned listed;
	unsigned at;
	int differs;
	int same;

	/* The copies of accounts the list no longer has. */
	cloud = &app->cloud;
	cloud->orphan_count = 0U;
	for (part = 0U; part < SE_CLOUD_KINDS && cloud->listing == SE_CLOUD_LISTED; part++) {
		status = &cloud->sync.status[part];
		for (index = 0U; index < status->count; index++) {
			same = strcmp(status->accounts[index].phase, "missing");
			if (same != 0)
				continue;
			listed = 0U;
			for (at = 0U; at < cloud->count; at++) {
				differs = strcmp(cloud->accounts[at].id, status->accounts[index].id);
				if (differs == 0)
					listed = 1U;
			}
			if (listed != 0U)
				continue;

			/* One card for an account's copies of all daemons. */
			for (at = 0U; at < cloud->orphan_count; at++) {
				differs = strcmp(cloud->orphans[at].id, status->accounts[index].id);
				if (differs == 0)
					break;
			}
			if (at == SE_CLOUD_ORPHANS)
				continue;
			orphan = &cloud->orphans[at];
			if (at == cloud->orphan_count) {
				memset(orphan, 0, sizeof(*orphan));
				(void)snprintf(orphan->id, sizeof(orphan->id), "%s", status->accounts[index].id);
				cloud->orphan_count++;
			}
			orphan->parts |= 1U << part;
			if (orphan->address[0] == '\0')
				(void)leave_directory(part, orphan->id, path, sizeof(path), orphan->address, sizeof(orphan->address));
		}
	}

	/* How far the copy being made has come. */
	leave = &cloud->leave;
	if (leave->state != SE_CLOUD_LEAVE_KEEP)
		return;
	done = 0;
	total = 0;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U)
			continue;
		entry = leave_entry(app, part, leave->id);
		if (entry == NULL || entry->total <= 0)
			continue;
		same = strcmp(entry->phase, "keeping");
		if (same != 0)
			continue;
		done += entry->done;
		total += entry->total;
	}
	if (total <= 0)
		return;

	/* Said in the popup. */
	se_bytes_text((uint64_t)done, done_words, sizeof(done_words));
	se_bytes_text((uint64_t)total, total_words, sizeof(total_words));
	(void)kl_tr_format(text, sizeof(text), kl_tr("Copying... {1} / {2}"), done_words, total_words, (const char *)NULL);
	se_dialog_busy(app, text, 1);
}

/* Gives up a removal under way (the window's end, or another one starting). */
void
se_cloud_leave_end(
	struct se_app *app)
{
	/* Only one under way. */
	if (app->cloud.leave.state != SE_CLOUD_LEAVE_NONE)
		leave_cancel(app);
}

/*
 * Tells which uses of an account that are off still have a copy on this
 * computer, as the daemons say (bits by use).
 */
unsigned
se_cloud_leave_copies(
	const struct se_app *app,
	const struct se_cloud_account *account)
{
	const struct ol_status_account *entry;
	unsigned part;
	unsigned copies;
	int same;

	/* Each use that is off and whose daemon keeps it as missing. */
	copies = 0U;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((account->uses & (1U << part)) != 0U)
			continue;
		entry = leave_entry(app, part, account->id);
		if (entry == NULL)
			continue;
		same = strcmp(entry->phase, "missing");
		if (same == 0)
			copies |= 1U << part;
	}

	/* The uses with a copy left. */
	return copies;
}

/* Hears the popup's buttons, Esc and the alarm. */
static void
leave_act(
	struct se_app *app,
	unsigned action)
{
	/* By what was done. */
	switch (action) {
	case SE_DIALOG_PRIMARY:
		leave_primary(app);
		break;
	case SE_DIALOG_CHOICE:
		leave_choice(app);
		break;
	case SE_DIALOG_CANCEL:
		leave_cancel(app);
		break;
	case SE_DIALOG_ALARM:
		leave_alarm(app);
		break;
	default:
		break;
	}
}

/* Carries out the popup's first button. */
static void
leave_primary(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;

	/* By the step: a choice, or another try. */
	leave = &app->cloud.leave;
	switch (leave->state) {
	case SE_CLOUD_LEAVE_CHOOSE:
		/* A copy already made goes straight on. */
		if (leave->copied != 0) {
			leave_forget(app);
			break;
		}
		leave_totals(app, &copy, &lost, &bytes);
		leave->with_copy = 0;
		if (copy != 0U)
			leave->with_copy = 1;
		leave_hold(app);
		break;
	case SE_CLOUD_LEAVE_FAILED:
		leave_check(app);
		break;
	default:
		leave_close(app);
		break;
	}
}

/* Carries out the popup's second answer. */
static void
leave_choice(
	struct se_app *app)
{
	struct se_cloud_leave *leave;

	/* Without a copy, or leaving the copies where a daemon does not answer. */
	leave = &app->cloud.leave;
	if (leave->state == SE_CLOUD_LEAVE_CHOOSE) {
		leave->with_copy = 0;
		leave_hold(app);
		return;
	}
	if (leave->state == SE_CLOUD_LEAVE_FAILED)
		leave_stay(app);
}

/*
 * Closes the removal's popup: what was held or marked is taken back, unless
 * the account service was asked, when the daemons decide by themselves.
 */
static void
leave_cancel(
	struct se_app *app)
{
	struct se_cloud_leave *leave;

	/* The marks and holds, before the account service was asked. */
	leave = &app->cloud.leave;
	if (leave->state != SE_CLOUD_LEAVE_ACCOUNT && leave->state != SE_CLOUD_LEAVE_VERIFY)
		leave_rollback(app);
	leave_close(app);
}

/* Follows the time a step waits: asks again, or gives up. */
static void
leave_alarm(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	uint64_t now;
	unsigned part;

	/* The time the alarm was set for has come, even when the clock kept is older. */
	leave = &app->cloud.leave;
	now = app->now;
	if (leave->alarm > now)
		now = leave->alarm;

	/* Time to ask a busy daemon, or to look for a directory, again. */
	if (leave->retry != 0U && now >= leave->retry) {
		leave->retry = 0U;
		if (leave->state == SE_CLOUD_LEAVE_STAY) {
			leave_mark(app);
			return;
		}
		for (part = 0U; part < SE_CLOUD_KINDS && leave->state == SE_CLOUD_LEAVE_HOLD; part++) {
			if ((leave->waiting & (1U << part)) == 0U || leave->request[part] != 0U)
				continue;
			(void)leave_send(app, part, OL_OP_HOLD, 1, NULL);
		}
	}

	/* The daemons still awaited have not answered in time. */
	if (leave->deadline != 0U && now >= leave->deadline && leave->waiting != 0U) {
		for (part = 0U; part < SE_CLOUD_KINDS; part++) {
			if ((leave->waiting & (1U << part)) == 0U)
				continue;
			leave->counts[part].error = ENOTCONN;
			leave->request[part] = 0U;
		}
		leave->waiting = 0U;
		leave->deadline = 0U;
		if (leave->state == SE_CLOUD_LEAVE_CHECK) {
			leave_checked(app);
		} else if (leave->state == SE_CLOUD_LEAVE_RECOUNT) {
			leave_recounted(app);
		} else if (leave->state == SE_CLOUD_LEAVE_HOLD) {
			leave_rollback(app);
			leave_failed(app, kl_tr("The sync program does not answer, so items that have not reached the service cannot be checked. Nothing was changed."), 1, 0);
		}
		return;
	}

	/* Still waiting. */
	leave_arm(app);
}

/* Sets the alarm for the next time a step needs to look. */
static void
leave_arm(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	uint64_t next;

	/* The sooner of the retry and the giving up. */
	leave = &app->cloud.leave;
	next = leave->deadline;
	if (leave->retry != 0U && (next == 0U || leave->retry < next))
		next = leave->retry;
	leave->alarm = next;
	se_dialog_alarm(app, next);
}

/* Asks every daemon what has not reached the service. */
static void
leave_check(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char title[SE_DIALOG_TITLE_BYTES];
	unsigned part;
	int error;

	/* A new round: nothing counted, kept or held. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_CHECK;
	leave->with_copy = 0;
	leave->copied = 0;
	leave->leaving = 0;
	leave->kept[0] = '\0';
	leave->retry = 0U;
	memset(leave->counts, 0, sizeof(leave->counts));
	leave->deadline = app->now + LEAVE_WAIT_MS;

	/* Looking, and Cancel. */
	leave_title(app, title, sizeof(title));
	se_dialog_step(app, title, 0U, 0U, "", NULL, 0);
	se_dialog_busy(app, kl_tr("Checking..."), 1);

	/* Each daemon asked; one that cannot be asked does not answer. */
	leave->waiting = leave->parts;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U)
			continue;
		error = leave_send(app, part, OL_OP_UNSENT, 0, NULL);
		if (error != 0) {
			leave->counts[part].error = error;
			leave->waiting &= ~(1U << part);
		}
	}

	/* Answered already, or waited for. */
	if (leave->waiting == 0U) {
		leave_checked(app);
		return;
	}
	leave_arm(app);
}

/* Takes what every daemon said: why it cannot go on, or the question. */
static void
leave_checked(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char reason[SE_DIALOG_ERROR_BYTES];
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	int error;
	int may_leave;

	/* A daemon that could not say: its files in use, or why not. */
	leave = &app->cloud.leave;
	leave->deadline = 0U;
	se_dialog_alarm(app, 0U);
	error = leave_first_error(app);
	if (error != 0) {
		leave_reason(error, reason, sizeof(reason));
		may_leave = 0;
		if (error != EBUSY && leave->mode != SE_CLOUD_LEAVE_ERASE)
			may_leave = 1;
		leave_failed(app, reason, 1, may_leave);
		return;
	}

	/* A daemon stayed busy while it was asked to hold: said, not asked over and over. */
	if (leave->after_busy != 0) {
		leave->after_busy = 0;
		leave_reason(EBUSY, reason, sizeof(reason));
		leave_failed(app, reason, 1, 0);
		return;
	}

	/* A use with nothing to lose is turned off without a question. */
	leave_totals(app, &copy, &lost, &bytes);
	if (copy == 0U && lost == 0U && leave->mode == SE_CLOUD_LEAVE_OFF) {
		leave_hold(app);
		return;
	}
	leave_choose(app);
}

/* Asks the user what to do with what has not reached the service. */
static void
leave_choose(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char title[SE_DIALOG_TITLE_BYTES];
	char body[SE_DIALOG_BODY_BYTES];
	char note[SE_DIALOG_NOTE_BYTES];
	char count[32];
	const char *primary;
	const char *word;
	const char *pattern;
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	int offer;

	/* What is shown is what was agreed to. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_CHOOSE;
	leave->deadline = 0U;
	leave_totals(app, &copy, &lost, &bytes);
	leave->shown_copy = copy;
	leave->shown_lost = lost;

	/* The first button: with a copy when something can be copied and none is made yet. */
	offer = 0;
	if (copy != 0U && leave->copied == 0)
		offer = 1;
	primary = kl_tr("Remove Account");
	if (offer != 0)
		primary = kl_tr("Copy and Remove");
	if (leave->mode == SE_CLOUD_LEAVE_OFF) {
		primary = kl_tr("Turn Off");
		if (offer != 0)
			primary = kl_tr("Copy and Turn Off");
	}
	if (leave->mode == SE_CLOUD_LEAVE_ERASE) {
		primary = kl_tr("Erase the Copy");
		if (offer != 0)
			primary = kl_tr("Copy and Erase");
	}

	/* The question. */
	leave_title(app, title, sizeof(title));
	leave_body(app, body, sizeof(body));
	se_dialog_step(app, title, 0U, 0U, body, primary, 0);

	/* A copy offered: the second answer goes without one, and what that loses is said above it. */
	if (offer != 0) {
		(void)snprintf(count, sizeof(count), "%llu", (unsigned long long)(copy + lost));
		pattern = kl_trn("Without a copy, {1} item is lost. This cannot be undone.", "Without a copy, {1} items are lost. This cannot be undone.", (unsigned long)(copy + lost));
		note[0] = '\0';
		leave_line(note, sizeof(note), kl_tr("They are kept in a local folder and are not sent."));
		body[0] = '\0';
		(void)kl_tr_format(body, sizeof(body), pattern, count, (const char *)NULL);
		leave_line(note, sizeof(note), body);
		word = kl_tr("Remove Without Copying");
		if (leave->mode == SE_CLOUD_LEAVE_OFF)
			word = kl_tr("Turn Off Without Copying");
		if (leave->mode == SE_CLOUD_LEAVE_ERASE)
			word = kl_tr("Erase Without Copying");
		se_dialog_choice(app, word, note);
		return;
	}

	/* Something is lost: it is chosen by a button, not by Enter. */
	if (lost != 0U)
		se_dialog_deliberate(app);
}

/* Writes what the question says: what is erased, what has not arrived, what would be lost. */
static void
leave_body(
	struct se_app *app,
	char *body,
	size_t size)
{
	const struct se_cloud_leave *leave;
	char line[SE_DIALOG_ERROR_BYTES];
	char count[32];
	char amount[32];
	const char *pattern;
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	uint64_t mine;
	unsigned part;

	/* What happens to the copies. */
	leave = &app->cloud.leave;
	body[0] = '\0';
	leave_line(body, size, kl_tr("The copies of mail, events and files on this computer are erased. What is stored at the service stays there."));
	leave_totals(app, &copy, &lost, &bytes);

	/* What has not reached the service and can be copied, a line for each daemon's. */
	if (copy != 0U && leave->copied == 0) {
		(void)snprintf(count, sizeof(count), "%llu", (unsigned long long)copy);
		se_bytes_text(bytes, amount, sizeof(amount));
		pattern = kl_trn("{1} item ({2}) has not reached the service yet.", "{1} items ({2}) have not reached the service yet.", (unsigned long)copy);
		(void)kl_tr_format(line, sizeof(line), pattern, count, amount, (const char *)NULL);
		leave_line(body, size, line);
		for (part = 0U; part < SE_CLOUD_KINDS; part++) {
			mine = leave->counts[part].copy;
			if (mine == 0U)
				continue;
			(void)snprintf(count, sizeof(count), "%llu", (unsigned long long)mine);
			if (part == 0U) {
				pattern = kl_trn("{1} draft or message waiting to be sent", "{1} drafts and messages waiting to be sent", (unsigned long)mine);
			} else if (part == 1U) {
				pattern = kl_trn("{1} event", "{1} events", (unsigned long)mine);
			} else {
				pattern = kl_trn("{1} file", "{1} files", (unsigned long)mine);
			}
			(void)kl_tr_format(line, sizeof(line), pattern, count, (const char *)NULL);
			leave_line(body, size, line);
		}
	}

	/* What cannot be copied. */
	if (lost != 0U) {
		(void)snprintf(count, sizeof(count), "%llu", (unsigned long long)lost);
		pattern = kl_trn("{1} change such as read marks, moves and deletions cannot be copied and will be lost.", "{1} changes such as read marks, moves and deletions cannot be copied and will be lost.", (unsigned long)lost);
		(void)kl_tr_format(line, sizeof(line), pattern, count, (const char *)NULL);
		leave_line(body, size, line);
	}

	/* What removing the account does besides. */
	if (leave->mode == SE_CLOUD_LEAVE_REMOVE) {
		se_cloud_dialog_vendor_text(leave->service, line, sizeof(line));
		leave_line(body, size, line);
	}
}

/* Stops the daemons' syncing while the copies are copied and marked. */
static void
leave_hold(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	unsigned part;
	int error;

	/* Waited for, and asked again while a daemon is busy. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_HOLD;
	leave->deadline = app->now + LEAVE_WAIT_MS;
	leave->busy_until = app->now + LEAVE_BUSY_MS;
	leave->retry = 0U;
	leave->waiting = leave->parts;
	se_dialog_busy(app, kl_tr("Checking..."), 1);

	/* Each daemon asked. */
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U)
			continue;
		error = leave_send(app, part, OL_OP_HOLD, 1, NULL);
		if (error != 0) {
			leave_rollback(app);
			leave_failed(app, kl_tr("The sync program does not answer, so items that have not reached the service cannot be checked. Nothing was changed."), 1, 0);
			return;
		}
	}
	leave_arm(app);
}

/* Takes a daemon's answer to HOLD. */
static void
leave_held(
	struct se_app *app,
	unsigned part,
	int error)
{
	struct se_cloud_leave *leave;
	char reason[SE_DIALOG_ERROR_BYTES];

	/* Holding: once all do, they count again. */
	leave = &app->cloud.leave;
	if (error == 0) {
		leave->waiting &= ~(1U << part);
		if (leave->waiting == 0U)
			leave_recount(app);
		return;
	}

	/* Busy for a while: asked again in a moment. */
	if (error == EBUSY && app->now < leave->busy_until) {
		leave->retry = app->now + LEAVE_RETRY_MS;
		leave_arm(app);
		return;
	}

	/* Busy too long: all released, and asked what stands in the way. */
	leave_rollback(app);
	if (error == EBUSY) {
		leave->after_busy = 1;
		leave_check(app);
		return;
	}
	leave_reason(error, reason, sizeof(reason));
	leave_failed(app, reason, 1, 0);
}

/* Asks the held daemons to count again. */
static void
leave_recount(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	unsigned part;
	int error;

	/* Waited for. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_RECOUNT;
	leave->deadline = app->now + LEAVE_WAIT_MS;
	leave->retry = 0U;
	leave->waiting = leave->parts;

	/* Each daemon asked. */
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U)
			continue;
		error = leave_send(app, part, OL_OP_UNSENT, 0, NULL);
		if (error != 0) {
			leave->counts[part].error = error;
			leave->waiting &= ~(1U << part);
		}
	}
	if (leave->waiting == 0U) {
		leave_recounted(app);
		return;
	}
	leave_arm(app);
}

/* Takes the second count: asks again when more would be lost than was agreed to, else copies or marks. */
static void
leave_recounted(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char reason[SE_DIALOG_ERROR_BYTES];
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	int error;

	/* A daemon that could not count: all released. */
	leave = &app->cloud.leave;
	leave->deadline = 0U;
	se_dialog_alarm(app, 0U);
	error = leave_first_error(app);
	if (error != 0) {
		leave_rollback(app);
		leave_reason(error, reason, sizeof(reason));
		leave_failed(app, reason, 1, 0);
		return;
	}

	/* More than was shown: asked again. */
	leave_totals(app, &copy, &lost, &bytes);
	if ((leave->with_copy == 0 || copy == 0U) && (copy > leave->shown_copy || lost > leave->shown_lost)) {
		leave_choose(app);
		return;
	}

	/* A copy first when chosen, else straight to the marks. */
	if (leave->with_copy != 0 && copy != 0U) {
		leave_keep(app);
		return;
	}
	leave_forget(app);
}

/* Asks the daemons with something to copy to copy it. */
static void
leave_keep(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char text[SE_DIALOG_ERROR_BYTES];
	char done_words[32];
	char total_words[32];
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	unsigned part;
	int error;

	/* Copying, which may be cancelled; no time limit. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_KEEP;
	leave->deadline = 0U;
	leave->retry = 0U;
	leave->waiting = 0U;
	se_dialog_alarm(app, 0U);
	leave_totals(app, &copy, &lost, &bytes);
	se_bytes_text(0U, done_words, sizeof(done_words));
	se_bytes_text(bytes, total_words, sizeof(total_words));
	(void)kl_tr_format(text, sizeof(text), kl_tr("Copying... {1} / {2}"), done_words, total_words, (const char *)NULL);
	se_dialog_busy(app, text, 1);

	/* Each daemon with something to copy. */
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if (leave->counts[part].copy == 0U)
			continue;
		error = leave_send(app, part, OL_OP_KEEP, 0, NULL);
		if (error != 0) {
			leave_rollback(app);
			leave_failed(app, kl_tr("The items could not be copied. Nothing was changed."), 1, 0);
			return;
		}
		leave->waiting |= 1U << part;
	}
}

/* Takes a daemon's answer to KEEP: the folder's name, and what was lost since. */
static void
leave_kept(
	struct se_app *app,
	unsigned part,
	int error,
	struct mj_value *root)
{
	struct se_cloud_leave *leave;
	struct se_cloud_count *count;
	char reason[SE_DIALOG_ERROR_BYTES];
	char remains[SE_DIALOG_ERROR_BYTES];
	const char *name;
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
	int64_t through;
	int64_t lost_now;
	size_t length;

	/* A copy that failed: all released; a copy made before stays. */
	leave = &app->cloud.leave;
	if (error != 0) {
		leave_rollback(app);
		if (error == ENOSPC) {
			(void)snprintf(reason, sizeof(reason), "%s", kl_tr("There is not enough space for the copy. Nothing was changed."));
		} else {
			(void)snprintf(reason, sizeof(reason), "%s", kl_tr("The items could not be copied. Nothing was changed."));
		}
		if (leave->kept[0] != '\0') {
			(void)kl_tr_format(remains, sizeof(remains), kl_tr("The copy in {1} remains."), leave->kept, (const char *)NULL);
			leave_line(reason, sizeof(reason), remains);
		}
		leave_failed(app, reason, 1, 0);
		return;
	}

	/* The folder's name, kept to be told. */
	name = ol_json_text(root, "name");
	if (name != NULL && name[0] != '\0') {
		length = strlen(leave->kept);
		if (length != 0U)
			(void)snprintf(leave->kept + length, sizeof(leave->kept) - length, ", %s", name);
		if (length == 0U)
			(void)snprintf(leave->kept, sizeof(leave->kept), "%s", name);
	}

	/* How far this daemon counted, and what is now lost. */
	count = &leave->counts[part];
	through = count->through;
	(void)ol_json_integer(root, "through", &through);
	count->through = through;
	lost_now = (int64_t)count->lost;
	(void)ol_json_integer(root, "lost", &lost_now);
	if (lost_now >= 0)
		count->lost = (uint64_t)lost_now;

	/* Once all copies are made: more lost than shown is asked about again. */
	leave->waiting &= ~(1U << part);
	if (leave->waiting != 0U)
		return;
	leave->copied = 1;
	leave_totals(app, &copy, &lost, &bytes);
	if (lost > leave->shown_lost) {
		leave_choose(app);
		return;
	}
	leave_forget(app);
}

/* Asks the daemons to mark their copies to be erased; from here it cannot be cancelled. */
static void
leave_forget(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	const char *words;
	unsigned part;
	int error;

	/* Removing. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_FORGET;
	leave->deadline = 0U;
	leave->retry = 0U;
	leave->waiting = leave->parts;
	words = kl_tr("Removing the account...");
	if (leave->mode == SE_CLOUD_LEAVE_OFF)
		words = kl_tr("Turning off...");
	if (leave->mode == SE_CLOUD_LEAVE_ERASE)
		words = kl_tr("Erasing the copy...");
	se_dialog_alarm(app, 0U);
	se_dialog_busy(app, words, 0);

	/* Each daemon asked, with how far it counted. */
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U)
			continue;
		error = leave_send(app, part, OL_OP_FORGET, 0, &leave->counts[part]);
		if (error != 0) {
			leave_rollback(app);
			leave_failed(app, kl_tr("The account could not be removed."), 1, 0);
			return;
		}
	}
}

/* Takes a daemon's answer to FORGET. */
static void
leave_forgotten(
	struct se_app *app,
	unsigned part,
	int error)
{
	struct se_cloud_leave *leave;
	char reason[SE_DIALOG_ERROR_BYTES];

	/* Something came after the count, or the copy is to be left: all taken back, asked again. */
	leave = &app->cloud.leave;
	if (error == EAGAIN || error == ECANCELED) {
		leave_rollback(app);
		leave_check(app);
		return;
	}
	if (error != 0) {
		leave_rollback(app);
		leave_reason(error, reason, sizeof(reason));
		leave_failed(app, reason, 1, 0);
		return;
	}

	/* Once all are marked, the account service is asked. */
	leave->waiting &= ~(1U << part);
	if (leave->waiting != 0U)
		return;
	if (leave->mode == SE_CLOUD_LEAVE_ERASE) {
		leave_success(app);
		return;
	}
	leave_account(app);
}

/* Asks the account service to remove the account, or to turn the use off. */
static void
leave_account(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	const struct se_cloud_account *account;
	unsigned index;
	int differs;
	int error;

	/* Asked. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_ACCOUNT;
	leave->accounts = 0U;
	se_dialog_busy(app, kl_tr("Removing the account..."), 0);
	error = EIO;
	if (leave->mode == SE_CLOUD_LEAVE_REMOVE && app->cloud.handle != NULL) {
		error = kl_online_accounts_remove(app->cloud.handle, leave->id, &leave->accounts);
	} else if (app->cloud.handle != NULL) {
		/* The account's uses with this one off. */
		account = NULL;
		for (index = 0U; index < app->cloud.count; index++) {
			differs = strcmp(app->cloud.accounts[index].id, leave->id);
			if (differs == 0)
				account = &app->cloud.accounts[index];
		}
		if (account == NULL) {
			leave_success(app);
			return;
		}
		se_dialog_busy(app, kl_tr("Turning off..."), 0);
		error = kl_online_accounts_set_uses(app->cloud.handle, leave->id, account->uses & ~leave->use, &leave->accounts);
	}

	/* Not asked: taken back. */
	if (error != 0) {
		se_log("CLOUD leave account error=%d", error);
		leave->accounts = 0U;
		leave_rollback(app);
		leave_failed(app, kl_tr("The account could not be removed."), 1, 0);
	}
}

/* Releases the daemons that answer and goes on with the copies left where they are. */
static void
leave_stay(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	unsigned part;

	/* The daemons that answered take back what they held. */
	leave = &app->cloud.leave;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->parts & (1U << part)) == 0U || leave->counts[part].error != 0)
			continue;
		(void)leave_send(app, part, OL_OP_UNFORGET, 0, NULL);
		(void)leave_send(app, part, OL_OP_RELEASE, 0, NULL);
		leave->request[part] = 0U;
	}

	/* A token into every copy before the account goes. */
	leave->state = SE_CLOUD_LEAVE_STAY;
	leave->leaving = 1;
	leave->waiting = leave->parts;
	leave->deadline = app->now + LEAVE_STAY_MS;
	leave->retry = 0U;
	se_dialog_busy(app, kl_tr("Removing the account..."), 0);
	leave_mark(app);
}

/*
 * Writes the "leave the copy" token into each copy's directory, waiting a
 * while for one a daemon has just renamed, then asks the account service.
 * A token that cannot be written stops the removal.
 */
static void
leave_mark(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char path[PATH_MAX];
	uint64_t now;
	unsigned part;
	int found;
	int error;

	/* Each copy still without one. */
	leave = &app->cloud.leave;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->waiting & (1U << part)) == 0U)
			continue;
		found = leave_directory(part, leave->id, path, sizeof(path), NULL, 0U);
		if (found == 0)
			continue;
		error = leave_write_stay(path);
		if (error == ENOENT)
			continue;
		if (error != 0) {
			se_log("CLOUD leave stay daemon=%u error=%d", part, error);
			se_dialog_alarm(app, 0U);
			leave_failed(app, kl_tr("This computer cannot save, so the account cannot be removed. Free some space. Nothing was changed."), 1, 0);
			return;
		}
		leave->waiting &= ~(1U << part);
	}

	/* A directory not there yet is looked for again for a while. */
	now = app->now;
	if (leave->alarm > now)
		now = leave->alarm;
	if (leave->waiting != 0U && now < leave->deadline) {
		leave->retry = now + LEAVE_RETRY_MS;
		leave_arm(app);
		return;
	}

	/* Marked (or the copy is gone already): the account goes. */
	leave->waiting = 0U;
	leave->deadline = 0U;
	se_dialog_alarm(app, 0U);
	leave_account(app);
}

/* Ends a removal that happened, saying where a copy went or that it stays. */
static void
leave_success(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	char message[SE_DIALOG_BODY_BYTES];
	unsigned index;
	int differs;

	/* The daemons erase their marked copies; nothing is taken back now. */
	leave = &app->cloud.leave;
	leave->held = 0U;
	leave->forgot = 0U;
	se_log("CLOUD leave done mode=%u", leave->mode);

	/* The switch of a use turned off, until the list says so. */
	for (index = 0U; index < app->cloud.count && leave->mode == SE_CLOUD_LEAVE_OFF; index++) {
		differs = strcmp(app->cloud.accounts[index].id, leave->id);
		if (differs == 0)
			app->cloud.accounts[index].uses &= ~leave->use;
	}

	/* Where the copy went, or that it stays. */
	if (leave->kept[0] != '\0') {
		(void)kl_tr_format(message, sizeof(message), kl_tr("Copied to: {1}"), leave->kept, (const char *)NULL);
		leave_done(app, message);
		return;
	}
	if (leave->leaving != 0) {
		leave_done(app, kl_tr("The copy stays. You can erase it on this page."));
		return;
	}
	leave_close(app);
}

/*
 * Says why the removal cannot go on; Try Again when retry is set, and the
 * second answer that leaves the copies when leaving is set.
 */
static void
leave_failed(
	struct se_app *app,
	const char *reason,
	int retry,
	int leaving)
{
	struct se_cloud_leave *leave;
	char title[SE_DIALOG_TITLE_BYTES];
	const char *primary;
	const char *word;

	/* The reason under the title. */
	leave = &app->cloud.leave;
	leave->state = SE_CLOUD_LEAVE_FAILED;
	leave->deadline = 0U;
	leave->retry = 0U;
	leave->waiting = 0U;
	primary = NULL;
	if (retry != 0)
		primary = kl_tr("Try Again");
	leave_title(app, title, sizeof(title));
	se_dialog_step(app, title, 0U, 0U, reason, primary, 0);

	/* Leaving the copies, when a daemon cannot say what is left. */
	if (leaving == 0)
		return;
	word = kl_tr("Remove and Leave the Copy");
	if (leave->mode == SE_CLOUD_LEAVE_OFF)
		word = kl_tr("Turn Off and Leave the Copy");
	se_dialog_choice(app, word, kl_tr("Nothing is erased. You can erase the copy later on this page."));
}

/* Says the end of a removal, with Close alone. */
static void
leave_done(
	struct se_app *app,
	const char *message)
{
	char title[SE_DIALOG_TITLE_BYTES];

	/* The message under the title. */
	app->cloud.leave.state = SE_CLOUD_LEAVE_DONE;
	app->cloud.leave.waiting = 0U;
	leave_title(app, title, sizeof(title));
	se_dialog_step(app, title, 0U, 0U, message, NULL, 0);
}

/* Closes the removal's popup and forgets it. */
static void
leave_close(
	struct se_app *app)
{
	/* Nothing awaited any more. */
	memset(&app->cloud.leave, 0, sizeof(app->cloud.leave));
	se_dialog_close(app);
}

/* Takes back every mark sent and releases every hold sent. */
static void
leave_rollback(
	struct se_app *app)
{
	struct se_cloud_leave *leave;
	unsigned part;

	/* Marks first, then holds, in the order each daemon reads them; their answers are not waited for. */
	leave = &app->cloud.leave;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((leave->forgot & (1U << part)) != 0U)
			(void)leave_send(app, part, OL_OP_UNFORGET, 0, NULL);
		if ((leave->held & (1U << part)) != 0U)
			(void)leave_send(app, part, OL_OP_RELEASE, 0, NULL);
		leave->request[part] = 0U;
	}

	/* Nothing held or marked, nothing awaited. */
	leave->held = 0U;
	leave->forgot = 0U;
	leave->waiting = 0U;
	leave->retry = 0U;
}

/* Takes a daemon's count. */
static void
leave_counted(
	struct se_app *app,
	unsigned part,
	int error,
	struct mj_value *root)
{
	struct se_cloud_leave *leave;
	struct se_cloud_count *count;
	const char *stay;
	int64_t value;
	int again;

	/* Not connected yet: asked again while there is time. */
	leave = &app->cloud.leave;
	count = &leave->counts[part];
	if (error == ENOTCONN && leave->state == SE_CLOUD_LEAVE_CHECK && app->now < leave->deadline) {
		again = leave_send(app, part, OL_OP_UNSENT, 0, NULL);
		if (again == 0)
			return;
	}

	/* What it counted. */
	memset(count, 0, sizeof(*count));
	count->error = error;
	if (error == 0) {
		value = 0;
		(void)ol_json_integer(root, "through", &value);
		count->through = value;
		stay = ol_json_text(root, "stay");
		if (stay != NULL)
			(void)snprintf(count->stay, sizeof(count->stay), "%s", stay);
		value = 0;
		(void)ol_json_integer(root, "copy", &value);
		if (value > 0)
			count->copy = (uint64_t)value;
		value = 0;
		(void)ol_json_integer(root, "lost", &value);
		if (value > 0)
			count->lost = (uint64_t)value;
		value = 0;
		(void)ol_json_integer(root, "bytes", &value);
		if (value > 0)
			count->bytes = (uint64_t)value;
	}

	/* Once all have answered. */
	leave->waiting &= ~(1U << part);
	if (leave->waiting != 0U)
		return;
	if (leave->state == SE_CLOUD_LEAVE_CHECK) {
		leave_checked(app);
		return;
	}
	leave_recounted(app);
}

/*
 * Sends one request for the account to a daemon and remembers the number
 * awaited: HOLD names whether a use is turned off, FORGET how far the daemon
 * counted and the token it read.  Returns 0 or the error of sending.
 */
static int
leave_send(
	struct se_app *app,
	unsigned part,
	unsigned op,
	int use,
	const struct se_cloud_count *forget)
{
	struct se_cloud_leave *leave;
	struct mj_value *root;
	char *json;
	size_t length;
	uint32_t request;
	int error;

	/* The account named. */
	leave = &app->cloud.leave;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "account", leave->id);

	/* Whether a use alone goes. */
	if (error == 0 && use != 0)
		error = ol_json_set_integer(root, "use", leave->use != 0U ? 1 : 0);

	/* How far it counted, and the token read then. */
	if (error == 0 && forget != NULL)
		error = ol_json_set_integer(root, "through", forget->through);
	if (error == 0 && forget != NULL)
		error = ol_json_set_text(root, "stay", forget->stay);

	/* Written and sent. */
	json = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(root, &json, &length);
	mj_free(root);
	request = 0U;
	if (error == 0)
		error = se_cloud_sync_ask(app, part, op, json, &request);
	free(json);
	if (error != 0)
		return error;

	/* Awaited, and noted as held or marked. */
	leave->request[part] = request;
	if (op == OL_OP_HOLD)
		leave->held |= 1U << part;
	if (op == OL_OP_FORGET)
		leave->forgot |= 1U << part;
	return 0;
}

/* Writes the popup's title, by what the removal takes away. */
static void
leave_title(
	const struct se_app *app,
	char *title,
	size_t size)
{
	const struct se_cloud_leave *leave;
	const char *address;
	const char *use;
	unsigned part;

	/* The account by its address. */
	leave = &app->cloud.leave;
	address = leave->address;
	if (address[0] == '\0')
		address = kl_tr("an account not in the list");

	/* A use turned off is named. */
	if (leave->mode == SE_CLOUD_LEAVE_OFF) {
		use = "";
		for (part = 0U; part < SE_CLOUD_KINDS; part++) {
			if (leave->use == (1U << part))
				use = se_cloud_use_name(part);
		}
		(void)kl_tr_format(title, size, kl_tr("Turn off {2} for {1}?"), address, use, (const char *)NULL);
		return;
	}
	if (leave->mode == SE_CLOUD_LEAVE_ERASE) {
		(void)kl_tr_format(title, size, kl_tr("Erase the copy of {1}?"), address, (const char *)NULL);
		return;
	}
	(void)kl_tr_format(title, size, kl_tr("Remove {1}?"), address, (const char *)NULL);
}

/* Writes why a daemon could not do what was asked. */
static void
leave_reason(
	int error,
	char *words,
	size_t size)
{
	const struct ol_word *word;

	/* Files still being written. */
	if (error == EBUSY) {
		(void)snprintf(words, size, "%s", kl_tr("Some files are in use. Close them and try again. Nothing was changed."));
		return;
	}

	/* A record a newer system made. */
	if (error == ENOTSUP) {
		word = ol_word_find("newer");
		(void)snprintf(words, size, "%s %s", kl_tr(word->reason), kl_tr(word->next));
		return;
	}

	/* A full disk. */
	if (error == ENOSPC) {
		(void)snprintf(words, size, "%s", kl_tr("This computer cannot save, so the account cannot be removed. Free some space. Nothing was changed."));
		return;
	}

	/* Anything else: the program does not answer. */
	(void)snprintf(words, size, "%s", kl_tr("The sync program does not answer, so items that have not reached the service cannot be checked. Nothing was changed."));
}

/* Adds up what the daemons counted. */
static void
leave_totals(
	const struct se_app *app,
	uint64_t *copy,
	uint64_t *lost,
	uint64_t *bytes)
{
	const struct se_cloud_count *count;
	unsigned part;

	/* Each daemon asked. */
	*copy = 0U;
	*lost = 0U;
	*bytes = 0U;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((app->cloud.leave.parts & (1U << part)) == 0U)
			continue;
		count = &app->cloud.leave.counts[part];
		*copy += count->copy;
		*lost += count->lost;
		*bytes += count->bytes;
	}
}

/* Gives the error that says most about why a count failed: files in use only when nothing else is wrong. */
static int
leave_first_error(
	const struct se_app *app)
{
	unsigned part;
	int error;
	int first;

	/* Each daemon asked. */
	first = 0;
	for (part = 0U; part < SE_CLOUD_KINDS; part++) {
		if ((app->cloud.leave.parts & (1U << part)) == 0U)
			continue;
		error = app->cloud.leave.counts[part].error;
		if (error == 0)
			continue;
		if (first == 0 || first == EBUSY)
			first = error;
	}

	/* The error, or none. */
	return first;
}

/*
 * Finds the directory of an account a daemon keeps, by the identity its
 * record names; gives its path, and its address when asked.  Returns 1
 * when there is one.
 */
static int
leave_directory(
	unsigned part,
	const char *id,
	char *path,
	size_t room,
	char *address,
	size_t address_room)
{
	const struct dirent *entry;
	const char *home;
	const char *kind;
	char base[PATH_MAX];
	DIR *directory;
	int written;
	int passed;
	int found;

	/* The daemon's directory, without making it. */
	home = getenv("HOME");
	kind = se_cloud_sync_kind(part);
	if (home == NULL || home[0] != '/')
		return 0;
	written = snprintf(base, sizeof(base), "%s/.local/share/keiland/%s", home, kind);
	if (written < 0 || (size_t)written >= sizeof(base))
		return 0;
	directory = opendir(base);
	if (directory == NULL)
		return 0;

	/* Each account kept; one being erased is not one. */
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		passed = strncmp(entry->d_name, "gone-", 5U);
		if (passed == 0)
			continue;
		passed = strncmp(entry->d_name, "purge-", 6U);
		if (passed == 0)
			continue;
		written = snprintf(path, room, "%s/%s", base, entry->d_name);
		if (written < 0 || (size_t)written >= room)
			continue;
		found = leave_record(path, id, address, address_room);
		if (found != 0)
			break;
	}
	(void)closedir(directory);

	/* Whether one was found. */
	return found;
}

/* Reads a directory's account record; returns 1 when it is of this identity, and gives its address when asked. */
static int
leave_record(
	const char *directory,
	const char *id,
	char *address,
	size_t address_room)
{
	char path[PATH_MAX];
	char *bytes;
	struct mj_value *root;
	const char *recorded;
	const char *named;
	ssize_t got;
	int written;
	int differs;
	int read_error;
	int fd;
	int found;

	/* The record, without following a link. */
	written = snprintf(path, sizeof(path), "%s/account.json", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return 0;
	bytes = malloc(LEAVE_RECORD_MOST);
	if (bytes == NULL) {
		(void)close(fd);
		return 0;
	}
	got = read(fd, bytes, LEAVE_RECORD_MOST);
	(void)close(fd);
	if (got <= 0) {
		free(bytes);
		return 0;
	}

	/* Its identity and address. */
	root = NULL;
	read_error = ol_json_parse(bytes, (size_t)got, &root);
	free(bytes);
	if (read_error != 0)
		return 0;
	found = 0;
	recorded = ol_json_text(root, "id");
	if (recorded != NULL) {
		differs = strcmp(recorded, id);
		if (differs == 0)
			found = 1;
	}
	named = ol_json_text(root, "address");
	if (found != 0 && address != NULL && named != NULL)
		(void)snprintf(address, address_room, "%s", named);
	mj_free(root);

	/* Whether it is the one. */
	return found;
}

/*
 * Writes a new "leave the copy" token into an account's directory, so no
 * mark made before has effect: a temporary file synced, renamed to
 * stay.json, and the directory synced.  Returns 0 or the error.
 */
static int
leave_write_stay(
	const char *directory)
{
	unsigned char random[LEAVE_TOKEN_BYTES];
	char text[2U * LEAVE_TOKEN_BYTES + 16U];
	char temporary[PATH_MAX];
	char path[PATH_MAX];
	struct stat status;
	ssize_t got;
	ssize_t put;
	size_t length;
	unsigned index;
	int written;
	int error;
	int fd;

	/* A token of random digits. */
	got = getrandom(random, sizeof(random), 0U);
	if (got != (ssize_t)sizeof(random))
		return EIO;
	(void)snprintf(text, sizeof(text), "{\"token\":\"");
	length = strlen(text);
	for (index = 0U; index < LEAVE_TOKEN_BYTES; index++) {
		(void)snprintf(text + length, sizeof(text) - length, "%02x", random[index]);
		length += 2U;
	}
	(void)snprintf(text + length, sizeof(text) - length, "\"}");
	length = strlen(text);

	/* The two names. */
	written = snprintf(temporary, sizeof(temporary), "%s/stay.json.tmp", directory);
	if (written < 0 || (size_t)written >= sizeof(temporary))
		return ENAMETOOLONG;
	written = snprintf(path, sizeof(path), "%s/stay.json", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Written and synced under the temporary name. */
	fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	error = 0;
	put = write(fd, text, length);
	if (put != (ssize_t)length)
		error = EIO;
	if (put < 0)
		error = errno;
	if (error == 0) {
		written = fsync(fd);
		if (written != 0)
			error = errno;
	}
	(void)close(fd);
	if (error != 0)
		return error;

	/* Named, and the name synced. */
	written = rename(temporary, path);
	if (written != 0)
		return errno;
	fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	written = fsync(fd);
	if (written != 0)
		error = errno;
	(void)close(fd);
	if (error != 0)
		return error;

	/* There at the path a daemon reads. */
	written = stat(path, &status);
	if (written != 0)
		return errno;
	return 0;
}

/* Adds a line to a text of lines. */
static void
leave_line(
	char *body,
	size_t size,
	const char *line)
{
	size_t length;

	/* After a newline, when something is there. */
	length = strlen(body);
	if (length + 1U >= size)
		return;
	if (length != 0U)
		(void)snprintf(body + length, size - length, "\n%s", line);
	if (length == 0U)
		(void)snprintf(body, size, "%s", line);
}

/* Finds an account in a daemon's status; NULL when it has none. */
static const struct ol_status_account *
leave_entry(
	const struct se_app *app,
	unsigned part,
	const char *id)
{
	const struct ol_status *status;
	size_t index;
	int differs;

	/* Each account the daemon reported. */
	status = &app->cloud.sync.status[part];
	for (index = 0U; index < status->count; index++) {
		differs = strcmp(status->accounts[index].id, id);
		if (differs == 0)
			return &status->accounts[index];
	}

	/* Not reported. */
	return NULL;
}
