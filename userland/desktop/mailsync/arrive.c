/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The notifications of mailsync (arrive.h).
 *
 * A new message is one the inbox's table did not have before a page of the
 * changes was committed, unread, not a draft and dated within the last hour,
 * so that a first reading, a reading from the start, and an old message put
 * back into the inbox tell nothing.  Up to three of a round are told one by
 * one; more of them are told in one line.  A sign-in code is looked for in
 * the body of one that has just come, fetched into a file whose name goes at
 * once; the compositor is told of it.  A message that could not be sent is
 * told once: the mark of having been told is committed first, so that a stop
 * between the two loses the notification rather than repeating it.
 *
 * No subject, sender, code or body is ever logged, and the memory that held
 * a body or a code is cleared after use.
 */

#include "userland/desktop/mailsync/arrive.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The name the notifications are sent under, which the user's settings know. */
#define ARRIVE_APP		"mailer"

/* The most messages of one round told one by one. */
#define ARRIVE_EACH_MOST	3U

/* How old a new message may be to be told, and how far ahead of the clock. */
#define ARRIVE_FRESH_S		3600LL
#define ARRIVE_AHEAD_S		600LL

/* How old a message may be, and how large, for a sign-in code to be looked for. */
#define ARRIVE_CODE_S		600LL
#define ARRIVE_CODE_BYTES	(1024LL * 1024LL)

/* Room of the path of the file a body is fetched into. */
#define ARRIVE_PATH_ROOM	1024U

/* The words that stand for a subject that is empty. */
#define ARRIVE_NO_SUBJECT	"(No subject)"

/* The word a change held for the account having come back carries. */
#define ARRIVE_RETURNED		"returned"

/* What the compositor is told of one arrival, until the main thread tells it. */
struct arrive_mail {
	char account[sizeof(((struct ol_account *)0)->address)];
	char from[MB_ADDRESS_MAX + 1U];
	char subject[MB_SUBJECT_MAX + 1U];
	char code[ML_CODE_MAX];
};

static void arrive_add(struct mail_arrivals *arrivals, const char *key);
static int arrive_fresh(const struct mb_item *item, int64_t now);
static int arrive_visible(struct ol_queue *queue, struct ol_db *db, const char *key, struct mb_item *item);
static void arrive_one(struct ol_worker *worker, const struct mail_remote *remote, struct mail_line *line, const char *key, const struct mb_item *item, int64_t now);
static void arrive_code(const struct mail_remote *remote, struct mail_line *line, const char *key, char code[ML_CODE_MAX]);
static int arrive_file(const char *directory, int *output);
static void arrive_search(int output, char code[ML_CODE_MAX]);
static void arrive_say(struct kl_system *system, void *context);
static void arrive_notify(struct ol_worker *worker, const char *title, const char *body);
static int arrive_told(struct ol_db *db, const struct ol_change *change);

/*
 * Notes the messages of one page of the inbox that the table does not have
 * yet.  It is called before the page is committed, and only for the changes
 * since a mark: never for a first reading or one from the start.
 */
void
mail_arrive_page(
	struct mail_arrivals *arrivals,
	struct ol_db *db,
	const char *stream,
	const struct ol_page *page,
	int64_t now)
{
	struct mb_item item;
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	size_t at;
	int gone;
	int fresh;
	int error;

	/* Each message the page brings. */
	for (at = 0U; at < page->count; at++) {
		if (page->items[at].gone != 0)
			continue;
		error = ol_key(key, sizeof(key), stream, page->items[at].id);
		if (error != 0)
			continue;

		/* One the table has is not new. */
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(db, key, &value, &length, &gone);
		free(value);
		if (error != ENOENT)
			continue;

		/* It is noted when it is worth telling. */
		mb_item_init(&item);
		error = mb_item_read(page->items[at].value, page->items[at].length, &item);
		if (error != 0)
			continue;
		fresh = arrive_fresh(&item, now);
		mb_item_clear(&item);
		if (fresh != 0)
			arrive_add(arrivals, key);
	}
}

/*
 * Tells of the messages noted, once their folder is committed, and empties
 * the list.  A message the changes that wait take out of the inbox, or mark
 * read, is left out.
 */
void
mail_arrive_tell(
	struct mail_arrivals *arrivals,
	struct ol_worker *worker,
	const struct mail_remote *remote,
	struct mail_line *line,
	int64_t now)
{
	struct mb_item each[ARRIVE_EACH_MOST];
	const char *keys[ARRIVE_EACH_MOST];
	struct mb_item item;
	struct ol_queue *queue;
	const struct ol_account *account;
	char title[64];
	size_t total;
	size_t shown;
	size_t at;
	int visible;

	/* Nothing was noted. */
	if (arrivals->count == 0U && arrivals->more == 0U)
		return;

	/* A change the window has just put is laid over too. */
	queue = ol_worker_queue(worker);
	(void)ol_queue_take(queue, NULL);

	/* Those the window would show as new mail of the inbox. */
	total = 0U;
	shown = 0U;
	for (at = 0U; at < arrivals->count; at++) {
		mb_item_init(&item);
		visible = arrive_visible(queue, line->db, arrivals->keys[at], &item);
		if (visible == 0) {
			mb_item_clear(&item);
			continue;
		}
		total++;
		if (shown >= ARRIVE_EACH_MOST) {
			mb_item_clear(&item);
			continue;
		}
		each[shown] = item;
		keys[shown] = arrivals->keys[at];
		shown++;
	}
	total += arrivals->more;

	/* One by one, or all of them in one line. */
	if (total > ARRIVE_EACH_MOST) {
		account = ol_worker_account(worker);
		(void)snprintf(title, sizeof(title), "%zu new messages", total);
		arrive_notify(worker, title, account->address);
	} else {
		for (at = 0U; at < shown; at++)
			arrive_one(worker, remote, line, keys[at], &each[at], now);
	}

	/* The list is empty again. */
	for (at = 0U; at < shown; at++)
		mb_item_clear(&each[at]);
	mail_arrive_drop(arrivals);
}

/*
 * Forgets the messages noted: their folder was not committed.
 */
void
mail_arrive_drop(
	struct mail_arrivals *arrivals)
{
	size_t at;

	for (at = 0U; at < arrivals->count; at++) {
		free(arrivals->keys[at]);
		arrivals->keys[at] = NULL;
	}
	arrivals->count = 0U;
	arrivals->more = 0U;
}

/*
 * Tells of the messages that could not be sent and that the user has not been
 * told of yet: one by one up to three, else in one line.  Those held because
 * the account came back, and those the service accepted, are not told.
 */
void
mail_arrive_unsent(
	struct ol_worker *worker,
	int64_t now)
{
	char *subjects[ARRIVE_EACH_MOST];
	struct ol_change change;
	struct ol_queue *queue;
	struct ol_db *db;
	const struct ol_account *account;
	const char *subject;
	char title[64];
	uint64_t after;
	size_t count;
	size_t at;
	int returned;
	int marked;
	int error;

	/* Nothing here depends on the time: a change blocked is told once. */
	(void)now;

	/* The sends that are blocked, each marked as told before it is told. */
	queue = ol_worker_queue(worker);
	db = ol_worker_db(worker);
	after = 0U;
	count = 0U;
	for (;;) {
		error = ol_queue_next(queue, NULL, after, &change);
		if (error != 0)
			break;
		after = change.seq;
		returned = strcmp(change.error, ARRIVE_RETURNED);
		if (change.op != MB_OP_SEND || change.state != OL_CHANGE_BLOCKED || returned == 0) {
			ol_change_clear(&change);
			continue;
		}
		marked = arrive_told(db, &change);
		if (marked == 0) {
			ol_change_clear(&change);
			continue;
		}

		/* Its subject, kept while there is room to tell it alone. */
		if (count < ARRIVE_EACH_MOST) {
			subject = NULL;
			if (change.patch != NULL && change.patch->type == MJ_OBJECT)
				subject = ol_json_text(change.patch, "subject");
			if (subject == NULL || subject[0] == '\0')
				subject = ARRIVE_NO_SUBJECT;
			subjects[count] = strdup(subject);
		}
		count++;
		ol_change_clear(&change);
	}

	/* One by one, or all of them in one line. */
	if (count > ARRIVE_EACH_MOST) {
		account = ol_worker_account(worker);
		(void)snprintf(title, sizeof(title), "%zu messages could not be sent", count);
		arrive_notify(worker, title, account->address);
	} else {
		for (at = 0U; at < count; at++)
			arrive_notify(worker, "A message could not be sent", subjects[at]);
	}

	/* The subjects kept. */
	for (at = 0U; at < count && at < ARRIVE_EACH_MOST; at++)
		free(subjects[at]);
}

/* Adds a key once; one there is no room for is only counted. */
static void
arrive_add(
	struct mail_arrivals *arrivals,
	const char *key)
{
	char *copy;
	size_t at;
	int compare;

	/* A page given again brings the same messages. */
	for (at = 0U; at < arrivals->count; at++) {
		compare = strcmp(arrivals->keys[at], key);
		if (compare == 0)
			return;
	}

	if (arrivals->count >= MAIL_ARRIVED_MOST) {
		arrivals->more++;
		return;
	}
	copy = strdup(key);
	if (copy == NULL)
		return;
	arrivals->keys[arrivals->count] = copy;
	arrivals->count++;
}

/* 1: unread, not a draft, and dated within the last hour. */
static int
arrive_fresh(
	const struct mb_item *item,
	int64_t now)
{
	if (item->read != 0 || item->draft != 0)
		return 0;
	if (item->date < now - ARRIVE_FRESH_S || item->date > now + ARRIVE_AHEAD_S)
		return 0;

	/* Succeeded: it is new mail. */
	return 1;
}

/*
 * 1: the table has the message, and with the changes that wait laid over it,
 * it is an unread message still in the folder it came into.  The item is
 * filled when 1.
 */
static int
arrive_visible(
	struct ol_queue *queue,
	struct ol_db *db,
	const char *key,
	struct mb_item *item)
{
	const struct ol_change *one;
	struct ol_change change;
	char stream[MB_STREAM_ROOM];
	char now_stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	void *value;
	size_t length;
	uint64_t after;
	int hidden;
	int removed;
	int gone;
	int compare;
	int error;

	/* The folder it came into. */
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return 0;

	/* The message as the table has it now. */
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error != 0)
		return 0;
	if (gone != 0) {
		free(value);
		return 0;
	}
	error = mb_item_read(value, length, item);
	free(value);
	if (error != 0)
		return 0;

	/* The changes that wait for it, in their order. */
	memcpy(now_stream, stream, sizeof(now_stream));
	removed = 0;
	after = 0U;
	for (;;) {
		error = ol_queue_next(queue, key, after, &change);
		if (error != 0)
			break;
		after = change.seq;
		one = &change;
		hidden = 0;
		(void)mb_overlay(item, now_stream, &hidden, &one, 1U);
		if (hidden != 0)
			removed = 1;
		ol_change_clear(&change);
	}

	/* Removed, read, a draft, or moved out of the folder. */
	compare = strcmp(now_stream, stream);
	if (removed != 0 || item->read != 0 || item->draft != 0 || compare != 0)
		return 0;

	/* Succeeded: new mail the user would find. */
	return 1;
}

/* Tells of one new message, and of it to the compositor with its code. */
static void
arrive_one(
	struct ol_worker *worker,
	const struct mail_remote *remote,
	struct mail_line *line,
	const char *key,
	const struct mb_item *item,
	int64_t now)
{
	const struct ol_account *account;
	struct arrive_mail *mail;
	const char *from;
	const char *subject;
	char title[MB_ADDRESS_MAX + 32U];
	int cancelled;

	/* The sender's name, else its address. */
	from = item->from.name;
	if (from == NULL || from[0] == '\0')
		from = item->from.address;
	if (from == NULL)
		from = "";
	subject = item->subject;
	if (subject == NULL || subject[0] == '\0')
		subject = ARRIVE_NO_SUBJECT;

	/* The notification. */
	(void)snprintf(title, sizeof(title), "New mail from %s", from);
	arrive_notify(worker, title, subject);

	/* What the compositor is told of the arrival; without room it is not. */
	mail = calloc(1U, sizeof(*mail));
	if (mail == NULL)
		return;
	account = ol_worker_account(worker);
	(void)snprintf(mail->account, sizeof(mail->account), "%s", account->address);
	(void)snprintf(mail->from, sizeof(mail->from), "%s", from);
	if (item->subject != NULL)
		(void)snprintf(mail->subject, sizeof(mail->subject), "%s", item->subject);

	/* A sign-in code of one that has just come and is not large. */
	cancelled = ol_cancel_is_set(line->cancel);
	if (cancelled == 0 && item->date >= now - ARRIVE_CODE_S && item->size <= ARRIVE_CODE_BYTES)
		arrive_code(remote, line, key, mail->code);

	/* The main thread tells it, and releases it. */
	ol_worker_on_main(worker, arrive_say, mail);
}

/* The sign-in code of a message's body; code is left empty when there is none or the body cannot be had. */
static void
arrive_code(
	const struct mail_remote *remote,
	struct mail_line *line,
	const char *key,
	char code[ML_CODE_MAX])
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	int output;
	int error;

	/* The message's name at the service. */
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return;

	/* The body goes into a file that has no name. */
	output = -1;
	error = arrive_file(line->directory, &output);
	if (error != 0)
		return;
	memset(&outcome, 0, sizeof(outcome));
	remote->body(line, id, output, &outcome);
	if (outcome.kind == OL_DONE)
		arrive_search(output, code);
	ol_outcome_clear(&outcome);
	(void)close(output);
}

/* Opens a file under the account's body/ and takes its name away at once. */
static int
arrive_file(
	const char *directory,
	int *output)
{
	char path[ARRIVE_PATH_ROOM];
	char name[17];
	char uuid[37];
	int length;
	int status;
	int error;

	/* The directory of the bodies. */
	length = snprintf(path, sizeof(path), "%s/body", directory);
	if (length < 0 || (size_t)length >= sizeof(path))
		return ENAMETOOLONG;
	status = mkdir(path, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;

	/* A name no other file has: sixteen digits of a new uuid. */
	error = mb_uuid_new(uuid);
	if (error != 0)
		return error;
	memcpy(name, uuid, 8U);
	memcpy(name + 8, uuid + 9, 4U);
	memcpy(name + 12, uuid + 14, 4U);
	name[16] = '\0';
	length = snprintf(path, sizeof(path), "%s/body/.arrive-%s", directory, name);
	if (length < 0 || (size_t)length >= sizeof(path))
		return ENAMETOOLONG;

	*output = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (*output < 0)
		return errno;
	(void)unlink(path);

	/* Succeeded: the file goes when it is closed. */
	return 0;
}

/* Reads a message of at most ARRIVE_CODE_BYTES from the file and takes its code. */
static void
arrive_search(
	int output,
	char code[ML_CODE_MAX])
{
	struct ml_parsed parsed;
	struct stat information;
	char *raw;
	size_t size;
	size_t done;
	ssize_t got;
	off_t at;
	int status;
	int error;

	/* One that is large is not read. */
	status = fstat(output, &information);
	if (status != 0 || information.st_size <= 0 || information.st_size > ARRIVE_CODE_BYTES)
		return;
	size = (size_t)information.st_size;
	raw = malloc(size + 1U);
	if (raw == NULL)
		return;

	/* The whole message. */
	at = lseek(output, 0, SEEK_SET);
	done = 0U;
	while (at == 0 && done < size) {
		got = read(output, raw + done, size - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		done += (size_t)got;
	}
	raw[done] = '\0';

	/* The code its parts give, and the memory cleared behind it. */
	if (done == size) {
		memset(&parsed, 0, sizeof(parsed));
		error = ml_mime_parse(raw, size, &parsed);
		if (error == 0) {
			(void)snprintf(code, ML_CODE_MAX, "%s", parsed.code);
			if (parsed.body != NULL)
				explicit_bzero(parsed.body, strlen(parsed.body));
			ml_mime_release(&parsed);
		}
		explicit_bzero(&parsed, sizeof(parsed));
	}
	explicit_bzero(raw, size + 1U);
	free(raw);
}

/* On the main thread: tells the compositor of an arrival and releases it. */
static void
arrive_say(
	struct kl_system *system,
	void *context)
{
	struct arrive_mail *mail;
	struct kl_mail_arrival arrival;

	mail = context;
	if (system != NULL) {
		memset(&arrival, 0, sizeof(arrival));
		arrival.account = mail->account;
		arrival.from = mail->from;
		arrival.subject = mail->subject;
		arrival.code = mail->code;
		(void)kl_system_mail_arrived(system, &arrival, NULL);
	}
	explicit_bzero(mail, sizeof(*mail));
	free(mail);
}

/* Posts one notification under Mail's name. */
static void
arrive_notify(
	struct ol_worker *worker,
	const char *title,
	const char *body)
{
	struct kl_notification notification;

	memset(&notification, 0, sizeof(notification));
	notification.app = ARRIVE_APP;
	notification.title = title;
	notification.body = body;
	ol_worker_notify(worker, &notification);
}

/*
 * Commits that the user is told of a send that is blocked; 1 when it was not
 * told before and the mark is committed.  A send the service accepted, and
 * one whose record cannot be read (so could not be marked), give 0.
 */
static int
arrive_told(
	struct ol_db *db,
	const struct ol_change *change)
{
	struct mail_sending sending;
	struct mail_stage stage;
	int error;

	/* What the record says; none is a send that had no stage. */
	memset(&stage, 0, sizeof(stage));
	error = mail_stage_read(db, change->uuid, &stage);
	if (error != 0 && error != ENOENT)
		return 0;
	if (stage.told != 0 || stage.stage == MAIL_STAGE_SENT) {
		mail_stage_clear(&stage);
		return 0;
	}

	/* The mark first: a stop after it loses the notification, never repeats it. */
	stage.told = 1;
	memset(&sending, 0, sizeof(sending));
	sending.db = db;
	error = mail_stage_store(&sending, change, &stage);
	mail_stage_clear(&stage);
	if (error != 0)
		return 0;

	/* Succeeded: to be told now. */
	return 1;
}
