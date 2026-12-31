/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files that could not be synced, as the cloud daemon tells them
 * (FILES), and what is asked about them (again, rename, move to a local
 * folder, discard).  A desktop without the daemons links
 * cloud-files-none.c instead.
 *
 * The list is asked for only while the Cloud page is shown: all of it, a
 * page of rows at a time, while its own view is shown, else its first page
 * for the number on the card.  A change the daemon tells of makes it out of
 * date, and it is asked again at most once a second; the rows shown stay
 * until the new ones are whole.  Rows are known by their account and key,
 * and every request names them so.  Nothing of a file is logged.
 */

#include "settings.h"

#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The cloud daemon's operations, by use the storage's. */
#define FILES_PART		2U
#define FILES_OP_LIST		(OL_OP_KIND_BASE + 0U)
#define FILES_OP_RENAME		(OL_OP_KIND_BASE + 4U)
#define FILES_OP_MOVE		(OL_OP_KIND_BASE + 5U)
#define FILES_OP_AGAIN		(OL_OP_KIND_BASE + 8U)
#define FILES_OP_DROP		(OL_OP_KIND_BASE + 9U)

/* The least time between two fetches, and how long the answer to a page may take. */
#define FILES_EVERY_MS		1000U
#define FILES_WAIT_MS		10000U

/* The most bytes of a name, a place, a folder's path, and the detail's lines. */
#define FILES_NAME_BYTES	256U
#define FILES_FOLDER_BYTES	1024U
#define FILES_DETAIL_BYTES	1024U

static int files_shown(const struct se_app *app);
static void files_abandon(struct se_cloud_files *files);
static void files_start(struct se_app *app, uint64_t now);
static int files_ask(struct se_app *app, const char *after);
static void files_page(struct se_app *app, struct mj_value *root);
static int files_row(struct mj_value *entry, struct se_cloud_file *row);
static char *files_folder(struct mj_value *entry);
static char *files_text(struct mj_value *entry, const char *name, size_t most);
static void files_detail(struct mj_value *entry, struct se_cloud_file *row);
static unsigned files_can(struct mj_value *entry);
static int files_grow(struct se_cloud_files *files);
static void files_finish(struct se_app *app);
static void files_order(struct se_cloud_files *files);
static void files_release(struct se_cloud_file *rows, size_t count);
static void files_action(struct se_app *app, const struct se_cloud_files_sent *sent, struct mj_value *root);
static int files_remember(struct se_app *app, uint32_t request, unsigned op, const char *account, const char *key);
static void files_refused(struct se_app *app, const char *account, const char *key, int error, const char *word);
static void files_request(struct se_app *app, unsigned op, const char *account, const char *key, const char *name);
static const char *files_word_of_error(int error);

/*
 * Marks the list out of date: the daemon's status or its store changed.
 */
void
se_cloud_files_changed(
	struct se_app *app)
{
	/* The next tick asks, when the page is shown. */
	app->cloud.files.stale = 1U;
	se_cloud_files_tick(app, app->now);
}

/*
 * Asks for the list when it is out of date and the Cloud page is shown, and
 * gives up a fetch that was not answered in time or that nobody looks at
 * any more.
 */
void
se_cloud_files_tick(
	struct se_app *app,
	uint64_t now)
{
	struct se_cloud_files *files;
	int shown;

	/* Nothing is followed for a page not shown. */
	files = &app->cloud.files;
	shown = files_shown(app);
	if (shown == 0) {
		if (files->fetching != 0U) {
			files_abandon(files);
			files->stale = 1U;
		}
		return;
	}

	/* One fetch at a time, given up when the daemon stays silent. */
	if (files->fetching != 0U) {
		if (now - files->page_asked >= FILES_WAIT_MS)
			files_abandon(files);
		return;
	}

	/* Out of date, a running daemon, and not too soon after the last. */
	if (files->stale == 0U)
		return;
	if (app->cloud.sync.status[FILES_PART].running == 0)
		return;
	if (files->started != 0U && now - files->started < FILES_EVERY_MS)
		return;
	files_start(app, now);
}

/*
 * Reports how long the loop may sleep until the list has something to do:
 * the next fetch or the end of the wait for one, -1 for nothing.
 */
int
se_cloud_files_wait(
	const struct se_app *app,
	uint64_t now)
{
	const struct se_cloud_files *files;
	uint64_t due;
	int shown;

	/* A page not shown has nothing due. */
	files = &app->cloud.files;
	shown = files_shown(app);
	if (shown == 0)
		return -1;

	/* The end of the wait for an answer. */
	if (files->fetching != 0U) {
		due = files->page_asked + FILES_WAIT_MS;
		if (due <= now)
			return 0;
		return (int)(due - now);
	}

	/* The next fetch of a list out of date. */
	if (files->stale == 0U || app->cloud.sync.status[FILES_PART].running == 0)
		return -1;
	if (files->started == 0U)
		return 0;
	due = files->started + FILES_EVERY_MS;
	if (due <= now)
		return 0;
	return (int)(due - now);
}

/*
 * Takes the daemon's answer to a request about files; returns 1 when the
 * request was one of these.
 */
int
se_cloud_files_reply(
	struct se_app *app,
	unsigned part,
	uint32_t request,
	const char *json)
{
	struct se_cloud_files *files;
	struct se_cloud_files_sent sent;
	struct mj_value *root;
	unsigned at;
	int read;
	int listing;

	/* Only the cloud daemon answers these. */
	files = &app->cloud.files;
	if (part != FILES_PART || request == 0U)
		return 0;

	/* A page of the list, or an action sent. */
	listing = 0;
	if (files->fetching != 0U && request == files->request)
		listing = 1;
	for (at = 0U; at < SE_CLOUD_FILES_SENT; at++) {
		if (files->sent[at].request == request)
			break;
	}
	if (listing == 0 && at == SE_CLOUD_FILES_SENT)
		return 0;

	/* The answer; one not understood keeps what is shown. */
	root = NULL;
	read = ol_json_parse(json, strlen(json), &root);
	if (read == 0 && root->type != MJ_OBJECT) {
		mj_free(root);
		root = NULL;
		read = EINVAL;
	}
	if (read != 0) {
		se_log("CLOUD files answer error=%d", read);
		if (listing != 0)
			files_abandon(files);
	}

	/* A page of the list; the frame changes when the list is whole. */
	if (listing != 0) {
		if (root != NULL)
			files_page(app, root);
		mj_free(root);
		return 1;
	}

	/* An action's: its row no longer waits, and a refusal is said. */
	sent = files->sent[at];
	memset(&files->sent[at], 0, sizeof(files->sent[at]));
	if (root == NULL)
		files_refused(app, sent.account, sent.key, EIO, "");
	if (root != NULL)
		files_action(app, &sent, root);
	mj_free(root);
	files->stale = 1U;
	app->dirty = 1;
	return 1;
}

/*
 * Asks the daemon to do to a row what a control of it says: try again,
 * rename to name, move to a local folder, or discard.
 */
void
se_cloud_files_send(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file,
	const char *name)
{
	unsigned op;

	/* The control's operation. */
	op = FILES_OP_AGAIN;
	if (part == SE_CLOUD_FILE_RENAME)
		op = FILES_OP_RENAME;
	if (part == SE_CLOUD_FILE_MOVE)
		op = FILES_OP_MOVE;
	if (part == SE_CLOUD_FILE_DISCARD)
		op = FILES_OP_DROP;
	files_request(app, op, file->account, file->key, name);
}

/*
 * Asks the daemon to try every row again, account by account.
 */
void
se_cloud_files_send_all(
	struct se_app *app)
{
	const struct se_cloud_files *files;
	size_t index;
	size_t before;
	int differs;
	int seen;

	/* Each account that has rows, once. */
	files = &app->cloud.files;
	for (index = 0U; index < files->count; index++) {
		seen = 0;
		for (before = 0U; before < index && seen == 0; before++) {
			differs = strcmp(files->rows[before].account, files->rows[index].account);
			if (differs == 0)
				seen = 1;
		}
		if (seen == 0)
			files_request(app, FILES_OP_AGAIN, files->rows[index].account, "", NULL);
	}
}

/*
 * Tells whether a request about a row, or about all of its account, awaits
 * its answer.
 */
unsigned
se_cloud_files_sent_for(
	const struct se_app *app,
	const struct se_cloud_file *file)
{
	const struct se_cloud_files_sent *sent;
	unsigned at;
	int differs;

	/* Each request awaiting. */
	for (at = 0U; at < SE_CLOUD_FILES_SENT; at++) {
		sent = &app->cloud.files.sent[at];
		if (sent->request == 0U)
			continue;
		differs = strcmp(sent->account, file->account);
		if (differs != 0)
			continue;
		if (sent->key[0] == '\0')
			return 1U;
		differs = strcmp(sent->key, file->key);
		if (differs == 0)
			return 1U;
	}

	/* None. */
	return 0U;
}

/*
 * Finds a row by its account and key; NULL when the list no longer has it.
 */
struct se_cloud_file *
se_cloud_files_find(
	struct se_app *app,
	const char *account,
	const char *key)
{
	struct se_cloud_files *files;
	size_t index;
	int differs;

	/* Each row. */
	files = &app->cloud.files;
	for (index = 0U; index < files->count; index++) {
		differs = strcmp(files->rows[index].key, key);
		if (differs != 0)
			continue;
		differs = strcmp(files->rows[index].account, account);
		if (differs == 0)
			return &files->rows[index];
	}

	/* Gone. */
	return NULL;
}

/*
 * Lets go of the list and of what was being fetched.
 */
void
se_cloud_files_free(
	struct se_app *app)
{
	struct se_cloud_files *files;

	/* Both lists and the order. */
	files = &app->cloud.files;
	files_release(files->rows, files->count);
	files_release(files->next, files->next_count);
	free(files->rows);
	free(files->next);
	free(files->order);
	memset(files, 0, sizeof(*files));
}

/* Tells whether the Cloud page is shown, so that the list is followed. */
static int
files_shown(
	const struct se_app *app)
{
	/* The page, not the Welcome that draws the accounts too. */
	if (app->page != SE_PAGE_CLOUD || app->welcome != 0)
		return 0;

	/* It is looked at. */
	return 1;
}

/* Gives up a fetch and the rows collected so far. */
static void
files_abandon(
	struct se_cloud_files *files)
{
	/* The rows collected are not whole. */
	files_release(files->next, files->next_count);
	free(files->next);
	files->next = NULL;
	files->next_count = 0U;
	files->next_room = 0U;
	files->fetching = 0U;
	files->request = 0U;
}

/* Starts a fetch of the list from its first row. */
static void
files_start(
	struct se_app *app,
	uint64_t now)
{
	struct se_cloud_files *files;
	int error;

	/* All of it for the view, its first page for the card. */
	files = &app->cloud.files;
	files->stale = 0U;
	files->full = files->view;
	files->next_total = 0U;
	files->page_asked = now;
	files->started = now;
	if (files->started == 0U)
		files->started = 1U;
	error = files_ask(app, NULL);
	if (error != 0) {
		se_log("CLOUD files ask error=%d", error);
		return;
	}
	files->fetching = 1U;
}

/* Asks for the page of rows after a key (NULL: the first); returns 0 or an errno value. */
static int
files_ask(
	struct se_app *app,
	const char *after)
{
	struct se_cloud_files *files;
	struct mj_value *root;
	char *json;
	int error;

	/* The request. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_text(root, "section", "failed");
	if (error == 0 && after != NULL)
		error = ol_json_set_text(root, "after", after);
	json = NULL;
	if (error == 0)
		error = ol_json_write(root, &json, NULL);
	mj_free(root);
	if (error != 0)
		return error;

	/* Sent. */
	files = &app->cloud.files;
	error = se_cloud_sync_ask(app, FILES_PART, FILES_OP_LIST, json, &files->request);
	free(json);
	return error;
}

/* Takes a page of rows: asks for the next, or shows the list when it is whole. */
static void
files_page(
	struct se_app *app,
	struct mj_value *root)
{
	struct se_cloud_files *files;
	struct mj_value *array;
	struct mj_value *entry;
	struct se_cloud_file row;
	int64_t number;
	char last[SE_CLOUD_FILE_KEY];
	size_t before;
	int more;
	int read;
	int differs;
	int error;

	/* A refusal keeps what is shown. */
	files = &app->cloud.files;
	number = 0;
	(void)ol_json_integer(root, "error", &number);
	if (number != 0) {
		se_log("CLOUD files list error=%lld", (long long)number);
		files_abandon(files);
		return;
	}

	/* Where the last page ended, to notice one that does not go on. */
	last[0] = '\0';
	before = files->next_count;
	if (before != 0U)
		(void)snprintf(last, sizeof(last), "%s", files->next[before - 1U].key);

	/* Each row, as far as the list may grow. */
	array = ol_json_array(root, "files");
	entry = NULL;
	if (array != NULL)
		entry = array->child;
	for (; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_OBJECT || files->next_count == SE_CLOUD_FILES_MAX)
			continue;
		read = files_row(entry, &row);
		if (read != 0)
			continue;
		error = files_grow(files);
		if (error != 0) {
			files_release(&row, 1U);
			files_abandon(files);
			return;
		}
		files->next[files->next_count] = row;
		files->next_count++;
	}

	/* How many there are in all. */
	number = 0;
	read = ol_json_integer(root, "total", &number);
	if (read == 0 && number >= 0)
		files->next_total = (size_t)number;

	/* The next page, while the view wants them all and they go on. */
	number = 0;
	(void)ol_json_integer(root, "more", &number);
	more = 0;
	if (number != 0)
		more = 1;
	if (files->next_count == before || files->next_count == SE_CLOUD_FILES_MAX || files->full == 0U)
		more = 0;
	if (more != 0 && before != 0U) {
		differs = strcmp(last, files->next[files->next_count - 1U].key);
		if (differs == 0)
			more = 0;
	}
	if (more != 0) {
		files->page_asked = app->now;
		error = files_ask(app, files->next[files->next_count - 1U].key);
		if (error == 0)
			return;
		files_abandon(files);
		return;
	}
	files_finish(app);
}

/* Reads one row; returns nonzero for one that could not be acted on. */
static int
files_row(
	struct mj_value *entry,
	struct se_cloud_file *row)
{
	const struct ol_word *word;
	const char *account;
	const char *key;
	const char *said;
	int64_t number;
	size_t length;
	int differs;

	/* The row's name to the daemon; one too long cannot be said back. */
	memset(row, 0, sizeof(*row));
	account = ol_json_text(entry, "account");
	key = ol_json_text(entry, "key");
	if (account == NULL || key == NULL || account[0] == '\0' || key[0] == '\0')
		return EINVAL;
	length = strlen(account);
	if (length >= sizeof(row->account))
		return EINVAL;
	length = strlen(key);
	if (length >= sizeof(row->key))
		return EINVAL;
	(void)snprintf(row->account, sizeof(row->account), "%s", account);
	(void)snprintf(row->key, sizeof(row->key), "%s", key);

	/* What it is and where. */
	row->name = files_text(entry, "name", FILES_NAME_BYTES);
	row->place = files_text(entry, "place", FILES_NAME_BYTES);
	row->behind = files_text(entry, "behind", FILES_NAME_BYTES);
	row->folder = files_folder(entry);
	if (row->name == NULL || row->place == NULL || row->behind == NULL || row->folder == NULL) {
		files_release(row, 1U);
		return ENOMEM;
	}

	/* The reason's words, and whether it goes on by itself: its word says so, a wait for the service does, and a download that failed does. */
	said = ol_json_text(entry, "word");
	if (said == NULL)
		said = "";
	word = ol_word_find(said);
	row->reason = word->reason;
	row->next = word->next;
	if ((word->flags & OL_WORD_AUTO) != 0U || row->key[0] == 'f')
		row->automatic = 1U;
	differs = strcmp(said, "name");
	if (differs == 0)
		row->renaming = 1U;
	differs = strcmp(said, "busy");
	if (differs == 0)
		row->in_use = 1U;
	differs = strcmp(said, "offline");
	if (differs == 0)
		row->automatic = 1U;
	differs = strcmp(said, "service");
	if (differs == 0)
		row->automatic = 1U;

	/* The numbers. */
	number = 0;
	(void)ol_json_integer(entry, "size", &number);
	if (number > 0)
		row->size = number;
	number = 0;
	(void)ol_json_integer(entry, "old", &number);
	if (number > 0)
		row->old = number;
	number = 0;
	(void)ol_json_integer(entry, "count", &number);
	if (number > 0 && number <= (int64_t)UINT32_MAX)
		row->count = (uint32_t)number;
	number = 0;
	(void)ol_json_integer(entry, "holding", &number);
	if (number > 0 && number <= (int64_t)UINT32_MAX)
		row->holding = (uint32_t)number;
	number = 0;
	(void)ol_json_integer(entry, "trying", &number);
	if (number != 0)
		row->trying = 1U;
	row->can = files_can(entry);
	if (row->folder[0] != '\0')
		row->can |= SE_CLOUD_CAN_OPEN;
	files_detail(entry, row);

	/* A row to show. */
	return 0;
}

/* Copies the path of the row's folder; "" when none is told, or one that is not a whole path; NULL without memory. */
static char *
files_folder(
	struct mj_value *entry)
{
	const char *said;
	char *copy;

	/* A path is never cut: a part of it names another folder. */
	said = ol_json_text(entry, "folder");
	if (said == NULL || said[0] != '/' || strlen(said) >= FILES_FOLDER_BYTES)
		said = "";
	copy = strdup(said);
	return copy;
}

/* Copies a member's text, cut at a character at most bytes less one; "" for none, NULL without memory. */
static char *
files_text(
	struct mj_value *entry,
	const char *name,
	size_t most)
{
	const char *said;
	size_t length;
	char *copy;

	/* The text, or nothing. */
	said = ol_json_text(entry, name);
	if (said == NULL)
		said = "";

	/* Cut before a character that does not fit. */
	length = strlen(said);
	if (length >= most) {
		length = most - 1U;
		while (length > 0U && ((unsigned char)said[length] & 0xc0U) == 0x80U)
			length--;
	}
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, said, length);
	copy[length] = '\0';
	return copy;
}

/* Keeps the service's detail as ol_detail_lines writes it: what is shown and what Copy copies. */
static void
files_detail(
	struct mj_value *entry,
	struct se_cloud_file *row)
{
	struct ol_detail detail;
	struct mj_value *object;
	const char *said;
	char *json;
	char lines[FILES_DETAIL_BYTES];
	int error;

	/* The detail as it was stored: a string, or the object itself. */
	json = NULL;
	said = ol_json_text(entry, "detail");
	if (said == NULL) {
		object = ol_json_object(entry, "detail");
		if (object == NULL)
			return;
		error = ol_json_write(object, &json, NULL);
		if (error != 0)
			return;
		said = json;
	}

	/* Its lines. */
	error = ol_detail_read(said, &detail);
	free(json);
	if (error != 0)
		return;
	lines[0] = '\0';
	(void)ol_detail_lines(&detail, lines, sizeof(lines));
	if (lines[0] != '\0')
		row->detail = strdup(lines);
}

/* Reads what may be done with a row. */
static unsigned
files_can(
	struct mj_value *entry)
{
	static const char *const words[4] = { "retry", "rename", "move", "discard" };
	static const unsigned bits[4] = { SE_CLOUD_CAN_RETRY, SE_CLOUD_CAN_RENAME, SE_CLOUD_CAN_MOVE, SE_CLOUD_CAN_DISCARD };
	struct mj_value *array;
	struct mj_value *item;
	unsigned can;
	unsigned index;
	int differs;

	/* Each word of the list; one not known does nothing. */
	can = 0U;
	array = ol_json_array(entry, "can");
	if (array == NULL)
		return can;
	for (item = array->child; item != NULL; item = item->next) {
		if (item->type != MJ_STRING || item->text == NULL)
			continue;
		for (index = 0U; index < 4U; index++) {
			differs = strcmp(item->text, words[index]);
			if (differs == 0)
				can |= bits[index];
		}
	}
	return can;
}

/* Makes room for one more row collected. */
static int
files_grow(
	struct se_cloud_files *files)
{
	struct se_cloud_file *grown;
	size_t room;

	/* Room left. */
	if (files->next_count < files->next_room)
		return 0;

	/* Twice as much. */
	room = files->next_room * 2U;
	if (room == 0U)
		room = 64U;
	grown = realloc(files->next, room * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	files->next = grown;
	files->next_room = room;
	return 0;
}

/* Shows the rows collected in place of the list, keeping the open row, the keyboard and the scroll. */
static void
files_finish(
	struct se_app *app)
{
	struct se_cloud_files *files;
	struct se_cloud_file_target anchor;
	struct se_cloud_file *found;
	int anchored;
	int offset;

	/* Where the eye is, before the rows change. */
	files = &app->cloud.files;
	offset = 0;
	anchored = 0;
	if (files->view != 0U && files->loaded != 0U)
		anchored = se_cloud_files_anchor(app, &anchor, &offset);

	/* The new rows. */
	files_release(files->rows, files->count);
	free(files->rows);
	files->rows = files->next;
	files->count = files->next_count;
	files->total = files->next_total;
	if (files->total < files->count)
		files->total = files->count;
	files->next = NULL;
	files->next_count = 0U;
	files->next_room = 0U;
	files->fetching = 0U;
	files->loaded = 1U;
	files_order(files);
	app->dirty = 1;

	/* A row that went takes its opening and the keyboard with it. */
	if (files->open.key[0] != '\0') {
		found = se_cloud_files_find(app, files->open.account, files->open.key);
		if (found == NULL)
			memset(&files->open, 0, sizeof(files->open));
	}
	if (files->focus.key[0] != '\0') {
		found = se_cloud_files_find(app, files->focus.account, files->focus.key);
		if (found == NULL)
			memset(&files->focus, 0, sizeof(files->focus));
	}
	if (anchored != 0)
		se_cloud_files_restore(app, &anchor, offset);
	se_log("CLOUD files count=%zu total=%zu", files->count, files->total);
}

/* Orders the rows as they are drawn: those the user must act on, then those tried again by themselves. */
static void
files_order(
	struct se_cloud_files *files)
{
	size_t index;
	size_t at;

	/* Room for every row. */
	free(files->order);
	files->order = NULL;
	files->automatic_from = 0U;
	if (files->count == 0U)
		return;
	files->order = malloc(files->count * sizeof(*files->order));
	if (files->order == NULL) {
		files_release(files->rows, files->count);
		free(files->rows);
		files->rows = NULL;
		files->count = 0U;
		return;
	}

	/* The user's first, each group in the daemon's order. */
	at = 0U;
	for (index = 0U; index < files->count; index++) {
		if (files->rows[index].automatic == 0U)
			files->order[at++] = index;
	}
	files->automatic_from = at;
	for (index = 0U; index < files->count; index++) {
		if (files->rows[index].automatic != 0U)
			files->order[at++] = index;
	}
}

/* Frees rows' texts; a list's array is the caller's. */
static void
files_release(
	struct se_cloud_file *rows,
	size_t count)
{
	size_t index;

	/* Each row's texts. */
	for (index = 0U; index < count; index++) {
		free(rows[index].name);
		free(rows[index].place);
		free(rows[index].folder);
		free(rows[index].behind);
		free(rows[index].detail);
		rows[index].name = NULL;
		rows[index].place = NULL;
		rows[index].folder = NULL;
		rows[index].behind = NULL;
		rows[index].detail = NULL;
	}
}

/* Takes an action's answer: the folder files were moved to, or a refusal. */
static void
files_action(
	struct se_app *app,
	const struct se_cloud_files_sent *sent,
	struct mj_value *root)
{
	const char *word;
	const char *path;
	int64_t error;

	/* A refusal, with the daemon's reason when it gave one. */
	error = 0;
	(void)ol_json_integer(root, "error", &error);
	word = ol_json_text(root, "word");
	if (word == NULL)
		word = "";
	se_log("CLOUD files op=%u error=%lld", sent->op, (long long)error);
	if (error != 0 || word[0] != '\0') {
		files_refused(app, sent->account, sent->key, (int)error, word);
		return;
	}

	/* The folder a move went to. */
	path = ol_json_text(root, "path");
	if (sent->op == FILES_OP_MOVE && path != NULL)
		(void)snprintf(app->cloud.files.moved, sizeof(app->cloud.files.moved), "%s", path);
}

/* Remembers a request sent, to take its answer. */
static int
files_remember(
	struct se_app *app,
	uint32_t request,
	unsigned op,
	const char *account,
	const char *key)
{
	struct se_cloud_files_sent *sent;
	unsigned at;

	/* A place free. */
	for (at = 0U; at < SE_CLOUD_FILES_SENT; at++) {
		if (app->cloud.files.sent[at].request == 0U)
			break;
	}
	if (at == SE_CLOUD_FILES_SENT)
		return EBUSY;

	/* The request. */
	sent = &app->cloud.files.sent[at];
	sent->request = request;
	sent->op = op;
	(void)snprintf(sent->account, sizeof(sent->account), "%s", account);
	(void)snprintf(sent->key, sizeof(sent->key), "%s", key);
	return 0;
}

/* Keeps a refusal, said under its row until another request is made of it. */
static void
files_refused(
	struct se_app *app,
	const char *account,
	const char *key,
	int error,
	const char *word)
{
	struct se_cloud_files *files;
	const struct ol_word *known;

	/* The row and the words: the daemon's reason, else the error's. */
	files = &app->cloud.files;
	(void)snprintf(files->failed_account, sizeof(files->failed_account), "%s", account);
	(void)snprintf(files->failed_key, sizeof(files->failed_key), "%s", key);
	files->failed = files_word_of_error(error);
	if (word[0] != '\0') {
		known = ol_word_find(word);
		files->failed = known->reason;
	}
}

/* Sends one request about a row, or about all of an account's with an empty key. */
static void
files_request(
	struct se_app *app,
	unsigned op,
	const char *account,
	const char *key,
	const char *name)
{
	struct se_cloud_files *files;
	struct mj_value *root;
	char *json;
	uint32_t request;
	unsigned at;
	int error;

	/* The row's words from before go. */
	files = &app->cloud.files;
	files->failed = NULL;
	for (at = 0U; at < SE_CLOUD_FILES_SENT; at++) {
		if (files->sent[at].request == 0U)
			break;
	}
	if (at == SE_CLOUD_FILES_SENT) {
		files_refused(app, account, key, EBUSY, "");
		return;
	}

	/* The request. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return;
	error = ol_json_set_text(root, "account", account);
	if (error == 0 && key[0] != '\0')
		error = ol_json_set_text(root, "key", key);
	if (error == 0 && op == FILES_OP_RENAME && name != NULL)
		error = ol_json_set_text(root, "name", name);
	json = NULL;
	if (error == 0)
		error = ol_json_write(root, &json, NULL);
	mj_free(root);
	if (error != 0) {
		files_refused(app, account, key, error, "");
		return;
	}

	/* Sent; its row waits for the answer. */
	request = 0U;
	error = se_cloud_sync_ask(app, FILES_PART, op, json, &request);
	free(json);
	if (error == 0)
		error = files_remember(app, request, op, account, key);
	if (error != 0) {
		files_refused(app, account, key, error, "");
		return;
	}
	app->dirty = 1;
}

/* Gives the words of an error of a request, when the daemon gave no reason. */
static const char *
files_word_of_error(
	int error)
{
	/* The errors that have words of their own. */
	if (error == EBUSY)
		return "This item is still in use.";
	if (error == ENOTCONN)
		return "Sync is not running";
	if (error == ENOSPC)
		return "This computer is out of storage.";
	if (error == EEXIST)
		return "This name is already used.";

	/* Any other. */
	return "The request failed.";
}
