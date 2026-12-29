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

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Room for "u/" and a UUID. */
#define PENDING_KEY_ROOM	40U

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
static void pending_list_clear(struct pending_list *list);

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
