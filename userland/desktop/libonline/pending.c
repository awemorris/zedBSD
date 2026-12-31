/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading an application does of its accounts (pending.h).
 *
 * Everything here only reads.  It links with LIBONLINE_CORE_SOURCES, so that
 * an application needs no TLS or network library for it.
 */

#include "userland/desktop/libonline/pending.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Room for "u/" and a UUID. */
#define PENDING_KEY_ROOM	40U

/* The most accounts a read tells, and the largest account.json it reads. */
#define PENDING_CARDS_MAX	64U
#define PENDING_ID_MAX		32U
#define PENDING_CARD_BYTES_MAX	65536

/*
 * Changes collected in order.  Each entry owns its members until it is handed
 * on to a struct ol_pending or cleared with the list.
 */
struct pending_list {
	struct ol_change *changes;
	size_t count;
	size_t room;
};

static int pending_collect(void *context, const struct ol_change *change);
static int pending_copy(struct ol_change *copy, const struct ol_change *change);
static int pending_append(struct pending_list *list, struct ol_change *change);
static int pending_read_queue(struct ol_db *db, const char *directory, struct pending_list *list);
static int pending_add_spooled(struct ol_db *db, struct pending_list *list, struct pending_list *spooled);
static int pending_resolve(struct ol_db *db, struct pending_list *list);
static void pending_list_clear(struct pending_list *list);
static int pending_name_skipped(const char *name);
static int pending_read_card(const char *kind_directory, const char *name, struct ol_card *card);
static int pending_read_text(const char *path, char **text, size_t *length);
static int pending_card_compare(const void *a, const void *b);

/*
 * Reads the changes of an account that wait.
 *
 * incoming/ is read first and the table is refreshed afterwards, so a change
 * the daemon takes in between is found in the queue; a change found in both
 * is told only from the queue, by its u/<uuid> record.
 */
int
ol_pending_read(
	struct ol_db *db,
	const char *directory,
	struct ol_pending *pending)
{
	struct pending_list spooled;
	struct pending_list list;
	uint64_t serial;
	int error;

	/* Gives the caller an empty result on every failure. */
	if (pending == NULL)
		return EINVAL;
	memset(pending, 0, sizeof(*pending));
	if (db == NULL || directory == NULL || directory[0] == '\0')
		return EINVAL;

	memset(&spooled, 0, sizeof(spooled));
	memset(&list, 0, sizeof(list));

	/* Copies what waits in incoming/, before anything moves on. */
	error = ol_incoming_each(directory, pending_collect, &spooled);
	if (error != 0 && error != ENOENT) {
		pending_list_clear(&spooled);
		return error;
	}

	/* Takes in what the daemon wrote meanwhile. */
	error = ol_db_refresh(db, NULL);
	if (error != 0) {
		pending_list_clear(&spooled);
		return error;
	}
	serial = ol_db_serial(db);

	/* Reads the queue of the same table. */
	error = pending_read_queue(db, directory, &list);
	if (error != 0) {
		pending_list_clear(&spooled);
		pending_list_clear(&list);
		return error;
	}

	/* Puts the incoming changes the daemon has not taken after those it has. */
	error = pending_add_spooled(db, &list, &spooled);
	pending_list_clear(&spooled);
	if (error != 0) {
		pending_list_clear(&list);
		return error;
	}

	/* Tells a change of a new object by the key the object has now. */
	error = pending_resolve(db, &list);
	if (error != 0) {
		pending_list_clear(&list);
		return error;
	}

	pending->changes = list.changes;
	pending->count = list.count;
	pending->serial = serial;

	/* Succeeded: the caller owns the changes. */
	return 0;
}

/*
 * Tells whether two reads show the same thing.
 */
int
ol_pending_same(
	const struct ol_pending *a,
	const struct ol_pending *b)
{
	const struct ol_change *left;
	const struct ol_change *right;
	size_t i;
	int difference;

	/* Two reads that cannot be compared are not the same. */
	if (a == NULL || b == NULL)
		return 0;
	if (a->count != b->count || a->serial != b->serial)
		return 0;

	/* Compares each change's identity and state in turn. */
	for (i = 0U; i < a->count; i++) {
		left = &a->changes[i];
		right = &b->changes[i];
		if (left->seq != right->seq || left->state != right->state)
			return 0;

		difference = strcmp(left->uuid, right->uuid);
		if (difference != 0)
			return 0;

		difference = strcmp(left->error, right->error);
		if (difference != 0)
			return 0;
	}

	/* The same changes in the same states. */
	return 1;
}

/*
 * Releases the changes of a read and leaves it empty.
 */
void
ol_pending_clear(
	struct ol_pending *pending)
{
	size_t i;

	/* A NULL read holds nothing. */
	if (pending == NULL)
		return;

	/* Releases each change, then the array. */
	for (i = 0U; i < pending->count; i++)
		ol_change_clear(&pending->changes[i]);

	free(pending->changes);
	memset(pending, 0, sizeof(*pending));
}

/*
 * Lists the accounts that have a whole directory under a kind's directory.
 *
 * A directory the daemon is still making or removing is left out, and so is
 * one whose account.json does not name it.  *cards is the caller's and is
 * released with free(); it is NULL when there are none.
 */
int
ol_cards_read(
	const char *kind_directory,
	struct ol_card **cards,
	size_t *count)
{
	DIR *directory;
	struct dirent *entry;
	struct ol_card *list;
	struct ol_card *grown;
	struct ol_card card;
	size_t used;
	size_t room;
	size_t wanted;
	int skipped;
	int error;

	/* Gives the caller no cards on every failure. */
	if (cards == NULL || count == NULL)
		return EINVAL;
	*cards = NULL;
	*count = 0U;
	if (kind_directory == NULL || kind_directory[0] == '\0')
		return EINVAL;

	/* A kind without a directory has no accounts yet. */
	directory = opendir(kind_directory);
	if (directory == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	/* Reads every account directory the daemon keeps. */
	list = NULL;
	used = 0U;
	room = 0U;
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			error = errno;
			break;
		}

		skipped = pending_name_skipped(entry->d_name);
		if (skipped != 0)
			continue;

		/* One account that cannot be read does not hide the others. */
		error = pending_read_card(kind_directory, entry->d_name, &card);
		if (error == ENOMEM)
			break;
		if (error != 0)
			continue;

		/* Keeps the card. */
		if (used == room) {
			wanted = 16U;
			if (room != 0U)
				wanted = room * 2U;

			grown = realloc(list, wanted * sizeof(*grown));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}

			list = grown;
			room = wanted;
		}
		list[used] = card;
		used++;
	}
	(void)closedir(directory);

	if (error != 0) {
		free(list);
		return error;
	}

	/* Orders them by id, so that the limit keeps the same ones every time. */
	if (used > 1U)
		qsort(list, used, sizeof(*list), pending_card_compare);
	if (used > PENDING_CARDS_MAX)
		used = PENDING_CARDS_MAX;

	*cards = list;
	*count = used;

	/* Succeeded: the caller owns the cards. */
	return 0;
}

/* Appends a copy of one incoming change; ol_incoming_each lends the original. */
static int
pending_collect(
	void *context,
	const struct ol_change *change)
{
	struct pending_list *spooled;
	struct ol_change copy;
	int error;

	spooled = context;

	/* Copies the change, which is gone once this returns. */
	error = pending_copy(&copy, change);
	if (error != 0)
		return error;

	/* Keeps the copy in the order incoming/ tells it. */
	error = pending_append(spooled, &copy);
	if (error != 0) {
		ol_change_clear(&copy);
		return error;
	}

	/* Succeeded: the list owns the copy. */
	return 0;
}

/* Copies what an application needs of a change that has not been taken. */
static int
pending_copy(
	struct ol_change *copy,
	const struct ol_change *change)
{
	char *text;
	size_t length;
	int error;

	memset(copy, 0, sizeof(*copy));

	/* The fixed fields; seq stays 0, as the daemon has given none. */
	memcpy(copy->uuid, change->uuid, sizeof(copy->uuid));
	copy->op = change->op;
	copy->payload_size = change->payload_size;
	memcpy(copy->payload_hash, change->payload_hash, sizeof(copy->payload_hash));
	memcpy(copy->after, change->after, sizeof(copy->after));
	copy->added = change->added;
	copy->state = OL_CHANGE_WAITING;

	/* The object the change is of. */
	copy->object = strdup(change->object);
	if (copy->object == NULL)
		return ENOMEM;

	/* The base the change was made from, when it has one. */
	if (change->base != NULL) {
		copy->base = strdup(change->base);
		if (copy->base == NULL) {
			ol_change_clear(copy);
			return ENOMEM;
		}
	}

	/* The name of its payload, when it has one. */
	if (change->payload != NULL) {
		copy->payload = strdup(change->payload);
		if (copy->payload == NULL) {
			ol_change_clear(copy);
			return ENOMEM;
		}
	}

	if (change->patch == NULL)
		return 0;

	/* Copies the patch tree through its text, as there is no tree copy. */
	text = NULL;
	length = 0U;
	error = ol_json_write(change->patch, &text, &length);
	if (error != 0) {
		ol_change_clear(copy);
		return error;
	}

	error = ol_json_parse(text, length, &copy->patch);
	free(text);
	if (error != 0) {
		ol_change_clear(copy);
		return error;
	}

	/* Succeeded: the copy owns everything it points to. */
	return 0;
}

/* Moves a change to the end of the list; on failure the caller keeps it. */
static int
pending_append(
	struct pending_list *list,
	struct ol_change *change)
{
	struct ol_change *grown;
	size_t room;

	/* Grows the array by doubling. */
	if (list->count == list->room) {
		room = 16U;
		if (list->room != 0U)
			room = list->room * 2U;

		grown = realloc(list->changes, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		list->changes = grown;
		list->room = room;
	}

	list->changes[list->count] = *change;
	list->count++;
	memset(change, 0, sizeof(*change));

	/* Succeeded: the list owns the change's members. */
	return 0;
}

/* Appends every change of q/, in the order of the queue. */
static int
pending_read_queue(
	struct ol_db *db,
	const char *directory,
	struct pending_list *list)
{
	struct ol_queue *queue;
	struct ol_change change;
	uint64_t after;
	int error;

	/* A queue without operations only reads: nothing on disk changes. */
	error = ol_queue_open(db, directory, 0U, NULL, NULL, &queue);
	if (error != 0)
		return error;

	/* Walks q/ by sequence number until there is no further change. */
	after = 0U;
	for (;;) {
		error = ol_queue_next(queue, NULL, after, &change);
		if (error != 0)
			break;
		after = change.seq;

		error = pending_append(list, &change);
		if (error != 0) {
			ol_change_clear(&change);
			break;
		}
	}
	ol_queue_close(queue);

	/* The end of the queue is how the walk finishes. */
	if (error != ENOENT)
		return error;

	/* Succeeded: every change of q/ is in the list. */
	return 0;
}

/* Appends the spooled changes that the table has no record of. */
static int
pending_add_spooled(
	struct ol_db *db,
	struct pending_list *list,
	struct pending_list *spooled)
{
	char key[PENDING_KEY_ROOM];
	void *value;
	size_t length;
	size_t i;
	int error;

	/* A change the daemon took, or finished, has its record under u/. */
	for (i = 0U; i < spooled->count; i++) {
		(void)snprintf(key, sizeof(key), "u/%s", spooled->changes[i].uuid);
		value = NULL;
		length = 0U;
		error = ol_db_get(db, key, &value, &length);
		if (error == 0) {
			free(value);
			continue;
		}
		if (error != ENOENT)
			return error;

		error = pending_append(list, &spooled->changes[i]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list holds each waiting change once. */
	return 0;
}

/* Replaces each temporary name whose object was made with the object's key. */
static int
pending_resolve(
	struct ol_db *db,
	struct pending_list *list)
{
	struct ol_change *change;
	char *now;
	size_t i;
	int is_new;

	for (i = 0U; i < list->count; i++) {
		change = &list->changes[i];
		is_new = ol_object_is_new(change->object);
		if (is_new == 0)
			continue;

		/* The name itself is given back when the object is not made yet. */
		now = ol_queue_resolve_object(db, change->object);
		if (now == NULL)
			return ENOMEM;
		free(change->object);
		change->object = now;
	}

	/* Succeeded: every change names its object as it is now. */
	return 0;
}

/* Releases the changes a list still owns and the array. */
static void
pending_list_clear(
	struct pending_list *list)
{
	size_t i;

	/* Entries handed on were zeroed, so clearing them does nothing. */
	for (i = 0U; i < list->count; i++)
		ol_change_clear(&list->changes[i]);

	free(list->changes);
	memset(list, 0, sizeof(*list));
}

/* Tells whether a name under a kind's directory is not an account. */
static int
pending_name_skipped(
	const char *name)
{
	size_t length;
	int different;

	/* Hidden entries, "." and "..". */
	if (name[0] == '.')
		return 1;

	/* Directories the daemon is still making or removing. */
	different = strncmp(name, "tmp-", 4U);
	if (different == 0)
		return 1;
	different = strncmp(name, "purge-", 6U);
	if (different == 0)
		return 1;
	different = strncmp(name, "gone-", 5U);
	if (different == 0)
		return 1;

	/* An account's id is at most 32 bytes. */
	length = strlen(name);
	if (length > PENDING_ID_MAX)
		return 1;

	/* The name may be an account. */
	return 0;
}

/* Reads <kind>/<name>/account.json into a card; a bad one is an error. */
static int
pending_read_card(
	const char *kind_directory,
	const char *name,
	struct ol_card *card)
{
	char path[PATH_MAX];
	struct mj_value *root;
	const char *id;
	const char *address;
	char *text;
	int64_t service;
	size_t length;
	int extra;
	int written;
	int different;
	int error;

	/* Reads the file the daemon writes for the account. */
	written = snprintf(path, sizeof(path), "%s/%s/account.json", kind_directory, name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	text = NULL;
	length = 0U;
	error = pending_read_text(path, &text, &length);
	if (error != 0)
		return error;

	/* Parses it; only an object with its own id and a service counts. */
	root = NULL;
	error = ol_json_parse(text, length, &root);
	free(text);
	if (error != 0)
		return error;

	id = ol_json_text(root, "id");
	if (id == NULL) {
		mj_free(root);
		return EINVAL;
	}

	different = strcmp(id, name);
	if (different != 0) {
		mj_free(root);
		return EINVAL;
	}

	error = ol_json_integer(root, "service", &service);
	if (error != 0 || service < 0) {
		mj_free(root);
		return EINVAL;
	}

	/* Fills the card; the address and the extra mark are optional. */
	memset(card, 0, sizeof(*card));
	(void)snprintf(card->id, sizeof(card->id), "%s", name);
	card->service = (unsigned)service;

	address = ol_json_text(root, "address");
	if (address != NULL)
		(void)snprintf(card->address, sizeof(card->address), "%s", address);

	extra = 0;
	(void)ol_json_boolean(root, "extra", &extra);
	if (extra != 0)
		card->extra = 1;

	mj_free(root);

	/* Succeeded: the card names the account. */
	return 0;
}

/* Reads a regular file of 1 to PENDING_CARD_BYTES_MAX bytes. */
static int
pending_read_text(
	const char *path,
	char **text,
	size_t *length)
{
	struct stat status;
	char *buffer;
	size_t done;
	ssize_t got;
	int descriptor;
	int result;
	int error;

	/* A FIFO in place of the file must not stall the open. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return errno;

	result = fstat(descriptor, &status);
	if (result != 0 ||
	    !S_ISREG(status.st_mode) ||
	    status.st_size <= 0 ||
	    status.st_size > PENDING_CARD_BYTES_MAX) {
		(void)close(descriptor);
		return EINVAL;
	}

	buffer = malloc((size_t)status.st_size);
	if (buffer == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Reads the whole file; a short one is left to the parser. */
	done = 0U;
	while (done < (size_t)status.st_size) {
		got = read(descriptor, buffer + done, (size_t)status.st_size - done);
		if (got == 0)
			break;
		if (got < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			(void)close(descriptor);
			free(buffer);
			return error;
		}
		done += (size_t)got;
	}
	(void)close(descriptor);

	*text = buffer;
	*length = done;

	/* Succeeded: the caller releases the text. */
	return 0;
}

/* Orders two cards by the bytes of their ids. */
static int
pending_card_compare(
	const void *a,
	const void *b)
{
	const struct ol_card *left;
	const struct ol_card *right;
	int order;

	left = a;
	right = b;
	order = strcmp(left->id, right->id);

	/* qsort takes the sign of the difference. */
	return order;
}
