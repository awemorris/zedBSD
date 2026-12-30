/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keeping what was not sent when an account goes (keep.h).
 *
 * Counting and keeping choose the same things: every message waiting to be
 * sent that the service has not accepted, every draft that is the user's,
 * every damaged one and the attachments left without a draft (a save stopped
 * before the draft was written).  Each draft is made from the very bytes its print is
 * taken from, and the prints are compared with those of the last count, so
 * that a draft changed meanwhile is never taken for kept.  Nothing of the
 * account is changed or removed here.
 */

#include "userland/desktop/mailsync/keep.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/keep.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/local.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The record of the drafts as last counted, and its version. */
#define KEEP_DRAFTS_KEY		"k/drafts"
#define KEEP_DRAFTS_VERSION	1

/* The line before a message that may have reached its receivers. */
#define KEEP_UNSURE_LINE	"X-Keiland-Unsure: 1\r\n"

/* The largest file read: a message to send, and a file of drafts/ (as draft.c's limit). */
#define KEEP_PAYLOAD_MAX	((size_t)64 * 1024 * 1024)
#define KEEP_DRAFT_FILE_MAX	((size_t)25 * 1024 * 1024)

/* Room of the name of what is kept, and the most of it used. */
#define KEEP_NAME_ROOM		512
#define KEEP_NAME_MOST		200U

/* The room of a draft's head besides its words and files, for the space asked. */
#define KEEP_HEAD_ROOM		4096U

/* The most of an attachment's name kept in the name of its file. */
#define KEEP_ATTACHED_MOST	160U

/* The uuid before the dot of a file's name in drafts/. */
#define KEEP_UUID_LENGTH	36U

#ifdef MAIL_KEEP_TEST_HOOKS
#define KEEP_POINT(point)	mail_keep_test_point(point)
#else
#define KEEP_POINT(point)	((void)0)
#endif

/* One message waiting to be sent that is kept: its place among the changes. */
struct keep_send {
	size_t change;
	int unsure;
};

/* The things of an account that can be kept, and how many others there are. */
struct keep_list {
	struct ol_change *changes;	/* all of the queue, in order */
	size_t change_count;
	size_t change_room;
	struct keep_send *sends;
	size_t send_count;
	size_t drafts;			/* those of the user's */
	size_t damaged;
	unsigned flags;
	unsigned moved;
	unsigned removed;
	uint64_t bytes;			/* about what is to be written */
};

/* One file of drafts/ read into memory. */
struct keep_file {
	char *name;
	unsigned char *bytes;
	size_t length;
	time_t changed;
};

static int keep_list_read(struct ol_worker *worker, struct keep_list *list);
static void keep_list_free(struct keep_list *list);
static int keep_changes_read(struct ol_queue *queue, struct keep_list *list);
static int keep_change_skipped(const struct ol_change *change);
static int keep_sends_read(struct ol_db *db, struct keep_list *list);
static int keep_drafts_count(struct ol_db *db, const char *directory, struct keep_list *list);
static int keep_loose_count(const char *directory, struct keep_list *list);
static int keep_group_has_text(char **names, size_t count);
static int keep_name_attached(const char *name);
static void keep_item(struct ol_unsent *unsent, const char *word, size_t count, int copy);
static void keep_folder_name(const struct ol_account *account, char name[KEEP_NAME_ROOM]);
static void keep_progress(void *context, uint64_t done, uint64_t total);
static int keep_write(struct ol_worker *worker, const struct keep_list *list, struct ol_keep *keep);
static int keep_send_write(struct ol_keep *keep, const char *directory, const struct ol_change *change, int unsure);
static int keep_drafts_write(struct ol_keep *keep, struct ol_db *db, const char *directory, const struct keep_list *list, struct mb_prints *prints);
static int keep_names_read(int drafts, char ***names, size_t *count);
static int keep_name_compare(const void *first, const void *second);
static size_t keep_group_end(char **names, size_t count, size_t start);
static int keep_group_read(int drafts, char **names, size_t count, struct keep_file *files, struct mb_prints *prints);
static int keep_group_write(struct ol_keep *keep, struct ol_db *db, const struct keep_list *list, struct keep_file *files, size_t count);
static int keep_damaged_write(struct ol_keep *keep, const struct keep_file *text, const struct keep_file *files, size_t count, const struct mb_draft *draft);
static int keep_loose_write(struct ol_keep *keep, const struct keep_file *file, const struct mb_draft *draft);
static int keep_draft_write(struct ol_keep *keep, const struct mb_draft *draft, struct keep_file **used, int unsure);
static int keep_named_write(struct ol_keep *keep, int64_t date, const char *ending, const void *bytes, size_t length);
static int keep_read_file(int directory, const char *path, size_t most, unsigned char **bytes, size_t *length, time_t *changed);
static int keep_mark_same(struct ol_db *db, const char *mark);
static int keep_mark_store(struct ol_db *db, const char *mark);

/*
 * Counts what is not at the service yet and remembers what the drafts look
 * like, for mail_forget.  The drafts are looked at before they are counted,
 * so that one added meanwhile makes mail_forget ask again.
 */
int
mail_unsent(
	struct ol_worker *worker,
	struct ol_unsent *unsent)
{
	struct keep_list list;
	struct ol_db *db;
	const char *directory;
	char mark[65];
	char first[17];
	int error;

	/* The request. */
	if (worker == NULL || unsent == NULL)
		return EINVAL;
	memset(unsent, 0, sizeof(*unsent));
	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);
	if (db == NULL || directory == NULL)
		return EIO;

	/* The drafts as they are now. */
	error = mb_drafts_mark(directory, mark);
	if (error != 0)
		return error;

	/* What there is. */
	error = keep_list_read(worker, &list);
	if (error != 0)
		return error;
	keep_item(unsent, "sending", list.send_count, 1);
	keep_item(unsent, "draft", list.drafts + list.damaged, 1);
	keep_item(unsent, "flag", list.flags, 0);
	keep_item(unsent, "moved", list.moved, 0);
	keep_item(unsent, "removed", list.removed, 0);
	unsent->bytes = list.bytes;
	keep_list_free(&list);

	/* The drafts' look, for later. */
	error = keep_mark_store(db, mark);
	if (error != 0)
		return error;
	memcpy(first, mark, 16U);
	first[16] = '\0';
	unsent->mark = strtoull(first, NULL, 16);

	/* Succeeded: everything is counted. */
	return 0;
}

/*
 * Saves every message waiting to be sent and every draft as a draft below
 * ~/Documents/Mail, in "Unsent <address> <date>".  Either all of them are
 * saved or nothing is, and nothing of the account is changed.
 */
int
mail_keep(
	struct ol_worker *worker,
	char *parent,
	size_t parent_room,
	char *name,
	size_t name_room)
{
	struct keep_list list;
	struct ol_keep *keep;
	const struct ol_account *account;
	char desired[KEEP_NAME_ROOM];
	int error;

	/* The request. */
	if (worker == NULL || parent == NULL || parent_room == 0U || name == NULL || name_room == 0U)
		return EINVAL;
	parent[0] = '\0';
	name[0] = '\0';

	/* The local mail, with no stale half-made folder left. */
	error = mb_local_root(parent, parent_room);
	if (error != 0) {
		parent[0] = '\0';
		return error;
	}
	ol_keep_sweep(parent);

	/* Nothing to keep makes no folder. */
	error = keep_list_read(worker, &list);
	if (error != 0) {
		parent[0] = '\0';
		return error;
	}
	if (list.send_count == 0U && list.drafts == 0U && list.damaged == 0U) {
		keep_list_free(&list);
		return 0;
	}

	/* The folder, filled and then put in place under its name. */
	account = ol_worker_account(worker);
	keep_folder_name(account, desired);
	keep = NULL;
	error = ol_keep_open(parent, desired, list.bytes, ol_worker_cancel(worker), &keep);
	if (error == 0) {
		ol_keep_set_progress(keep, keep_progress, worker);
		error = keep_write(worker, &list, keep);
	}
	if (error == 0) {
		KEEP_POINT("before_finish");
		error = ol_keep_finish(keep, name, name_room);
	}
	keep_list_free(&list);
	if (error != 0) {
		ol_keep_abort(keep);
		parent[0] = '\0';
		name[0] = '\0';
		return error;
	}
	KEEP_POINT("after_finish");

	/* Succeeded: everything kept is on the disk. */
	return 0;
}

/*
 * Tells whether the account's copy may go: 0 when the drafts are those last
 * counted, EAGAIN otherwise.  The waiting changes are the common loop's to
 * check.  Nothing else is done.
 */
int
mail_forget(
	struct ol_worker *worker)
{
	struct ol_db *db;
	const char *directory;
	char mark[65];
	int same;
	int error;

	/* The request. */
	if (worker == NULL)
		return EINVAL;
	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);
	if (db == NULL || directory == NULL)
		return EAGAIN;

	/* The drafts as they are now, next to the record. */
	error = mb_drafts_mark(directory, mark);
	if (error != 0)
		return EAGAIN;
	same = keep_mark_same(db, mark);
	if (!same)
		return EAGAIN;

	/* Succeeded: nothing changed since they were counted. */
	return 0;
}

/* Reads the changes and the drafts, and sorts them into what is kept and what is only counted. */
static int
keep_list_read(
	struct ol_worker *worker,
	struct keep_list *list)
{
	struct ol_queue *queue;
	struct ol_db *db;
	const char *directory;
	int error;

	memset(list, 0, sizeof(*list));
	queue = ol_worker_queue(worker);
	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);
	if (queue == NULL || db == NULL || directory == NULL)
		return EIO;

	/* The changes, then the drafts next to them. */
	error = keep_changes_read(queue, list);
	if (error == 0)
		error = keep_sends_read(db, list);
	if (error == 0)
		error = keep_drafts_count(db, directory, list);
	if (error != 0)
		keep_list_free(list);

	/* Succeeded when 0: the caller frees the list. */
	return error;
}

/* Frees what a list holds. */
static void
keep_list_free(
	struct keep_list *list)
{
	size_t index;

	for (index = 0U; index < list->change_count; index++)
		ol_change_clear(&list->changes[index]);
	free(list->changes);
	free(list->sends);
	memset(list, 0, sizeof(*list));
}

/* Gathers every change of the queue, in order. */
static int
keep_changes_read(
	struct ol_queue *queue,
	struct keep_list *list)
{
	struct ol_change *grown;
	struct ol_change change;
	uint64_t after;
	size_t room;
	int error;

	after = 0U;
	for (;;) {
		error = ol_queue_next(queue, NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;
		if (list->change_count == list->change_room) {
			room = list->change_room * 2U + 16U;
			grown = realloc(list->changes, room * sizeof(*grown));
			if (grown == NULL) {
				ol_change_clear(&change);
				return ENOMEM;
			}
			list->changes = grown;
			list->change_room = room;
		}
		list->changes[list->change_count] = change;
		list->change_count++;
	}

	/* Succeeded: every change is in the list. */
	return 0;
}

/* Whether a change is one the common loop counts as damaged. */
static int
keep_change_skipped(
	const struct ol_change *change)
{
	int unreadable;
	int damaged;

	if (change->state != OL_CHANGE_BLOCKED)
		return 0;
	unreadable = strcmp(change->error, "unreadable");
	damaged = strcmp(change->error, "damaged");

	/* Nonzero: not counted here. */
	return unreadable == 0 || damaged == 0;
}

/* Takes the messages to send, and counts the other changes. */
static int
keep_sends_read(
	struct ol_db *db,
	struct keep_list *list)
{
	const struct ol_change *change;
	struct mail_stage stage;
	size_t index;
	int skipped;
	int unsure;
	int sent;
	int error;

	list->sends = calloc(list->change_count + 1U, sizeof(*list->sends));
	if (list->sends == NULL)
		return ENOMEM;
	for (index = 0U; index < list->change_count; index++) {
		change = &list->changes[index];
		skipped = keep_change_skipped(change);
		if (skipped)
			continue;

		/* A blocked change of another kind changes nothing: the service has the message as it is. */
		if (change->op != MB_OP_SEND) {
			if (change->state == OL_CHANGE_BLOCKED)
				continue;
			if (change->op == MB_OP_READ)
				list->flags++;
			else if (change->op == MB_OP_MOVE)
				list->moved++;
			else if (change->op == MB_OP_REMOVE)
				list->removed++;
			continue;
		}

		/* A message accepted by the service has arrived; one that may have is marked so. */
		memset(&stage, 0, sizeof(stage));
		error = mail_stage_read(db, change->uuid, &stage);
		unsure = change->unsure;
		sent = 0;
		if (error == 0) {
			sent = stage.stage == MAIL_STAGE_SENT;
			if (stage.maybe != 0 || stage.stage == MAIL_STAGE_SEND)
				unsure = 1;
		} else if (error == EINVAL || error == ENOTSUP) {
			unsure = 1;
		} else if (error != ENOENT) {
			return error;
		}
		mail_stage_clear(&stage);
		if (sent)
			continue;
		list->sends[list->send_count].change = index;
		list->sends[list->send_count].unsure = unsure;
		list->send_count++;
		list->bytes += change->payload_size;
	}

	/* Succeeded: the messages to send are chosen. */
	return 0;
}

/* Counts the drafts that are the user's, and the damaged ones. */
static int
keep_drafts_count(
	struct ol_db *db,
	const char *directory,
	struct keep_list *list)
{
	const struct mb_draft *draft;
	struct mb_draft *drafts;
	size_t count;
	size_t damaged;
	size_t index;
	size_t file;
	unsigned state;
	int unsure;
	int error;

	error = mb_drafts_read(directory, &drafts, &count, &damaged);
	if (error != 0)
		return error;
	list->damaged = damaged;
	list->bytes += (uint64_t)damaged * KEEP_HEAD_ROOM;

	/* One the send has is counted with the send. */
	for (index = 0U; index < count && error == 0; index++) {
		draft = &drafts[index];
		error = mb_draft_state(db, list->changes, list->change_count, draft, &state, &unsure);
		if (error != 0 || state != MB_DRAFT_MINE)
			continue;
		list->drafts++;
		list->bytes += KEEP_HEAD_ROOM;
		if (draft->body != NULL)
			list->bytes += (uint64_t)strlen(draft->body);
		for (file = 0U; file < draft->file_count; file++)
			list->bytes += (uint64_t)draft->files[file].size / 3U * 4U + KEEP_HEAD_ROOM;
	}
	mb_drafts_free(drafts, count);

	/* Attachments without a draft count as a damaged one. */
	if (error == 0)
		error = keep_loose_count(directory, list);

	/* Succeeded when 0: the drafts are counted. */
	return error;
}

/* Counts the groups of drafts/ that hold attachments and no draft. */
static int
keep_loose_count(
	const char *directory,
	struct keep_list *list)
{
	struct stat status;
	char path[PATH_MAX];
	char **names;
	size_t count;
	size_t start;
	size_t end;
	size_t index;
	int drafts;
	int written;
	int attached;
	int text;
	int failed;
	int found;
	int error;

	written = snprintf(path, sizeof(path), "%s/drafts", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	drafts = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (drafts < 0 && errno == ENOENT)
		return 0;
	if (drafts < 0)
		return errno;
	error = keep_names_read(drafts, &names, &count);
	if (error != 0) {
		(void)close(drafts);
		return error;
	}

	for (start = 0U; start < count; start = end) {
		end = keep_group_end(names, count, start);
		text = keep_group_has_text(names + start, end - start);
		if (text)
			continue;
		found = 0;
		for (index = start; index < end; index++) {
			attached = keep_name_attached(names[index]);
			if (!attached)
				continue;
			found = 1;
			failed = fstatat(drafts, names[index], &status, AT_SYMLINK_NOFOLLOW);
			if (failed == 0)
				list->bytes += (uint64_t)status.st_size;
		}
		if (found)
			list->damaged++;
	}
	for (index = 0U; index < count; index++)
		free(names[index]);
	free(names);
	(void)close(drafts);

	/* Succeeded: each loose group is counted once. */
	return 0;
}

/* Whether a group holds the text of a draft, <uuid>.json. */
static int
keep_group_has_text(
	char **names,
	size_t count)
{
	size_t length;
	size_t index;
	int differs;

	for (index = 0U; index < count; index++) {
		length = strlen(names[index]);
		if (length != KEEP_UUID_LENGTH + 5U)
			continue;
		differs = strcmp(names[index] + KEEP_UUID_LENGTH, ".json");
		if (differs == 0)
			return 1;
	}

	/* No draft tells of these files. */
	return 0;
}

/* Whether a name is that of an attachment, <uuid>.<number>. */
static int
keep_name_attached(
	const char *name)
{
	size_t length;
	size_t at;
	int hex;

	length = strlen(name);
	if (length < KEEP_UUID_LENGTH + 2U || name[KEEP_UUID_LENGTH] != '.')
		return 0;
	for (at = 0U; at < KEEP_UUID_LENGTH; at++) {
		if (at == 8U || at == 13U || at == 18U || at == 23U) {
			if (name[at] != '-')
				return 0;
			continue;
		}
		hex = (name[at] >= '0' && name[at] <= '9') || (name[at] >= 'a' && name[at] <= 'f');
		if (!hex)
			return 0;
	}
	for (at = KEEP_UUID_LENGTH + 1U; at < length; at++) {
		if (name[at] < '0' || name[at] > '9')
			return 0;
	}

	/* A uuid, a dot and a number. */
	return 1;
}

/* Adds one count to what is told, when there is any. */
static void
keep_item(
	struct ol_unsent *unsent,
	const char *word,
	size_t count,
	int copy)
{
	struct ol_unsent_item *item;

	if (count == 0U)
		return;
	item = &unsent->items[unsent->count];
	(void)snprintf(item->word, sizeof(item->word), "%s", word);
	item->count = (uint32_t)count;
	item->copy = copy;
	unsent->count++;
}

/* Names the folder "Unsent <address> <date>", with no slash or control character and at most 200 bytes. */
static void
keep_folder_name(
	const struct ol_account *account,
	char name[KEEP_NAME_ROOM])
{
	const char *address;
	struct tm parts;
	struct tm *broken;
	char date[16];
	time_t now;
	size_t length;
	size_t at;
	size_t most;
	unsigned char byte;

	/* The user's day. */
	now = time(NULL);
	broken = localtime_r(&now, &parts);
	date[0] = '\0';
	if (broken != NULL)
		(void)strftime(date, sizeof(date), "%Y-%m-%d", &parts);

	/* The address, cut before the date so that the date stays whole, at a character's end. */
	address = "account";
	if (account != NULL && account->address[0] != '\0')
		address = account->address;
	most = KEEP_NAME_MOST - strlen("Unsent ") - 1U - strlen(date);
	length = strlen(address);
	if (length > most) {
		length = most;
		while (length > 0U && ((unsigned char)address[length] & 0xc0U) == 0x80U)
			length--;
	}
	(void)snprintf(name, KEEP_NAME_ROOM, "Unsent %.*s %s", (int)length, address, date);
	for (at = 0U; name[at] != '\0'; at++) {
		byte = (unsigned char)name[at];
		if (byte == '/' || byte < 0x20U || byte == 0x7fU)
			name[at] = '_';
	}
}

/* Tells the account's status how far the keeping has come. */
static void
keep_progress(
	void *context,
	uint64_t done,
	uint64_t total)
{
	ol_worker_progress(context, (int64_t)done, (int64_t)total);
}

/* Writes every message to send and every draft, then sees that the drafts are still those counted. */
static int
keep_write(
	struct ol_worker *worker,
	const struct keep_list *list,
	struct ol_keep *keep)
{
	const struct keep_send *send;
	struct mb_prints *prints;
	struct ol_db *db;
	const char *directory;
	char mark[65];
	size_t index;
	int same;
	int error;

	db = ol_worker_db(worker);
	directory = ol_worker_directory(worker);

	/* The messages waiting to be sent, in their order. */
	for (index = 0U; index < list->send_count; index++) {
		send = &list->sends[index];
		error = keep_send_write(keep, directory, &list->changes[send->change], send->unsure);
		if (error != 0)
			return error;
		KEEP_POINT("send");
	}

	/* The drafts, printed as they are read. */
	error = mb_prints_new(&prints);
	if (error != 0)
		return error;
	error = keep_drafts_write(keep, db, directory, list, prints);
	if (error == 0)
		error = mb_prints_mark(prints, mark);
	mb_prints_free(prints);
	if (error != 0)
		return error;

	/* A draft changed since the count must be asked for again. */
	same = keep_mark_same(db, mark);
	if (!same)
		return EAGAIN;

	/*
	 * So must one changed after it was read, for its message is an old one.
	 * A change later than this is seen by mail_forget.
	 */
	error = mb_drafts_mark(directory, mark);
	if (error != 0)
		return error;
	same = keep_mark_same(db, mark);
	if (!same)
		return EAGAIN;

	/* Succeeded: all is written. */
	return 0;
}

/* Writes one message waiting to be sent, without its Message-ID and marked when it may have arrived. */
static int
keep_send_write(
	struct ol_keep *keep,
	const char *directory,
	const struct ol_change *change,
	int unsure)
{
	unsigned char *payload;
	char path[PATH_MAX];
	char *rest;
	char *marked;
	const char *message;
	size_t length;
	size_t rest_length;
	size_t line;
	time_t changed;
	int written;
	int error;

	/* The message's whole file, of the size the change says. */
	if (change->payload == NULL || change->payload[0] == '\0')
		return EIO;
	written = snprintf(path, sizeof(path), "%s/payload/%s", directory, change->payload);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	error = keep_read_file(AT_FDCWD, path, KEEP_PAYLOAD_MAX, &payload, &length, &changed);
	if (error != 0)
		return error;
	if ((uint64_t)length != change->payload_size) {
		free(payload);
		return EIO;
	}

	/* No Message-ID: a later send of it is a new message. */
	error = ml_compose_without((const char *)payload, length, "Message-ID", &rest, &rest_length);
	free(payload);
	if (error != 0)
		return error;

	/* The doubt, first. */
	marked = NULL;
	message = rest;
	if (unsure) {
		line = strlen(KEEP_UNSURE_LINE);
		marked = malloc(line + rest_length);
		if (marked == NULL) {
			free(rest);
			return ENOMEM;
		}
		memcpy(marked, KEEP_UNSURE_LINE, line);
		memcpy(marked + line, rest, rest_length);
		message = marked;
		rest_length += line;
	}
	error = keep_named_write(keep, change->added, ".eml", message, rest_length);
	free(marked);
	free(rest);

	/* Succeeded when 0: it is in the folder. */
	return error;
}

/* Reads drafts/ a draft's files at a time, printing every file, and writes the drafts that are the user's. */
static int
keep_drafts_write(
	struct ol_keep *keep,
	struct ol_db *db,
	const char *directory,
	const struct keep_list *list,
	struct mb_prints *prints)
{
	struct keep_file *files;
	char path[PATH_MAX];
	char **names;
	size_t count;
	size_t start;
	size_t end;
	size_t index;
	int drafts;
	int written;
	int error;

	/* No drafts/ is no draft. */
	written = snprintf(path, sizeof(path), "%s/drafts", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	drafts = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (drafts < 0 && errno == ENOENT)
		return 0;
	if (drafts < 0)
		return errno;
	error = keep_names_read(drafts, &names, &count);
	if (error != 0) {
		(void)close(drafts);
		return error;
	}

	/* The files of one draft follow each other: its text and its attachments. */
	for (start = 0U; start < count && error == 0; start = end) {
		end = keep_group_end(names, count, start);
		files = calloc(end - start, sizeof(*files));
		if (files == NULL) {
			error = ENOMEM;
			break;
		}
		error = keep_group_read(drafts, names + start, end - start, files, prints);
		if (error == 0)
			error = keep_group_write(keep, db, list, files, end - start);
		for (index = 0U; index < end - start; index++)
			free(files[index].bytes);
		free(files);
		if (error == 0)
			KEEP_POINT("draft");
	}
	for (index = 0U; index < count; index++)
		free(names[index]);
	free(names);
	(void)close(drafts);

	/* Succeeded when 0: every file was read and every draft written. */
	return error;
}

/* Lists the files of drafts/ that are marked (regular, not hidden), sorted by name. */
static int
keep_names_read(
	int drafts,
	char ***names,
	size_t *count)
{
	const struct dirent *entry;
	struct stat status;
	DIR *stream;
	char **list;
	char **grown;
	size_t used;
	size_t room;
	size_t index;
	int own;
	int failed;
	int error;

	*names = NULL;
	*count = 0U;
	own = openat(drafts, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (own < 0)
		return errno;
	stream = fdopendir(own);
	if (stream == NULL) {
		error = errno;
		(void)close(own);
		return error;
	}
	list = NULL;
	used = 0U;
	room = 0U;
	error = 0;
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		if (entry->d_name[0] == '.')
			continue;
		failed = fstatat(dirfd(stream), entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (failed != 0 || !S_ISREG(status.st_mode))
			continue;
		if (used == room) {
			room = room * 2U + 16U;
			grown = realloc(list, room * sizeof(*list));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			list = grown;
		}
		list[used] = strdup(entry->d_name);
		if (list[used] == NULL) {
			error = ENOMEM;
			break;
		}
		used++;
	}
	(void)closedir(stream);
	if (error != 0) {
		for (index = 0U; index < used; index++)
			free(list[index]);
		free(list);
		return error;
	}
	if (used > 1U)
		qsort(list, used, sizeof(*list), keep_name_compare);

	/* Succeeded: the caller frees the names. */
	*names = list;
	*count = used;
	return 0;
}

/* Orders two names. */
static int
keep_name_compare(
	const void *first,
	const void *second)
{
	char *const *one;
	char *const *other;

	one = first;
	other = second;
	return strcmp(*one, *other);
}

/* The end of the run of files from start that share a uuid before a dot. */
static size_t
keep_group_end(
	char **names,
	size_t count,
	size_t start)
{
	size_t length;
	size_t end;
	int differs;

	length = strlen(names[start]);
	if (length <= KEEP_UUID_LENGTH || names[start][KEEP_UUID_LENGTH] != '.')
		return start + 1U;
	for (end = start + 1U; end < count; end++) {
		differs = strncmp(names[start], names[end], KEEP_UUID_LENGTH + 1U);
		if (differs != 0)
			break;
	}

	/* One past the last of the run. */
	return end;
}

/* Reads the files of one group into memory and prints each. */
static int
keep_group_read(
	int drafts,
	char **names,
	size_t count,
	struct keep_file *files,
	struct mb_prints *prints)
{
	size_t index;
	int error;

	for (index = 0U; index < count; index++) {
		files[index].name = names[index];
		error = keep_read_file(drafts, names[index], KEEP_DRAFT_FILE_MAX, &files[index].bytes, &files[index].length, &files[index].changed);
		if (error != 0)
			return error;
		error = mb_prints_add(prints, names[index], files[index].bytes, files[index].length);
		if (error != 0)
			return error;
	}

	/* Succeeded: every file of the group is in memory. */
	return 0;
}

/* Writes what one group holds: a draft of the user's, a damaged one, or nothing. */
static int
keep_group_write(
	struct ol_keep *keep,
	struct ol_db *db,
	const struct keep_list *list,
	struct keep_file *files,
	size_t count)
{
	struct keep_file *used[ML_ATTACH_MAX];
	const struct keep_file *text;
	struct mb_draft draft;
	char uuid[37];
	char wanted[64];
	size_t length;
	size_t index;
	size_t file;
	unsigned state;
	int differs;
	int missing;
	int attached;
	int unsure;
	int error;

	/* The text of a draft, <uuid>.json; a group without one holds loose attachments, kept as they are. */
	text = NULL;
	for (index = 0U; index < count; index++) {
		length = strlen(files[index].name);
		if (length != KEEP_UUID_LENGTH + 5U)
			continue;
		differs = strcmp(files[index].name + KEEP_UUID_LENGTH, ".json");
		if (differs == 0)
			text = &files[index];
	}
	if (text == NULL) {
		error = 0;
		for (index = 0U; index < count && error == 0; index++) {
			attached = keep_name_attached(files[index].name);
			if (attached)
				error = keep_loose_write(keep, &files[index], NULL);
		}
		return error;
	}
	memcpy(uuid, text->name, KEEP_UUID_LENGTH);
	uuid[KEEP_UUID_LENGTH] = '\0';

	/* Read from the bytes printed; a name that is no uuid is no draft. */
	error = mb_draft_parse(text->bytes, text->length, uuid, &draft);
	if (error == EINVAL)
		return 0;
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		error = keep_damaged_write(keep, text, files, count, NULL);
		return error;
	}

	/* Every attachment must be there with its size, or the draft is damaged. */
	missing = 0;
	for (file = 0U; file < draft.file_count && !missing; file++) {
		(void)snprintf(wanted, sizeof(wanted), "%s.%u", uuid, draft.files[file].number);
		used[file] = NULL;
		for (index = 0U; index < count; index++) {
			differs = strcmp(files[index].name, wanted);
			if (differs == 0)
				used[file] = &files[index];
		}
		if (used[file] == NULL || (int64_t)used[file]->length != draft.files[file].size)
			missing = 1;
	}
	if (missing) {
		error = keep_damaged_write(keep, text, files, count, &draft);
		mb_draft_clear(&draft);
		return error;
	}

	/* One the send has is kept with the send. */
	error = mb_draft_state(db, list->changes, list->change_count, &draft, &state, &unsure);
	if (error == 0 && state == MB_DRAFT_MINE)
		error = keep_draft_write(keep, &draft, used, unsure);
	mb_draft_clear(&draft);

	/* Succeeded when 0: what the group holds is kept. */
	return error;
}

/* Keeps the text of a damaged draft as it is, for the user to read, and every attachment that is left. */
static int
keep_damaged_write(
	struct ol_keep *keep,
	const struct keep_file *text,
	const struct keep_file *files,
	size_t count,
	const struct mb_draft *draft)
{
	size_t index;
	int attached;
	int error;

	error = keep_named_write(keep, (int64_t)text->changed, ".txt", text->bytes, text->length);
	for (index = 0U; index < count && error == 0; index++) {
		attached = keep_name_attached(files[index].name);
		if (attached)
			error = keep_loose_write(keep, &files[index], draft);
	}

	/* Succeeded when 0: all that is left of the draft is in the folder. */
	return error;
}

/*
 * Keeps one attachment as a file: "<date>-<16 hex>-<its name>" when the draft
 * tells its name, "<date>-<16 hex>.bin" otherwise.
 */
static int
keep_loose_write(
	struct ol_keep *keep,
	const struct keep_file *file,
	const struct mb_draft *draft)
{
	char ending[KEEP_ATTACHED_MOST + 2U];
	const char *wanted;
	unsigned long number;
	size_t length;
	size_t index;
	size_t at;
	unsigned char byte;
	int error;

	/* The name the draft gives the file of that number. */
	wanted = NULL;
	number = strtoul(file->name + KEEP_UUID_LENGTH + 1U, NULL, 10);
	for (index = 0U; draft != NULL && index < draft->file_count; index++) {
		if (draft->files[index].number == number && draft->files[index].name != NULL)
			wanted = draft->files[index].name;
	}

	/* No slash or control character, cut at a character's end. */
	(void)snprintf(ending, sizeof(ending), ".bin");
	if (wanted != NULL && wanted[0] != '\0') {
		length = strlen(wanted);
		if (length > KEEP_ATTACHED_MOST) {
			length = KEEP_ATTACHED_MOST;
			while (length > 0U && ((unsigned char)wanted[length] & 0xc0U) == 0x80U)
				length--;
		}
		(void)snprintf(ending, sizeof(ending), "-%.*s", (int)length, wanted);
		for (at = 0U; ending[at] != '\0'; at++) {
			byte = (unsigned char)ending[at];
			if (byte == '/' || byte < 0x20U || byte == 0x7fU)
				ending[at] = '_';
		}
	}
	error = keep_named_write(keep, (int64_t)file->changed, ending, file->bytes, file->length);

	/* Succeeded when 0: the file is in the folder. */
	return error;
}

/* Writes a draft as a message, from the bytes of its attachments in memory. */
static int
keep_draft_write(
	struct ol_keep *keep,
	const struct mb_draft *draft,
	struct keep_file **used,
	int unsure)
{
	struct ml_attachment *attachments;
	const char *to;
	const char *cc;
	const char *subject;
	const char *body;
	char *raw;
	size_t length;
	size_t index;
	int error;

	/* The attachments, the bytes as read. */
	attachments = NULL;
	if (draft->file_count != 0U) {
		attachments = calloc(draft->file_count, sizeof(*attachments));
		if (attachments == NULL)
			return ENOMEM;
	}
	for (index = 0U; index < draft->file_count; index++) {
		(void)snprintf(attachments[index].name, sizeof(attachments[index].name), "%s", draft->files[index].name);
		(void)snprintf(attachments[index].type, sizeof(attachments[index].type), "%s", draft->files[index].type);
		attachments[index].data = used[index]->bytes;
		attachments[index].length = used[index]->length;
	}

	/* An empty text of a draft is NULL; the message's fields are not. */
	to = "";
	if (draft->to != NULL)
		to = draft->to;
	cc = "";
	if (draft->cc != NULL)
		cc = draft->cc;
	subject = "";
	if (draft->subject != NULL)
		subject = draft->subject;
	body = "";
	if (draft->body != NULL)
		body = draft->body;
	raw = NULL;
	length = 0U;
	error = ml_compose_draft(to, cc, subject, body, draft->reply_id, attachments, draft->file_count, unsure, (time_t)draft->saved, &raw, &length);
	free(attachments);
	if (error != 0)
		return error;
	error = keep_named_write(keep, draft->saved, ".eml", raw, length);
	free(raw);

	/* Succeeded when 0: the draft is in the folder. */
	return error;
}

/* Writes a file named as a draft kept on this computer: "<date>-<16 hex>-d.eml", or another ending without the mark. */
static int
keep_named_write(
	struct ol_keep *keep,
	int64_t date,
	const char *ending,
	const void *bytes,
	size_t length)
{
	char name[MB_LOCAL_NAME_ROOM];
	unsigned flags;
	char *dot;
	size_t room;
	int message;
	int error;

	/* Only a message has the mark of a draft in its name. */
	message = strcmp(ending, ".eml") == 0;
	flags = 0U;
	if (message)
		flags = MB_LOCAL_DRAFT;
	error = mb_local_name(date, flags, name);
	if (error != 0)
		return error;
	dot = strrchr(name, '.');
	if (dot != NULL) {
		room = sizeof(name) - (size_t)(dot - name);
		(void)snprintf(dot, room, "%s", ending);
	}
	error = ol_keep_bytes(keep, name, bytes, length);

	/* Succeeded when 0: the file is staged. */
	return error;
}

/* Reads a whole regular file of at most most bytes; ENOENT, EIO, ENOMEM.  The caller frees it. */
static int
keep_read_file(
	int directory,
	const char *path,
	size_t most,
	unsigned char **bytes,
	size_t *length,
	time_t *changed)
{
	struct stat status;
	unsigned char *buffer;
	size_t size;
	size_t done;
	ssize_t got;
	int descriptor;
	int failed;

	*bytes = NULL;
	*length = 0U;
	*changed = 0;
	descriptor = openat(directory, path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	failed = fstat(descriptor, &status);
	if (failed != 0 || !S_ISREG(status.st_mode) || status.st_size < 0 || (uint64_t)status.st_size > most) {
		(void)close(descriptor);
		return EIO;
	}
	size = (size_t)status.st_size;
	buffer = malloc(size + 1U);
	if (buffer == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}
	done = 0U;
	while (done < size) {
		got = read(descriptor, buffer + done, size - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		done += (size_t)got;
	}
	(void)close(descriptor);
	if (done != size) {
		free(buffer);
		return EIO;
	}
	buffer[size] = '\0';

	/* Succeeded: the caller has the bytes. */
	*bytes = buffer;
	*length = size;
	*changed = status.st_mtime;
	return 0;
}

/* Whether the record of the drafts holds this mark. */
static int
keep_mark_same(
	struct ol_db *db,
	const char *mark)
{
	struct mj_value *root;
	const char *kept;
	void *value;
	size_t length;
	int64_t version;
	int same;
	int differs;
	int error;

	value = NULL;
	length = 0U;
	error = ol_db_get(db, KEEP_DRAFTS_KEY, &value, &length);
	if (error != 0)
		return 0;
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error != 0)
		return 0;
	same = 0;
	version = 0;
	error = ol_json_integer(root, "v", &version);
	kept = ol_json_text(root, "mark");
	if (error == 0 && version == KEEP_DRAFTS_VERSION && kept != NULL) {
		differs = strcmp(kept, mark);
		if (differs == 0)
			same = 1;
	}
	mj_free(root);

	/* Nonzero: the drafts are those counted. */
	return same;
}

/* Records what the drafts look like. */
static int
keep_mark_store(
	struct ol_db *db,
	const char *mark)
{
	struct ol_batch *batch;
	char value[128];
	int written;
	int error;

	written = snprintf(value, sizeof(value), "{\"v\":%d,\"mark\":\"%s\"}", KEEP_DRAFTS_VERSION, mark);
	if (written < 0 || (size_t)written >= sizeof(value))
		return EOVERFLOW;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, KEEP_DRAFTS_KEY, value, (size_t)written);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);

	/* Succeeded when 0: the mark is on the disk. */
	return error;
}
