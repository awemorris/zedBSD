/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes of an IndexedDB value and the structured clone tape they stand
 * for.
 *
 * A tape's head is the number of message ports it carries and their ids, and
 * the rest is the value's items.  A stored value carries no port, so it is the
 * items alone; a tape read back has a head of no ports.
 */

#include "bind/idb-value.h"

#include "storage/indexed-value.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int idb_value_put_item(struct wb_idb_value_writer *writer, const struct bind_tape_item *item);
static int idb_value_read_items(const unsigned char *bytes, size_t length, struct bind_tape *tape);
static int idb_value_push_item(struct bind_tape *tape, const struct wb_idb_value_item *source);

/*
 * Writes a tape's value as the bytes of a stored value.
 *
 * out is emptied first and holds nothing after a failure.  EINVAL for a tape
 * that carries a message port or holds an ImageBitmap or an OffscreenCanvas,
 * E2BIG for a value past the format's limits, or ENOMEM.
 */
int
bind_idb_value_write(
	const struct bind_tape *tape,
	struct wb_buffer *out)
{
	const struct bind_tape_item *item;
	struct wb_idb_value_writer writer;
	size_t index;
	int error;

	/* Refuses missing arguments. */
	if (tape == NULL || out == NULL)
		return EINVAL;

	/* Empties out, which holds nothing but the value this writes. */
	wb_buffer_clear(out);

	/* The head counts no port, and at least one item of a value follows it. */
	if (tape->items.count < 2U)
		return EINVAL;
	item = wb_vector_at(&tape->items, 0U);
	if (item->type != BIND_TAPE_NUMBER || item->number != 0.0)
		return EINVAL;

	/* The version, then each item of the value. */
	error = wb_idb_value_begin(&writer, out);
	for (index = 1U; error == 0 && index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		error = idb_value_put_item(&writer, item);
	}

	/* Leaves nothing of a value that could not be written. */
	if (error != 0) {
		wb_buffer_clear(out);
		return error;
	}

	/* Succeeded: out holds the value. */
	return 0;
}

/*
 * Reads a stored value's bytes back into a tape with no ports.
 *
 * tape is initialized and empty, and is left so after a failure.  The bytes of
 * a bytes item are copied into memory the tape owns.  The value's grammar is
 * not checked here (wb_idb_value_open checks it).  EINVAL for bytes that are no
 * items, ENOTSUP for a format version this does not know, E2BIG for a value
 * past the format's limits, or ENOMEM.
 */
int
bind_idb_value_read(
	const unsigned char *bytes,
	size_t length,
	struct bind_tape *tape)
{
	int error;

	/* Refuses a missing tape. */
	if (tape == NULL)
		return EINVAL;

	/* The head, then the items; a tape half read holds nothing. */
	error = idb_value_read_items(bytes, length, tape);
	if (error != 0) {
		bind_tape_release(tape);
		bind_tape_init(tape);
		return error;
	}

	/* Succeeded: the tape holds the value. */
	return 0;
}

/* Writes one item of a tape into a value. */
static int
idb_value_put_item(
	struct wb_idb_value_writer *writer,
	const struct bind_tape_item *item)
{
	struct wb_idb_item put;
	int error;

	/* The item in the value's terms, borrowing what the tape owns. */
	memset(&put, 0, sizeof(put));
	switch (item->type) {
	case BIND_TAPE_UNDEFINED:
		put.type = WB_IDB_ITEM_UNDEFINED;
		break;
	case BIND_TAPE_NULL:
		put.type = WB_IDB_ITEM_NULL;
		break;
	case BIND_TAPE_FALSE:
		put.type = WB_IDB_ITEM_FALSE;
		break;
	case BIND_TAPE_TRUE:
		put.type = WB_IDB_ITEM_TRUE;
		break;
	case BIND_TAPE_NUMBER:
		put.type = WB_IDB_ITEM_NUMBER;
		put.number = item->number;
		break;
	case BIND_TAPE_STRING:
		put.type = WB_IDB_ITEM_STRING;
		put.units = item->units;
		put.length = item->length;
		break;
	case BIND_TAPE_BYTES:
		put.type = WB_IDB_ITEM_BYTES;
		put.bytes = item->bytes;
		put.length = item->length;
		break;
	default:
		/* A picture or a canvas is not stored. */
		return EINVAL;
	}

	/* Appends it. */
	error = wb_idb_value_put(writer, &put);
	if (error != 0)
		return error;

	/* Succeeded: the item is written. */
	return 0;
}

/* Puts a head of no ports and then every item of a value's bytes into a tape. */
static int
idb_value_read_items(
	const unsigned char *bytes,
	size_t length,
	struct bind_tape *tape)
{
	struct bind_tape_item head;
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item source;
	int error;

	/* The version and size of the value. */
	error = wb_idb_value_reader_init(&reader, bytes, length);
	if (error != 0)
		return error;

	/* The head: no ports. */
	memset(&head, 0, sizeof(head));
	head.type = BIND_TAPE_NUMBER;
	head.number = 0.0;
	error = wb_vector_push(&tape->items, &head);
	if (error != 0)
		return error;

	/* Each item, to the end of the bytes. */
	for (;;) {
		error = wb_idb_value_reader_next(&reader, &source);
		if (error != 0)
			return error;

		/* Stops after the last item. */
		if (source.type == WB_IDB_ITEM_DONE)
			break;

		/* Appends the tape's own copy of it. */
		error = idb_value_push_item(tape, &source);
		if (error != 0)
			return error;
	}

	/* Succeeded: every item is in the tape. */
	return 0;
}

/* Appends to a tape its own copy of one item of a value. */
static int
idb_value_push_item(
	struct bind_tape *tape,
	const struct wb_idb_value_item *source)
{
	struct bind_tape_item item;
	size_t allocated;
	size_t index;
	int error;

	/* The item in the tape's terms. */
	memset(&item, 0, sizeof(item));
	switch (source->type) {
	case WB_IDB_ITEM_UNDEFINED:
		item.type = BIND_TAPE_UNDEFINED;
		break;
	case WB_IDB_ITEM_NULL:
		item.type = BIND_TAPE_NULL;
		break;
	case WB_IDB_ITEM_FALSE:
		item.type = BIND_TAPE_FALSE;
		break;
	case WB_IDB_ITEM_TRUE:
		item.type = BIND_TAPE_TRUE;
		break;
	case WB_IDB_ITEM_NUMBER:
		item.type = BIND_TAPE_NUMBER;
		item.number = source->number;
		break;
	case WB_IDB_ITEM_STRING:
		/* The units, with room for one even when there is none, so the pointer is one to free. */
		item.type = BIND_TAPE_STRING;
		item.length = source->length;
		allocated = source->length;
		if (allocated == 0)
			allocated = 1U;
		item.units = malloc(allocated * sizeof(*item.units));
		if (item.units == NULL)
			return ENOMEM;

		/* Takes each unit from the value's one- or two-byte form. */
		for (index = 0; index < source->length; index++)
			item.units[index] = wb_idb_value_item_unit(source, index);
		break;
	case WB_IDB_ITEM_BYTES:
		/* The bytes, with a block even for none, so a buffer can take it. */
		item.type = BIND_TAPE_BYTES;
		item.length = source->length;
		allocated = source->length;
		if (allocated == 0)
			allocated = 1U;
		item.bytes = malloc(allocated);
		if (item.bytes == NULL)
			return ENOMEM;

		/* Copies them out of the value, when there are any. */
		if (source->length != 0)
			memcpy(item.bytes, source->bytes, source->length);
		break;
	default:
		return EINVAL;
	}

	/* The tape owns the item from here. */
	error = wb_vector_push(&tape->items, &item);
	if (error != 0) {
		free(item.units);
		free(item.bytes);
		return error;
	}

	/* Succeeded: the item is in the tape. */
	return 0;
}
