/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what mailsync keeps when an account goes (mailsync/keep.c):
 * the test plays Settings on the control socket (HOLD, UNSENT, KEEP, FORGET)
 * and accountd, with the drafts and the waiting changes written into the
 * account while the daemon is stopped.  The daemon's build can kill or stop
 * itself while keeping or removing, and fail a write (mail-keep-hooks.c).
 *
 * The resident's test is included for its world of daemon, accountd-fake and
 * fake service.
 */

#define main daemon_test_main
#include "mail-daemon-host-test.c"
#undef main

#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/local.h"
#include "userland/desktop/mailsync/send.h"

#include <dirent.h>
#include <sha2.h>
#include <sys/time.h>

/* The mail use of an account, as Settings names it in HOLD. */
#define USE_REMOVAL	0U
#define USE_MAIL	1U

/* The big attachment of one waiting message, and the draft's. */
#define BIG_BYTES	((size_t)12 * 1024 * 1024)
#define SMALL_BYTES	((size_t)100 * 1024)

/* The messages a fixture holds that must be kept: four to send and two drafts. */
#define KEPT_MOST	6U

/* The messages expected in the folder, byte for byte. */
struct expected {
	char *bytes;
	size_t length;
};

/* What a fixture put into the account. */
struct fixture {
	struct expected kept[KEPT_MOST];
	size_t kept_count;
	char plain_draft[37];
	char file_draft[37];
	char payload_of_normal[37];
	unsigned char *small;
};

/* The answer of a request of Settings. */
struct reply {
	char *json;
	int error;
};

static unsigned long long test_seed;

/* The account's directory in the world's home. */
static void
account_path(
	const struct world *world,
	const char *rest,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/mail/" ID_A "%s", world->home, rest);
}

/* Fills bytes that differ from place to place. */
static void
bytes_fill(
	unsigned char *bytes,
	size_t length)
{
	size_t at;

	for (at = 0U; at < length; at++) {
		test_seed = test_seed * 6364136223846793005ULL + 1442695040888963407ULL;
		bytes[at] = (unsigned char)(test_seed >> 33);
	}
}

/* Reads a whole file; NULL when it cannot be. */
static char *
file_read(
	const char *path,
	size_t *length)
{
	struct stat status;
	FILE *file;
	char *bytes;

	*length = 0U;
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	if (fstat(fileno(file), &status) != 0) {
		fclose(file);
		return NULL;
	}
	bytes = malloc((size_t)status.st_size + 1U);
	if (bytes == NULL)
		abort();
	*length = fread(bytes, 1U, (size_t)status.st_size, file);
	bytes[*length] = '\0';
	fclose(file);
	return bytes;
}

/* Writes a whole file. */
static void
file_write(
	const char *path,
	const void *bytes,
	size_t length)
{
	FILE *file;

	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	CHECK(fwrite(bytes, 1U, length, file) == length);
	CHECK(fclose(file) == 0);
}

/* Orders two names. */
static int
name_order(
	const void *first,
	const void *second)
{
	return strcmp(*(char *const *)first, *(char *const *)second);
}

/* Mixes the names and bytes of a directory's files into a digest. */
static void
directory_digest(
	const char *path,
	SHA2_CTX *sha)
{
	const struct dirent *entry;
	DIR *stream;
	char *names[256];
	char file[1400];
	char *bytes;
	size_t count;
	size_t length;
	size_t index;

	stream = opendir(path);
	if (stream == NULL)
		return;
	count = 0U;
	while ((entry = readdir(stream)) != NULL && count < 256U) {
		if (entry->d_name[0] == '.')
			continue;
		names[count++] = strdup(entry->d_name);
	}
	closedir(stream);
	qsort(names, count, sizeof(names[0]), name_order);
	for (index = 0U; index < count; index++) {
		(void)snprintf(file, sizeof(file), "%s/%s", path, names[index]);
		bytes = file_read(file, &length);
		SHA256Update(sha, (const uint8_t *)names[index], strlen(names[index]) + 1U);
		if (bytes != NULL)
			SHA256Update(sha, (const uint8_t *)bytes, length);
		free(bytes);
		free(names[index]);
	}
}

/* What the user wrote, as it is on the disk: drafts/ and payload/. */
static void
originals_digest(
	const struct world *world,
	char digest[SHA256_DIGEST_STRING_LENGTH])
{
	SHA2_CTX sha;
	char path[800];

	SHA256Init(&sha);
	account_path(world, "/drafts", path, sizeof(path));
	directory_digest(path, &sha);
	account_path(world, "/payload", path, sizeof(path));
	directory_digest(path, &sha);
	SHA256End(&sha, digest);
}

/* Counts the folders below ~/Documents/Mail whose names begin with prefix; the last one found is given. */
static size_t
folders_count(
	const struct world *world,
	const char *prefix,
	char *found,
	size_t room)
{
	const struct dirent *entry;
	DIR *stream;
	char path[600];
	size_t count;

	(void)snprintf(path, sizeof(path), "%s/Documents/Mail", world->home);
	stream = opendir(path);
	if (stream == NULL)
		return 0U;
	count = 0U;
	while ((entry = readdir(stream)) != NULL) {
		if (strncmp(entry->d_name, prefix, strlen(prefix)) != 0)
			continue;
		count++;
		if (found != NULL)
			(void)snprintf(found, room, "%s/%s", path, entry->d_name);
	}
	closedir(stream);
	return count;
}

/* Sends a request of Settings and waits for its answer; the error is -1 when none came. */
static struct reply
settings_ask(
	struct world *world,
	unsigned op,
	const char *json)
{
	struct reply reply;
	struct mj_value *root;
	uint32_t request;
	uint32_t answered;
	size_t kind;
	int64_t end;
	int64_t code;
	char *answer;
	int sent;

	reply.json = NULL;
	reply.error = -1;
	end = mono_ms() + 30000;
	sent = ol_watch_send(world->watch, 0U, op, json, &request);
	while (sent != 0 && mono_ms() < end) {
		sleep_ms(50);
		sent = ol_watch_send(world->watch, 0U, op, json, &request);
	}
	if (sent != 0)
		return reply;
	while (mono_ms() < end) {
		answer = NULL;
		if (ol_watch_answer(world->watch, &kind, &answered, &answer) == 0) {
			sleep_ms(10);
			continue;
		}
		if (answered != request) {
			free(answer);
			continue;
		}
		reply.json = answer;
		reply.error = 0;
		root = NULL;
		if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
			code = 0;
			if (ol_json_integer(root, "error", &code) == 0)
				reply.error = (int)code;
			mj_free(root);
		}
		return reply;
	}
	return reply;
}

/* A request whose answer only its error matters. */
static int
settings_do(
	struct world *world,
	unsigned op,
	const char *json)
{
	struct reply reply;

	reply = settings_ask(world, op, json);
	free(reply.json);
	return reply.error;
}

/* HOLD for a removal or a use. */
static int
hold(
	struct world *world,
	unsigned use)
{
	char json[96];
	int error;
	int64_t end;

	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\",\"use\":%u}", use);
	end = mono_ms() + 15000;
	for (;;) {
		error = settings_do(world, OL_OP_HOLD, json);
		if ((error != ENOTCONN && error != ENOENT && error != -1) || mono_ms() >= end)
			return error;
		sleep_ms(100);
	}
}

/* The integer of an answer. */
static int64_t
reply_integer(
	const struct reply *reply,
	const char *key)
{
	struct mj_value *root;
	int64_t value;

	value = -1;
	root = NULL;
	if (reply->json != NULL && ol_json_parse(reply->json, strlen(reply->json), &root) == 0) {
		(void)ol_json_integer(root, key, &value);
		mj_free(root);
	}
	return value;
}

/* How many of one word UNSENT told, or 0. */
static int64_t
reply_item(
	const struct reply *reply,
	const char *word)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *name;
	int64_t count;

	count = 0;
	root = NULL;
	if (reply->json == NULL || ol_json_parse(reply->json, strlen(reply->json), &root) != 0)
		return -1;
	items = mj_get(root, "items");
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		name = ol_json_text(item, "word");
		if (name != NULL && strcmp(name, word) == 0)
			(void)ol_json_integer(item, "count", &count);
	}
	mj_free(root);
	return count;
}

/* UNSENT; through is the queue's last number. */
static struct reply
unsent(
	struct world *world,
	int64_t *through)
{
	struct reply reply;

	reply = settings_ask(world, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}");
	CHECK(reply.error == 0);
	if (through != NULL)
		*through = reply_integer(&reply, "through");
	return reply;
}

/* KEEP; the name it got is copied out. */
static int
keep(
	struct world *world,
	char *name,
	size_t room,
	int64_t *count)
{
	struct reply reply;
	struct mj_value *root;
	const char *kept;

	reply = settings_ask(world, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}");
	if (name != NULL)
		name[0] = '\0';
	root = NULL;
	if (reply.error == 0 && reply.json != NULL && ol_json_parse(reply.json, strlen(reply.json), &root) == 0) {
		kept = ol_json_text(root, "name");
		if (name != NULL && kept != NULL)
			(void)snprintf(name, room, "%s", kept);
		if (count != NULL)
			(void)ol_json_integer(root, "count", count);
		mj_free(root);
	}
	free(reply.json);
	return reply.error;
}

/* FORGET with the through of UNSENT and no stay. */
static int
forget(
	struct world *world,
	int64_t through)
{
	char json[128];

	(void)snprintf(json, sizeof(json), "{\"account\":\"" ID_A "\",\"through\":%lld,\"stay\":\"\"}", (long long)through);
	return settings_do(world, OL_OP_FORGET, json);
}

/* UNFORGET, which keeps the account held. */
static void
unforget(
	struct world *world)
{
	CHECK(settings_do(world, OL_OP_UNFORGET, "{\"account\":\"" ID_A "\"}") == 0);
}

/* accountd takes the account away, or turns its use for mail off. */
static void
account_go(
	struct world *world,
	unsigned use)
{
	if (use == USE_REMOVAL)
		acct_write(world, "");
	else
		acct_write(world, ID_A "\t1\t0\t0\tsecret93@example.com\tMailUser\t" TOKEN_A "\t3600\n");
	(void)kill(world->acct, SIGHUP);
}

/* Waits until the account's directory is gone. */
static int
account_gone(
	const struct world *world,
	int timeout_ms)
{
	struct stat status;
	char path[800];
	int64_t end;

	account_path(world, "", path, sizeof(path));
	end = mono_ms() + timeout_ms;
	while (stat(path, &status) == 0) {
		if (mono_ms() >= end)
			return 0;
		sleep_ms(50);
	}
	return 1;
}

/* A world with a read table, its daemon stopped. */
static void
keep_world(
	struct world *world)
{
	char inbox[MB_KEY_ROOM];
	char *data;

	item_prefix("F-INBOX", inbox, sizeof(inbox));
	data = mailbox_data(3U, 0U, 0U, 0U, 100U);
	world_start(world, binary_long, account_a, data, NULL);
	free(data);
	CHECK(wait_phase(world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(world, ID_A, inbox, 3U, 10000));
	CHECK(world_stop_daemon(world, SIGTERM) >= 0);
}

/* Starts the daemon again with every request of the service refused for now. */
static void
keep_daemon(
	struct world *world)
{
	server_plan("{\"rules\":[{\"when\":{\"path\":\".*\",\"count\":null},\"do\":{\"status\":503}}]}");
	world_daemon(world);
}

/* Stores a draft of the user's with a file of bytes or none; gives its uuid and saved time. */
static void
draft_put(
	const struct world *world,
	const char *subject,
	const char *body,
	const unsigned char *bytes,
	size_t length,
	const char *from_change,
	struct mb_draft *draft)
{
	char directory[800];
	unsigned number;

	account_path(world, "", directory, sizeof(directory));
	mb_draft_init(draft);
	draft->to = strdup("bob@example.net");
	draft->subject = strdup(subject);
	draft->body = strdup(body);
	CHECK(mb_uuid_new(draft->uuid) == 0);
	if (from_change != NULL)
		(void)snprintf(draft->from_change, sizeof(draft->from_change), "%s", from_change);
	if (bytes != NULL) {
		CHECK(mb_draft_new_file(draft, "report.bin", "application/octet-stream", length, &number) == 0);
		CHECK(mb_draft_put_file(directory, draft->uuid, number, bytes, length) == 0);
	}
	CHECK(mb_draft_store(directory, draft) == 0);
}

/* Writes the boundary of a message's parts as one word, for it holds the writer's process. */
static void
boundary_fix(
	char *bytes,
	size_t *length)
{
	static const char start[] = "=_keiland_";
	char *at;
	char *end;
	size_t taken;

	at = bytes;
	while ((at = strstr(at, start)) != NULL) {
		at += strlen(start);
		end = at;
		while ((*end >= '0' && *end <= '9') || *end == '_')
			end++;
		taken = (size_t)(end - at);
		memmove(at, end, *length - (size_t)(end - bytes) + 1U);
		*length -= taken;
	}
}

/* The message a kept draft must be. */
static void
expect_draft(
	struct fixture *fixture,
	const struct mb_draft *draft,
	unsigned char *bytes,
	size_t length)
{
	struct ml_attachment attachment;
	struct expected *expected;

	memset(&attachment, 0, sizeof(attachment));
	if (bytes != NULL) {
		(void)snprintf(attachment.name, sizeof(attachment.name), "report.bin");
		(void)snprintf(attachment.type, sizeof(attachment.type), "application/octet-stream");
		attachment.data = bytes;
		attachment.length = length;
	}
	expected = &fixture->kept[fixture->kept_count++];
	CHECK(ml_compose_draft(draft->to, "", draft->subject, draft->body, NULL, &attachment, bytes != NULL ? 1U : 0U, 0,
			       (time_t)draft->saved, &expected->bytes, &expected->length) == 0);
	boundary_fix(expected->bytes, &expected->length);
}

/* A message of the given subject, with a big attachment when asked; with its Message-ID, and without. */
static void
mime_make(
	const char *subject,
	int big,
	char **with,
	size_t *with_length,
	char **without,
	size_t *without_length)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned char *bytes;
	char head[512];
	char head_without[512];
	char *body;
	size_t room;
	size_t used;
	size_t at;
	size_t column;
	uint32_t three;

	(void)snprintf(head, sizeof(head),
		"From: MailUser <secret93@example.com>\r\nTo: bob@example.net\r\nSubject: %s\r\n"
		"Message-ID: <keep-%s@example.com>\r\nMIME-Version: 1.0\r\n", subject, subject);
	(void)snprintf(head_without, sizeof(head_without),
		"From: MailUser <secret93@example.com>\r\nTo: bob@example.net\r\nSubject: %s\r\n"
		"MIME-Version: 1.0\r\n", subject);
	room = big ? BIG_BYTES * 2U : 4096U;
	body = malloc(room);
	if (body == NULL)
		abort();
	if (!big) {
		used = (size_t)snprintf(body, room, "Content-Type: text/plain; charset=utf-8\r\n\r\nwords of %s\r\n", subject);
	} else {
		bytes = malloc(BIG_BYTES);
		if (bytes == NULL)
			abort();
		bytes_fill(bytes, BIG_BYTES);
		used = (size_t)snprintf(body, room,
			"Content-Type: multipart/mixed; boundary=\"b1\"\r\n\r\n--b1\r\nContent-Type: text/plain\r\n\r\nwords\r\n"
			"--b1\r\nContent-Type: application/octet-stream\r\nContent-Transfer-Encoding: base64\r\n"
			"Content-Disposition: attachment; filename=\"big.bin\"\r\n\r\n");
		column = 0U;
		for (at = 0U; at + 2U < BIG_BYTES; at += 3U) {
			three = (uint32_t)bytes[at] << 16 | (uint32_t)bytes[at + 1U] << 8 | bytes[at + 2U];
			body[used++] = alphabet[three >> 18];
			body[used++] = alphabet[(three >> 12) & 63U];
			body[used++] = alphabet[(three >> 6) & 63U];
			body[used++] = alphabet[three & 63U];
			column += 4U;
			if (column == 76U) {
				body[used++] = '\r';
				body[used++] = '\n';
				column = 0U;
			}
		}
		used += (size_t)snprintf(body + used, room - used, "\r\n--b1--\r\n");
		free(bytes);
	}
	*with_length = strlen(head) + used;
	*with = malloc(*with_length + 1U);
	*without_length = strlen(head_without) + used;
	*without = malloc(*without_length + 1U);
	if (*with == NULL || *without == NULL)
		abort();
	memcpy(*with, head, strlen(head));
	memcpy(*with + strlen(head), body, used);
	(*with)[*with_length] = '\0';
	memcpy(*without, head_without, strlen(head_without));
	memcpy(*without + strlen(head_without), body, used);
	(*without)[*without_length] = '\0';
	free(body);
}

/* Puts a change into the queue of the stopped daemon's account, not to be tried for a day. */
static void
change_put(
	struct ol_queue *queue,
	struct ol_change *change)
{
	change->next_time = (int64_t)time(NULL) + 86400;
	CHECK(ol_queue_add(queue, change, NULL) == 0);
}

/* Makes a change in the queue blocked with a word, as one the service refused. */
static void
change_block(
	struct ol_db *db,
	const char *uuid,
	const char *word)
{
	struct ol_change change;
	struct ol_batch *batch;
	char cursor[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	int unreadable;
	int has_cursor;
	int found;

	has_cursor = 0;
	found = 0;
	while (!found && ol_db_next(db, "q/", has_cursor ? cursor : NULL, key, sizeof(key)) == 0) {
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		memset(&change, 0, sizeof(change));
		unreadable = 0;
		if (ol_queue_db_read_change(db, key, &change, &unreadable) != 0)
			continue;
		if (strcmp(change.uuid, uuid) == 0) {
			found = 1;
			change.state = OL_CHANGE_BLOCKED;
			(void)snprintf(change.error, sizeof(change.error), "%s", word);
			batch = NULL;
			CHECK(ol_batch_new(&batch) == 0);
			CHECK(ol_queue_db_put_change(batch, &change) == 0);
			CHECK(ol_db_commit(db, batch) == 0);
			ol_batch_free(batch);
		}
		ol_change_clear(&change);
	}
	CHECK(found);
}

/*
 * Puts one message to send into the queue.  subject names it; big: 12 MiB of
 * attachment; draft: the draft it was written in, or NULL; kept: whether the
 * keeping must save it, and unsure whether it is marked so.
 */
static void
send_put(
	const struct world *world,
	struct ol_queue *queue,
	struct fixture *fixture,
	const char *subject,
	int big,
	const char *draft,
	int unsure,
	int kept,
	struct ol_change *change)
{
	static const char *const to[] = { "bob@example.net" };
	struct expected *expected;
	struct mb_letter letter;
	char path[900];
	char name[64];
	char message_id[96];
	char *with;
	char *without;
	size_t with_length;
	size_t without_length;
	size_t mark;

	mime_make(subject, big, &with, &with_length, &without, &without_length);
	memset(&letter, 0, sizeof(letter));
	(void)snprintf(message_id, sizeof(message_id), "<keep-%s@example.com>", subject);
	letter.message_id = message_id;
	letter.from = "secret93@example.com";
	letter.to = to;
	letter.to_count = 1U;
	letter.subject = subject;
	letter.draft = draft;
	CHECK(mb_change_send(&letter, change) == 0);
	(void)snprintf(name, sizeof(name), "/payload/%s", change->uuid);
	account_path(world, "/payload", path, sizeof(path));
	mkdir_p(path);
	account_path(world, name, path, sizeof(path));
	file_write(path, with, with_length);
	change->payload = strdup(change->uuid);
	change->payload_size = with_length;
	change->unsure = unsure;
	change_put(queue, change);

	if (kept) {
		expected = &fixture->kept[fixture->kept_count++];
		mark = unsure ? strlen("X-Keiland-Unsure: 1\r\n") : 0U;
		expected->length = mark + without_length;
		expected->bytes = malloc(expected->length + 1U);
		if (expected->bytes == NULL)
			abort();
		if (unsure)
			memcpy(expected->bytes, "X-Keiland-Unsure: 1\r\n", mark);
		memcpy(expected->bytes + mark, without, without_length);
		expected->bytes[expected->length] = '\0';
	}
	free(with);
	free(without);
}

/* Puts one change of a message of the inbox. */
static void
inbox_change_put(
	struct ol_db *db,
	struct ol_queue *queue,
	const char *id,
	unsigned op,
	const char *word)
{
	struct ol_change change;
	char key[MB_KEY_ROOM];
	char stream[MB_STREAM_ROOM];
	char archive[MB_STREAM_ROOM];

	message_key("F-INBOX", id, key, sizeof(key));
	CHECK(mb_stream("F-INBOX", stream) == 0);
	CHECK(mb_stream("F-ARCHIVE", archive) == 0);
	memset(&change, 0, sizeof(change));
	if (op == MB_OP_READ)
		CHECK(mb_change_read(key, 1, &change) == 0);
	else
		CHECK(mb_change_move(key, stream, archive, &change) == 0);
	CHECK(mb_uuid_new(change.uuid) == 0);
	change_put(queue, &change);
	if (word != NULL)
		change_block(db, change.uuid, word);
	ol_change_clear(&change);
}

/* Opens the stopped daemon's table and queue of the account. */
static void
account_open(
	const struct world *world,
	struct ol_db **db,
	struct ol_queue **queue)
{
	static const struct ol_queue_ops ops;
	char directory[800];
	char path[900];
	unsigned damaged;

	account_path(world, "", directory, sizeof(directory));
	(void)snprintf(path, sizeof(path), "%s/data.db", directory);
	damaged = 0U;
	*db = NULL;
	*queue = NULL;
	CHECK(ol_db_open(path, OL_DB_WRITE, db, &damaged) == 0);
	CHECK(damaged == 0U);
	CHECK(ol_queue_open(*db, directory, 0U, &ops, NULL, queue) == 0);
}

/*
 * The fixture of K1: four messages to send (plain, 12 MiB, refused, unsure),
 * one already sent, two drafts of the user's (one with a file), one still a
 * send's, one going, two reads, a move and a refused move.
 */
static void
fixture_put(
	const struct world *world,
	struct fixture *fixture)
{
	struct ol_change normal;
	struct ol_change change;
	struct mail_sending sending;
	struct mail_stage stage;
	struct mb_draft draft;
	struct mb_draft going;
	struct ol_db *db;
	struct ol_queue *queue;

	memset(fixture, 0, sizeof(*fixture));
	fixture->small = malloc(SMALL_BYTES);
	if (fixture->small == NULL)
		abort();
	bytes_fill(fixture->small, SMALL_BYTES);

	/* The drafts of the user's. */
	draft_put(world, "Draft one", "words of the first draft\nand more\n", NULL, 0U, NULL, &draft);
	(void)snprintf(fixture->plain_draft, sizeof(fixture->plain_draft), "%s", draft.uuid);
	expect_draft(fixture, &draft, NULL, 0U);
	mb_draft_clear(&draft);
	draft_put(world, "Draft two", "with a file\n", fixture->small, SMALL_BYTES, NULL, &draft);
	(void)snprintf(fixture->file_draft, sizeof(fixture->file_draft), "%s", draft.uuid);
	expect_draft(fixture, &draft, fixture->small, SMALL_BYTES);
	mb_draft_clear(&draft);
	draft_put(world, "Going draft", "sent from here\n", NULL, 0U, NULL, &going);

	/* The changes, into the queue. */
	account_open(world, &db, &queue);
	send_put(world, queue, fixture, "plain", 0, NULL, 0, 1, &normal);
	(void)snprintf(fixture->payload_of_normal, sizeof(fixture->payload_of_normal), "%s", normal.uuid);
	send_put(world, queue, fixture, "big", 1, going.uuid, 0, 1, &change);
	ol_change_clear(&change);
	send_put(world, queue, fixture, "refused", 0, NULL, 0, 1, &change);
	change_block(db, change.uuid, "refused");
	ol_change_clear(&change);
	send_put(world, queue, fixture, "unsure", 0, NULL, 1, 1, &change);
	ol_change_clear(&change);
	send_put(world, queue, fixture, "arrived", 0, NULL, 0, 0, &change);
	memset(&sending, 0, sizeof(sending));
	sending.db = db;
	memset(&stage, 0, sizeof(stage));
	stage.stage = MAIL_STAGE_SENT;
	CHECK(mail_stage_store(&sending, &change, &stage) == 0);
	change_block(db, change.uuid, "refused");
	ol_change_clear(&change);
	inbox_change_put(db, queue, "IN0000", MB_OP_READ, NULL);
	inbox_change_put(db, queue, "IN0001", MB_OP_READ, NULL);
	inbox_change_put(db, queue, "IN0002", MB_OP_MOVE, NULL);
	inbox_change_put(db, queue, "IN0001", MB_OP_MOVE, "refused");
	ol_queue_close(queue);
	ol_db_close(db);
	ol_change_clear(&normal);
	mb_draft_clear(&going);

	/* A draft still a waiting send's. */
	draft_put(world, "Moving draft", "taken back\n", NULL, 0U, fixture->payload_of_normal, &draft);
	mb_draft_clear(&draft);
}

/* Frees a fixture. */
static void
fixture_free(
	struct fixture *fixture)
{
	size_t index;

	for (index = 0U; index < fixture->kept_count; index++)
		free(fixture->kept[index].bytes);
	free(fixture->small);
}

/* Every expected message is a file of the folder, and there are no others. */
static void
folder_check(
	const char *folder,
	const struct fixture *fixture)
{
	const struct dirent *entry;
	DIR *stream;
	char path[1400];
	char *bytes;
	size_t length;
	size_t files;
	size_t unsure;
	size_t index;
	int found[KEPT_MOST];

	memset(found, 0, sizeof(found));
	files = 0U;
	unsure = 0U;
	stream = opendir(folder);
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	while ((entry = readdir(stream)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		files++;
		CHECK(strlen(entry->d_name) > 6U && strcmp(entry->d_name + strlen(entry->d_name) - 6U, "-d.eml") == 0);
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		bytes = file_read(path, &length);
		if (bytes == NULL)
			continue;
		CHECK(strstr(bytes, "\nMessage-ID:") == NULL && strncmp(bytes, "Message-ID:", 11U) != 0);
		boundary_fix(bytes, &length);
		if (strncmp(bytes, "X-Keiland-Unsure: 1\r\n", 21U) == 0)
			unsure++;
		for (index = 0U; index < fixture->kept_count; index++) {
			if (!found[index] && fixture->kept[index].length == length &&
			    memcmp(fixture->kept[index].bytes, bytes, length) == 0) {
				found[index] = 1;
				break;
			}
		}
		free(bytes);
	}
	closedir(stream);
	CHECK(files == KEPT_MOST);
	CHECK(unsure == 1U);
	for (index = 0U; index < fixture->kept_count; index++)
		CHECK(found[index]);
}

/* The draft kept reads as the message it was, and its file is the bytes it had. */
static void
folder_draft_check(
	const char *folder,
	const struct fixture *fixture)
{
	const struct dirent *entry;
	struct ml_parsed parsed;
	DIR *stream;
	char path[1400];
	char *bytes;
	const char *at;
	size_t length;
	size_t decoded;
	unsigned value;
	unsigned bits;
	uint32_t accumulator;
	int seen;
	int differs;

	seen = 0;
	stream = opendir(folder);
	if (stream == NULL)
		return;
	while ((entry = readdir(stream)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		bytes = file_read(path, &length);
		if (bytes == NULL || strstr(bytes, "Subject: Draft two") == NULL) {
			free(bytes);
			continue;
		}
		seen++;
		CHECK(ml_mime_parse(bytes, length, &parsed) == 0);
		CHECK(strcmp(parsed.to, "bob@example.net") == 0);
		CHECK(strcmp(parsed.subject, "Draft two") == 0);
		CHECK(strncmp(parsed.body, "with a file", 11U) == 0);
		CHECK(strcmp(parsed.file_name, "report.bin") == 0);
		ml_mime_release(&parsed);

		/* The attachment's base64 decodes to the draft's bytes. */
		at = strstr(bytes, "Content-Disposition: attachment");
		CHECK(at != NULL);
		at = at != NULL ? strstr(at, "\r\n\r\n") : NULL;
		CHECK(at != NULL);
		decoded = 0U;
		accumulator = 0U;
		bits = 0U;
		differs = 0;
		for (at = at != NULL ? at + 4 : ""; *at != '\0' && *at != '-' && *at != '='; at++) {
			if (*at >= 'A' && *at <= 'Z')
				value = (unsigned)(*at - 'A');
			else if (*at >= 'a' && *at <= 'z')
				value = (unsigned)(*at - 'a') + 26U;
			else if (*at >= '0' && *at <= '9')
				value = (unsigned)(*at - '0') + 52U;
			else if (*at == '+')
				value = 62U;
			else if (*at == '/')
				value = 63U;
			else
				continue;
			accumulator = (accumulator << 6) | value;
			bits += 6U;
			if (bits >= 8U) {
				bits -= 8U;
				if (decoded >= SMALL_BYTES || fixture->small[decoded] != (unsigned char)(accumulator >> bits))
					differs = 1;
				decoded++;
			}
		}
		CHECK(decoded == SMALL_BYTES && !differs);
		free(bytes);
	}
	closedir(stream);
	CHECK(seen == 1);
}

/* HOLD, UNSENT, KEEP, FORGET and the account going; the folder holds what was written. */
static void
removal_flow(
	struct world *world,
	const struct fixture *fixture,
	unsigned use,
	size_t folders)
{
	struct reply reply;
	char name[256];
	char folder[1024];
	char path[900];
	int64_t through;
	int64_t count;

	CHECK(hold(world, use) == 0);
	reply = unsent(world, &through);
	CHECK(reply_item(&reply, "sending") == 4);
	CHECK(reply_item(&reply, "draft") == 2);
	CHECK(reply_item(&reply, "flag") == 2);
	CHECK(reply_item(&reply, "moved") == 1);
	CHECK(reply_item(&reply, "removed") == 0);
	CHECK(reply_integer(&reply, "copy") == 6);
	CHECK(reply_integer(&reply, "lost") == 3);
	free(reply.json);
	count = -1;
	CHECK(keep(world, name, sizeof(name), &count) == 0);
	CHECK(count == 6);
	CHECK(strncmp(name, "Unsent secret93@example.com 20", 30U) == 0);
	CHECK(folders_count(world, "Unsent ", NULL, 0U) == folders);
	CHECK(folders_count(world, ".Unsent ", NULL, 0U) <= 1U);
	(void)snprintf(folder, sizeof(folder), "%s/Documents/Mail/%s", world->home, name);
	folder_check(folder, fixture);
	folder_draft_check(folder, fixture);
	CHECK(forget(world, through) == 0);
	account_go(world, use);
	CHECK(account_gone(world, 20000));
	folder_check(folder, fixture);
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/" ID_A, world->home);
	CHECK(access(path, F_OK) != 0);
}

/* K1, K3, K4: the counts, the folder, the account gone, and nothing sent after it comes back. */
static void
test_removal(
	unsigned use)
{
	struct world world;
	struct fixture fixture;
	char inbox[MB_KEY_ROOM];
	int round;

	keep_world(&world);
	fixture_put(&world, &fixture);
	keep_daemon(&world);
	removal_flow(&world, &fixture, use, 1U);

	/* The same account comes back: nothing of the kept mail is sent. */
	CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	server_plan("{\"rules\":[]}");
	server_reset();
	acct_write(&world, account_a);
	(void)kill(world.acct, SIGHUP);
	world_daemon(&world);
	item_prefix("F-INBOX", inbox, sizeof(inbox));
	CHECK(wait_phase(&world, ID_A, "idle", NULL, 20000));
	CHECK(wait_count(&world, ID_A, inbox, 3U, 10000));
	for (round = 0; round < 3; round++) {
		send_sync(&world, ID_A);
		sleep_ms(700);
	}
	CHECK(server_requests("POST ") == 0);
	world_end(&world);
	fixture_free(&fixture);
	printf("K1 K3 K4 done (use %u)\n", use);
}

/* K2: the drafts changed after they were counted make FORGET ask again. */
static void
test_changed(void)
{
	struct world world;
	struct reply reply;
	struct mb_draft draft;
	struct mb_draft other;
	char directory[800];
	char uuid[37];
	unsigned char small[64];
	unsigned number;
	int64_t through;

	keep_world(&world);
	bytes_fill(small, sizeof(small));
	draft_put(&world, "Kept", "one\n", small, sizeof(small), NULL, &draft);
	(void)snprintf(uuid, sizeof(uuid), "%s", draft.uuid);
	keep_daemon(&world);
	account_path(&world, "", directory, sizeof(directory));
	CHECK(hold(&world, USE_REMOVAL) == 0);

	/* Never counted. */
	CHECK(forget(&world, 1000) == EAGAIN);

	/* Counted and unchanged. */
	reply = unsent(&world, &through);
	CHECK(reply_item(&reply, "draft") == 1);
	free(reply.json);
	CHECK(forget(&world, through) == 0);
	unforget(&world);

	/* Edited, added, its file replaced, removed. */
	reply = unsent(&world, &through);
	free(reply.json);
	free(draft.subject);
	draft.subject = strdup("Kept, edited");
	CHECK(mb_draft_store(directory, &draft) == 0);
	CHECK(forget(&world, through) == EAGAIN);

	reply = unsent(&world, &through);
	free(reply.json);
	draft_put(&world, "Added", "two\n", NULL, 0U, NULL, &other);
	CHECK(forget(&world, through) == EAGAIN);

	reply = unsent(&world, &through);
	free(reply.json);
	bytes_fill(small, sizeof(small));
	draft.file_count = 0U;
	CHECK(mb_draft_new_file(&draft, "report.bin", "application/octet-stream", sizeof(small), &number) == 0);
	CHECK(mb_draft_put_file(directory, uuid, number, small, sizeof(small)) == 0);
	CHECK(mb_draft_store(directory, &draft) == 0);
	CHECK(forget(&world, through) == EAGAIN);

	reply = unsent(&world, &through);
	free(reply.json);
	CHECK(mb_draft_remove(directory, other.uuid) == 0);
	CHECK(forget(&world, through) == EAGAIN);
	mb_draft_clear(&draft);
	mb_draft_clear(&other);
	world_end(&world);

	/* An account with no drafts/ forgets. */
	keep_world(&world);
	keep_daemon(&world);
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, &through);
	free(reply.json);
	CHECK(forget(&world, through) == 0);
	world_end(&world);
	printf("K2 done\n");
}

/* The daemon's process ended by SIGKILL. */
static int
daemon_killed(
	struct world *world,
	int timeout_ms)
{
	int64_t end;
	int status;
	pid_t done;

	end = mono_ms() + timeout_ms;
	for (;;) {
		done = waitpid(world->daemon, &status, WNOHANG);
		if (done == world->daemon)
			break;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
	world->daemon = 0;
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
}

/* K5: the daemon killed while keeping leaves every original, and the next keeping saves all. */
static void
test_killed(
	const char *point,
	int age_part)
{
	struct world world;
	struct fixture fixture;
	struct reply reply;
	struct timeval times[2];
	char before[SHA256_DIGEST_STRING_LENGTH];
	char after[SHA256_DIGEST_STRING_LENGTH];
	char part[1024];
	uint32_t request;
	int finished;

	keep_world(&world);
	fixture_put(&world, &fixture);
	originals_digest(&world, before);
	(void)setenv("MAIL_KEEP_KILL", point, 1);
	keep_daemon(&world);
	(void)unsetenv("MAIL_KEEP_KILL");
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, NULL);
	free(reply.json);
	CHECK(ol_watch_send(world.watch, 0U, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", &request) == 0);
	CHECK(daemon_killed(&world, 30000));
	originals_digest(&world, after);
	CHECK(strcmp(before, after) == 0);
	finished = strcmp(point, "after_finish") == 0;
	CHECK(folders_count(&world, "Unsent ", NULL, 0U) == (finished ? 1U : 0U));
	part[0] = '\0';
	CHECK(folders_count(&world, ".Unsent ", part, sizeof(part)) == (finished ? 0U : 1U));
	if (age_part && part[0] != '\0') {
		memset(times, 0, sizeof(times));
		times[0].tv_sec = time(NULL) - 2 * 86400;
		times[1] = times[0];
		CHECK(utimes(part, times) == 0);
	}

	/* The next keeping: all of it, and the old half folder swept. */
	keep_daemon(&world);
	removal_flow(&world, &fixture, USE_REMOVAL, finished ? 2U : 1U);
	CHECK(folders_count(&world, ".Unsent ", NULL, 0U) == ((finished || age_part) ? 0U : 1U));
	world_end(&world);
	fixture_free(&fixture);
	printf("K5 %s done\n", point);
}

/* Waits until the daemon stops itself. */
static int
daemon_stopped(
	const struct world *world,
	int timeout_ms)
{
	int64_t end;
	int status;
	pid_t done;

	end = mono_ms() + timeout_ms;
	for (;;) {
		done = waitpid(world->daemon, &status, WNOHANG | WUNTRACED);
		if (done == world->daemon && WIFSTOPPED(status))
			return 1;
		if (mono_ms() >= end)
			return 0;
		sleep_ms(20);
	}
}

/* Waits for the answer to a request sent. */
static int
answer_of(
	struct world *world,
	uint32_t request)
{
	struct mj_value *root;
	uint32_t answered;
	size_t kind;
	int64_t end;
	int64_t code;
	char *answer;

	end = mono_ms() + 30000;
	while (mono_ms() < end) {
		answer = NULL;
		if (ol_watch_answer(world->watch, &kind, &answered, &answer) == 0) {
			sleep_ms(10);
			continue;
		}
		if (answered != request) {
			free(answer);
			continue;
		}
		code = 0;
		root = NULL;
		if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
			(void)ol_json_integer(root, "error", &code);
			mj_free(root);
		}
		free(answer);
		return (int)code;
	}
	return -1;
}

/* The draft keeping reads first or last: the least or the greatest uuid of drafts/. */
static void
draft_at_end(
	const struct world *world,
	int last,
	char uuid[37])
{
	const struct dirent *entry;
	DIR *stream;
	char path[900];
	size_t length;
	int order;

	uuid[0] = '\0';
	account_path(world, "/drafts", path, sizeof(path));
	stream = opendir(path);
	CHECK(stream != NULL);
	while (stream != NULL && (entry = readdir(stream)) != NULL) {
		length = strlen(entry->d_name);
		if (length != 41U || strcmp(entry->d_name + 36, ".json") != 0)
			continue;
		order = strncmp(entry->d_name, uuid, 36U);
		if (uuid[0] == '\0' || (last ? order > 0 : order < 0))
			(void)snprintf(uuid, 37U, "%.36s", entry->d_name);
	}
	if (stream != NULL)
		closedir(stream);
	CHECK(uuid[0] != '\0');
}

/*
 * K6: a draft saved while keeping, after it was read (the first) or before
 * (the last), makes keeping ask again and leaves no folder.
 */
static void
test_changed_while_kept(
	int last)
{
	struct world world;
	struct fixture fixture;
	struct reply reply;
	struct mb_draft draft;
	char directory[800];
	char uuid[37];
	uint32_t request;

	keep_world(&world);
	fixture_put(&world, &fixture);
	(void)setenv("MAIL_KEEP_STOP", "draft", 1);
	keep_daemon(&world);
	(void)unsetenv("MAIL_KEEP_STOP");
	account_path(&world, "", directory, sizeof(directory));
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, NULL);
	free(reply.json);
	CHECK(ol_watch_send(world.watch, 0U, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", &request) == 0);
	CHECK(daemon_stopped(&world, 30000));
	draft_at_end(&world, last, uuid);
	CHECK(mb_draft_read(directory, uuid, &draft) == 0);
	free(draft.subject);
	draft.subject = strdup("changed while kept");
	CHECK(mb_draft_store(directory, &draft) == 0);
	mb_draft_clear(&draft);
	CHECK(kill(world.daemon, SIGCONT) == 0);
	CHECK(answer_of(&world, request) == EAGAIN);
	CHECK(folders_count(&world, "Unsent ", NULL, 0U) == 0U);
	CHECK(folders_count(&world, ".Unsent ", NULL, 0U) == 0U);
	world_end(&world);
	fixture_free(&fixture);
	printf("K6 %s done\n", last ? "last" : "first");
}

/* K6: a draft saved between keeping and removing is never lost. */
static void
test_changed_meanwhile(void)
{
	struct world world;
	struct fixture fixture;
	struct reply reply;
	struct mb_draft late;
	char path[900];
	int64_t through;

	keep_world(&world);
	fixture_put(&world, &fixture);
	keep_daemon(&world);
	CHECK(hold(&world, USE_REMOVAL) == 0);

	/* Between KEEP and FORGET. */
	reply = unsent(&world, &through);
	free(reply.json);
	CHECK(keep(&world, NULL, 0U, NULL) == 0);
	draft_put(&world, "after keep", "late\n", NULL, 0U, NULL, &late);
	CHECK(forget(&world, through) == EAGAIN);
	mb_draft_clear(&late);

	/* After FORGET answered: the account stays, the draft with it. */
	reply = unsent(&world, &through);
	free(reply.json);
	CHECK(keep(&world, NULL, 0U, NULL) == 0);
	CHECK(forget(&world, through) == 0);
	draft_put(&world, "after forget", "later\n", NULL, 0U, NULL, &late);
	account_go(&world, USE_REMOVAL);
	CHECK(!account_gone(&world, 4000));
	account_path(&world, "/forget.json", path, sizeof(path));
	CHECK(access(path, F_OK) != 0);
	account_path(&world, "/drafts", path, sizeof(path));
	(void)snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", late.uuid);
	CHECK(access(path, F_OK) == 0);
	mb_draft_clear(&late);
	world_end(&world);
	fixture_free(&fixture);
	printf("K6 done\n");
}

/* One keeping that fails: nothing changes and the account stays. */
static void
keep_fails(
	struct world *world,
	const char *before)
{
	struct reply reply;
	char after[SHA256_DIGEST_STRING_LENGTH];
	char path[900];
	int64_t through;

	CHECK(hold(world, USE_REMOVAL) == 0);
	reply = unsent(world, &through);
	free(reply.json);
	CHECK(keep(world, NULL, 0U, NULL) > 0);
	originals_digest(world, after);
	CHECK(strcmp(before, after) == 0);
	CHECK(folders_count(world, "Unsent ", NULL, 0U) == 0U);
	CHECK(folders_count(world, ".Unsent ", NULL, 0U) == 0U);
	account_path(world, "", path, sizeof(path));
	CHECK(access(path, F_OK) == 0);
	CHECK(settings_do(world, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}") == 0);
}

/* K7: a full disk, a lost or short message file, and a damaged draft. */
static void
test_failures_kept(void)
{
	static const char *const points[] = { "bytes_write", "finish_rename" };
	static const char damaged[] = "{\"v\":1,\"subject\":";
	struct world world;
	struct fixture fixture;
	struct reply reply;
	char before[SHA256_DIGEST_STRING_LENGTH];
	char payload[900];
	char moved[920];
	char path[900];
	char name[256];
	char folder[1024];
	char found[1400];
	char *bytes;
	const struct dirent *entry;
	DIR *stream;
	struct stat status;
	size_t length;
	size_t texts;
	size_t index;
	int64_t through;

	keep_world(&world);
	fixture_put(&world, &fixture);
	originals_digest(&world, before);
	for (index = 0U; index < 2U; index++) {
		(void)setenv("MAIL_KEEP_FULL", points[index], 1);
		keep_daemon(&world);
		(void)unsetenv("MAIL_KEEP_FULL");
		keep_fails(&world, before);
		CHECK(world_stop_daemon(&world, SIGTERM) >= 0);
	}
	keep_daemon(&world);

	/* A message's file that is gone, or of another size. */
	(void)snprintf(path, sizeof(path), "/payload/%s", fixture.payload_of_normal);
	account_path(&world, path, payload, sizeof(payload));
	(void)snprintf(moved, sizeof(moved), "%s/moved-payload", world.home);
	CHECK(stat(payload, &status) == 0);
	CHECK(rename(payload, moved) == 0);
	originals_digest(&world, before);
	keep_fails(&world, before);
	CHECK(rename(moved, payload) == 0);
	CHECK(truncate(payload, status.st_size - 1) == 0);
	originals_digest(&world, before);
	keep_fails(&world, before);
	CHECK(truncate(payload, status.st_size) == 0);
	world_end(&world);
	fixture_free(&fixture);

	/* A damaged draft is kept as its text. */
	keep_world(&world);
	account_path(&world, "/drafts", path, sizeof(path));
	mkdir_p(path);
	(void)snprintf(path + strlen(path), sizeof(path) - strlen(path), "/01234567-89ab-4cde-8f01-23456789abcd.json");
	file_write(path, damaged, strlen(damaged));
	keep_daemon(&world);
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, &through);
	CHECK(reply_item(&reply, "draft") == 1);
	free(reply.json);
	CHECK(keep(&world, name, sizeof(name), NULL) == 0);
	(void)snprintf(folder, sizeof(folder), "%s/Documents/Mail/%s", world.home, name);
	texts = 0U;
	stream = opendir(folder);
	CHECK(stream != NULL);
	while (stream != NULL && (entry = readdir(stream)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(found, sizeof(found), "%s/%s", folder, entry->d_name);
		bytes = file_read(found, &length);
		if (strcmp(entry->d_name + strlen(entry->d_name) - 4U, ".txt") == 0 && bytes != NULL &&
		    length == strlen(damaged) && memcmp(bytes, damaged, length) == 0)
			texts++;
		free(bytes);
	}
	if (stream != NULL)
		closedir(stream);
	CHECK(texts == 1U);
	world_end(&world);
	printf("K7 done\n");
}

/* Whether a file of the folder ends with ending and holds these bytes. */
static size_t
folder_holds(
	const char *folder,
	const char *ending,
	const void *bytes,
	size_t length)
{
	const struct dirent *entry;
	DIR *stream;
	char path[1400];
	char *read;
	size_t read_length;
	size_t name_length;
	size_t found;

	found = 0U;
	stream = opendir(folder);
	CHECK(stream != NULL);
	while (stream != NULL && (entry = readdir(stream)) != NULL) {
		name_length = strlen(entry->d_name);
		if (entry->d_name[0] == '.' || name_length < strlen(ending) ||
		    strcmp(entry->d_name + name_length - strlen(ending), ending) != 0)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		read = file_read(path, &read_length);
		if (read != NULL && read_length == length && memcmp(read, bytes, length) == 0)
			found++;
		free(read);
	}
	if (stream != NULL)
		closedir(stream);
	return found;
}

/*
 * K7b: a damaged draft keeps the attachments it still has, and attachments
 * with no draft (a save stopped before the draft) are counted and kept.
 */
static void
test_attachments_left(void)
{
	static const char first[] = "the first file";
	static const char second[] = "the second file";
	static const char loose[] = "a file with no draft";
	struct world world;
	struct reply reply;
	struct mb_draft draft;
	char directory[800];
	char path[900];
	char name[256];
	char folder[1024];
	unsigned number;
	int64_t through;

	keep_world(&world);
	account_path(&world, "", directory, sizeof(directory));

	/* Two files, the second of which is then lost. */
	mb_draft_init(&draft);
	draft.subject = strdup("lost a file");
	CHECK(mb_uuid_new(draft.uuid) == 0);
	CHECK(mb_draft_new_file(&draft, "keep/me.txt", "text/plain", strlen(first), &number) == 0);
	CHECK(mb_draft_put_file(directory, draft.uuid, number, first, strlen(first)) == 0);
	CHECK(mb_draft_new_file(&draft, "gone.txt", "text/plain", strlen(second), &number) == 0);
	CHECK(mb_draft_put_file(directory, draft.uuid, number, second, strlen(second)) == 0);
	CHECK(mb_draft_store(directory, &draft) == 0);
	account_path(&world, "/drafts", path, sizeof(path));
	(void)snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.%u", draft.uuid, number);
	(void)snprintf(folder, sizeof(folder), "%s/lost-file", world.home);
	CHECK(rename(path, folder) == 0);
	mb_draft_clear(&draft);

	/* Bytes put, and the save stopped before the draft was written. */
	CHECK(mb_draft_put_file(directory, "89abcdef-0123-4567-89ab-cdef01234567", 1U, loose, strlen(loose)) == 0);

	keep_daemon(&world);
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, &through);
	CHECK(reply_item(&reply, "draft") == 2);
	free(reply.json);
	CHECK(keep(&world, name, sizeof(name), NULL) == 0);
	(void)snprintf(folder, sizeof(folder), "%s/Documents/Mail/%s", world.home, name);
	CHECK(folder_holds(folder, "-keep_me.txt", first, strlen(first)) == 1U);
	CHECK(folder_holds(folder, ".bin", loose, strlen(loose)) == 1U);
	CHECK(folder_holds(folder, "-gone.txt", second, strlen(second)) == 0U);
	CHECK(forget(&world, through) == 0);
	world_end(&world);
	printf("K7b done\n");
}

/* K8: with nothing to keep, no folder is made and the removal ends. */
static void
test_nothing(void)
{
	struct world world;
	struct reply reply;
	char name[256];
	int64_t through;
	int64_t count;

	keep_world(&world);
	keep_daemon(&world);
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, &through);
	CHECK(reply_item(&reply, "sending") == 0 && reply_item(&reply, "draft") == 0);
	free(reply.json);
	count = -1;
	CHECK(keep(&world, name, sizeof(name), &count) == 0);
	CHECK(name[0] == '\0' && count == 0);
	CHECK(folders_count(&world, "Unsent ", NULL, 0U) == 0U);
	CHECK(folders_count(&world, ".Unsent ", NULL, 0U) == 0U);
	CHECK(forget(&world, through) == 0);
	account_go(&world, USE_REMOVAL);
	CHECK(account_gone(&world, 20000));
	world_end(&world);
	printf("K8 done\n");
}

/* K9: killed after FORGET, before the removal: the next start removes. */
static void
test_killed_removing(void)
{
	struct world world;
	struct fixture fixture;
	struct reply reply;
	char path[900];
	int64_t through;

	keep_world(&world);
	fixture_put(&world, &fixture);
	(void)setenv("MAIL_LEAVE_KILL", "before_purge_rename", 1);
	keep_daemon(&world);
	(void)unsetenv("MAIL_LEAVE_KILL");
	CHECK(hold(&world, USE_REMOVAL) == 0);
	reply = unsent(&world, &through);
	free(reply.json);
	CHECK(keep(&world, NULL, 0U, NULL) == 0);
	CHECK(forget(&world, through) == 0);
	account_go(&world, USE_REMOVAL);
	CHECK(daemon_killed(&world, 30000));
	account_path(&world, "", path, sizeof(path));
	CHECK(access(path, F_OK) == 0);
	keep_daemon(&world);
	CHECK(account_gone(&world, 20000));
	CHECK(folders_count(&world, "Unsent ", NULL, 0U) == 1U);
	world_end(&world);
	fixture_free(&fixture);
	printf("K9 done\n");
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 8) {
		fprintf(stderr, "usage: %s SYNC ACCT HOMES PORT CTRL CA LOG\n", argv[0]);
		return 2;
	}
	binary_long = argv[1];
	acct_binary = argv[2];
	homes_dir = argv[3];
	service_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	ca_file = argv[6];
	daemon_log = argv[7];
	test_seed = 1ULL;

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_removal(USE_REMOVAL);
	test_removal(USE_MAIL);
	test_changed();
	test_killed("send", 1);
	test_killed("draft", 0);
	test_killed("before_finish", 0);
	test_killed("after_finish", 0);
	test_changed_while_kept(0);
	test_changed_while_kept(1);
	test_changed_meanwhile();
	test_failures_kept();
	test_attachments_left();
	test_nothing();
	test_killed_removing();

	if (test_failures != 0) {
		printf("mail-keep: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("mail-keep: PASS\n");
	return 0;
}
