/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writing and reading the log records of IndexedDB (their bytes and their
 * rules are described in indexed-log.h).  The same check of a change runs
 * when it is written and when it is read, so that nothing is written that
 * cannot be read back.
 */

#include "storage/indexed-log.h"
#include "storage/indexed-bytes.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The fixed head of a log body, and where its flags and its count lie. */
#define LOG_HEAD		48U
#define LOG_FLAGS_AT		40U
#define LOG_COUNT_AT		44U

/* The flag of the head. */
#define LOG_LAST		0x01U

/* The flags of a put. */
#define LOG_PUT_ORIGINAL	0x01U
#define LOG_PUT_OUTSIDE		0x02U
#define LOG_PUT_INJECT		0x04U
#define LOG_PUT_EXISTED		0x08U

/* The fewest bytes a change takes: its kind and the number of its store. */
#define LOG_CHANGE_MIN		2U

/* The largest next number a generator may hold: 2^53 + 1. */
#define LOG_GENERATOR_MAX	((UINT64_C(1) << 53) + 1U)

static void log_writer_fail(struct wb_idb_log_writer *writer, int error);
static int log_tree_check(uint32_t tree, uint32_t index);
static int log_change_check(const struct wb_idb_log_change *change);
static int log_change_append(struct wb_buffer *out, const struct wb_idb_log_change *change);
static int log_put_append(struct wb_buffer *out, const struct wb_idb_log_change *change);
static int log_number_read(const unsigned char *bytes, size_t length, size_t *at, uint32_t *value);
static int log_change_parse(const unsigned char *bytes, size_t length, size_t *at, struct wb_idb_log_change *change);
static int log_put_parse(const unsigned char *bytes, size_t length, size_t *at, struct wb_idb_log_change *change);

/*
 * Starts the record of a log and its fixed head.
 */
int
wb_idb_log_begin(
	struct wb_idb_log_writer *writer,
	struct wb_buffer *out,
	const struct wb_idb_log_id *id)
{
	unsigned char head[LOG_HEAD];
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* Starts an empty writer. */
	memset(writer, 0, sizeof(*writer));
	writer->out = out;

	/* Refuses a missing buffer or name, and the numbers that are never 0. */
	error = 0;
	if (out == NULL || id == NULL)
		error = EINVAL;
	else if (id->database == 0)
		error = EINVAL;
	else if (id->number == 0)
		error = EINVAL;
	if (error != 0) {
		writer->error = error;
		return error;
	}

	/* Starts the record the changes go into. */
	error = wb_idb_record_begin(out, WB_IDB_RECORD_LOG, &writer->start);
	if (error != 0) {
		writer->error = error;
		return error;
	}

	/* From here a failure takes the record back out of the buffer. */
	writer->begun = 1;

	/* Appends the head; the flags and the count are written at the end. */
	memset(head, 0, sizeof(head));
	wb_idb_put_u64(head, id->k);
	wb_idb_put_u64(head + 8, id->database);
	wb_idb_put_u64(head + 16, id->number);
	wb_idb_put_u64(head + 24, id->before);
	wb_idb_put_u64(head + 32, id->own);
	error = wb_buffer_append(out, head, sizeof(head));
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/* Succeeded: the writer takes changes. */
	return 0;
}

/*
 * Appends one change to a log record.
 */
int
wb_idb_log_put(
	struct wb_idb_log_writer *writer,
	const struct wb_idb_log_change *change)
{
	struct wb_buffer *out;
	size_t before;
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* A writer that failed answers every call with its first error. */
	if (writer->error != 0)
		return writer->error;

	/* Refuses a change after the end or before the beginning, or one out of the rules. */
	if (!writer->begun || writer->ended)
		error = EINVAL;
	else
		error = log_change_check(change);
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/* Writes the change's bytes after the others. */
	out = writer->out;
	before = out->length;
	error = log_change_append(out, change);
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/*
	 * A record the storage would not take: the change is taken back out and
	 * the writer goes on, so that the caller can end this record and put the
	 * change into the next one.
	 */
	if (out->length - writer->start > WB_STORAGE_RECORD_MAX) {
		out->length = before;
		out->data[before] = '\0';
		return EFBIG;
	}

	/* Succeeded: the change is in the record. */
	writer->count++;
	return 0;
}

/*
 * Gives how many bytes the record holds so far.
 */
size_t
wb_idb_log_length(
	const struct wb_idb_log_writer *writer)
{
	/* A writer with no record holds nothing. */
	if (writer == NULL || !writer->begun || writer->error != 0)
		return 0;

	/* Succeeded: what lies from the record's start on. */
	return writer->out->length - writer->start;
}

/*
 * Ends a log record: writes its flags and count, then closes it.
 */
int
wb_idb_log_end(
	struct wb_idb_log_writer *writer,
	int last,
	uint64_t *checksum)
{
	unsigned char *head;
	uint32_t flags;
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* A writer that failed answers every call with its first error. */
	if (writer->error != 0)
		return writer->error;

	/* A record ends once, holds a change, and its checksum is wanted by the next one. */
	error = 0;
	if (!writer->begun || writer->ended)
		error = EINVAL;
	else if (writer->count == 0)
		error = EINVAL;
	else if (checksum == NULL)
		error = EINVAL;
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/* Writes the flags and the count into the head, after the record's header. */
	flags = 0;
	if (last)
		flags |= LOG_LAST;
	head = writer->out->data + writer->start + WB_IDB_RECORD_HEADER;
	wb_idb_put_u32(head + LOG_FLAGS_AT, flags);
	wb_idb_put_u32(head + LOG_COUNT_AT, writer->count);

	/* Closes the record. */
	error = wb_idb_record_end(writer->out, writer->start);
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/* Gives the checksum the record now holds. */
	error = wb_idb_record_checksum(writer->out->data + writer->start, writer->out->length - writer->start, checksum);
	if (error != 0) {
		log_writer_fail(writer, error);
		return error;
	}

	/* Succeeded: the record in the buffer is whole. */
	writer->ended = 1;
	return 0;
}

/*
 * Opens a log record: checks its header, its head and every change.
 */
int
wb_idb_log_open(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_log *log)
{
	const unsigned char *body;
	const unsigned char *changes;
	struct wb_idb_log_change change;
	struct wb_idb_log_id id;
	size_t body_length;
	size_t changes_length;
	size_t at;
	uint64_t checksum;
	uint32_t flags;
	uint32_t count;
	uint32_t index;
	int error;

	/* Refuses a missing log, and starts it empty. */
	if (log == NULL)
		return EINVAL;
	memset(log, 0, sizeof(*log));

	/* Checks the header and finds the body. */
	error = wb_idb_record_check(bytes, length, WB_IDB_RECORD_LOG, &body, &body_length);
	if (error != 0)
		return error;
	if (body_length < LOG_HEAD)
		return EINVAL;

	/* Reads the head. */
	memset(&id, 0, sizeof(id));
	id.k = wb_idb_get_u64(body);
	id.database = wb_idb_get_u64(body + 8);
	id.number = wb_idb_get_u64(body + 16);
	id.before = wb_idb_get_u64(body + 24);
	id.own = wb_idb_get_u64(body + 32);
	flags = wb_idb_get_u32(body + LOG_FLAGS_AT);
	count = wb_idb_get_u32(body + LOG_COUNT_AT);

	/* Refuses the numbers that are never 0, an unknown flag and a record of no change. */
	if (id.database == 0 || id.number == 0)
		return EINVAL;
	if ((flags & ~LOG_LAST) != 0)
		return EINVAL;
	if (count == 0)
		return EINVAL;
	if ((flags & LOG_LAST) != 0)
		id.last = 1;

	/* The changes must fit in the bytes there are. */
	changes = body + LOG_HEAD;
	changes_length = body_length - LOG_HEAD;
	if (count > changes_length / LOG_CHANGE_MIN)
		return EINVAL;

	/* Reads every change once. */
	at = 0;
	for (index = 0;
	     index < count;
	     index++) {
		error = log_change_parse(changes, changes_length, &at, &change);
		if (error != 0)
			return error;
	}

	/* Nothing lies after the last change. */
	if (at != changes_length)
		return EINVAL;

	/* Takes the checksum of the record for the next one's value before. */
	error = wb_idb_record_checksum(bytes, length, &checksum);
	if (error != 0)
		return error;

	/* Publishes the checked record. */
	log->id = id;
	log->changes = changes;
	log->length = changes_length;
	log->count = count;
	log->checksum = checksum;

	/* Succeeded: the log is checked and ready. */
	return 0;
}

/*
 * Gives the change at a place of an open log and moves the place past it.
 */
int
wb_idb_log_next(
	const struct wb_idb_log *log,
	size_t *at,
	struct wb_idb_log_change *change,
	int *present)
{
	size_t after;
	int error;

	/* Refuses missing arguments and a place past the end. */
	if (log == NULL || at == NULL || change == NULL || present == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	*present = 0;
	if (*at > log->length)
		return EINVAL;

	/* Nothing is left at the end. */
	if (*at == log->length)
		return 0;

	/* Reads the change, leaving the place where it was when it cannot. */
	after = *at;
	error = log_change_parse(log->changes, log->length, &after, change);
	if (error != 0) {
		memset(change, 0, sizeof(*change));
		return error;
	}

	/* Succeeded: the place is past the change. */
	*at = after;
	*present = 1;
	return 0;
}

/*
 * Keeps a writer's first error, and takes its unfinished record back out of the
 * buffer; a record that was ended is whole and stays.
 */
static void
log_writer_fail(
	struct wb_idb_log_writer *writer,
	int error)
{
	/* Every later call answers with this error. */
	writer->error = error;
	if (!writer->begun || writer->ended)
		return;

	/* Cuts the buffer back to where the record started. */
	writer->out->length = writer->start;
	writer->out->data[writer->start] = '\0';
}

/* Checks a tree and its index number: an index number only, and always, in an index tree. */
static int
log_tree_check(
	uint32_t tree,
	uint32_t index)
{
	/* A tree that does not exist. */
	if (tree > WB_IDB_TREE_INDEX)
		return EINVAL;

	/* The index of an index tree is 1 or more; the other trees have none. */
	if (tree == WB_IDB_TREE_INDEX) {
		if (index == 0)
			return EINVAL;
	} else {
		if (index != 0)
			return EINVAL;
	}

	/* Succeeded: the tree is one that can hold a change. */
	return 0;
}

/* Checks one change against the rules, the same when it is written and read. */
static int
log_change_check(
	const struct wb_idb_log_change *change)
{
	struct wb_idb_leaf_item key_only;
	int error;

	/* Refuses a missing change; every change belongs to a store, whose number is 1 or more. */
	if (change == NULL)
		return EINVAL;
	if (change->store == 0)
		return EINVAL;

	/* Each kind has its own rules. */
	switch (change->kind) {
	case WB_IDB_CHANGE_PUT:
		/* The item follows the rules of its tree. */
		error = log_tree_check(change->tree, change->index);
		if (error != 0)
			return error;
		error = wb_idb_item_check(change->tree, &change->item);
		if (error != 0)
			return error;

		/* A value inside is short; one outside has a number. */
		if (change->item.outside) {
			if (change->item.value_number == 0)
				return EINVAL;
		} else {
			if (change->item.payload_length > WB_IDB_PAYLOAD_INSIDE_MAX)
				return EINVAL;
		}
		break;
	case WB_IDB_CHANGE_DELETE:
		/* Only the key of a delete counts, and it has the shape of its tree. */
		error = log_tree_check(change->tree, change->index);
		if (error != 0)
			return error;
		memset(&key_only, 0, sizeof(key_only));
		key_only.key = change->item.key;
		key_only.key_length = change->item.key_length;
		error = wb_idb_item_check(change->tree, &key_only);
		if (error != 0)
			return error;
		break;
	case WB_IDB_CHANGE_CLEAR:
		/* A clear holds its store alone. */
		break;
	case WB_IDB_CHANGE_GENERATOR:
		/* The next number of a generator lies in its range. */
		if (change->number == 0 || change->number > LOG_GENERATOR_MAX)
			return EINVAL;
		break;
	case WB_IDB_CHANGE_DROP:
		/* A value number is 1 or more. */
		if (change->number == 0)
			return EINVAL;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the change may be written and read. */
	return 0;
}

/* Appends the bytes of a checked change; a failure leaves a part that the caller takes out. */
static int
log_change_append(
	struct wb_buffer *out,
	const struct wb_idb_log_change *change)
{
	int error;

	/* Writes the kind and the store every change has. */
	error = wb_buffer_append_byte(out, (unsigned char)change->kind);
	if (error != 0)
		return error;
	error = wb_idb_varint_append(out, change->store);
	if (error != 0)
		return error;

	/* Writes what its kind adds. */
	switch (change->kind) {
	case WB_IDB_CHANGE_PUT:
		error = log_put_append(out, change);
		if (error != 0)
			return error;
		break;
	case WB_IDB_CHANGE_DELETE:
		error = wb_buffer_append_byte(out, (unsigned char)change->tree);
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, change->index);
		if (error != 0)
			return error;
		error = wb_idb_run_append(out, change->item.key, change->item.key_length);
		if (error != 0)
			return error;
		break;
	case WB_IDB_CHANGE_GENERATOR:
	case WB_IDB_CHANGE_DROP:
		error = wb_idb_varint_append(out, change->number);
		if (error != 0)
			return error;
		break;
	default:
		/* A clear holds its store alone. */
		break;
	}

	/* Succeeded: the change is at the end. */
	return 0;
}

/* Appends the tree, the flags, the keys and the value of a put. */
static int
log_put_append(
	struct wb_buffer *out,
	const struct wb_idb_log_change *change)
{
	const struct wb_idb_leaf_item *item;
	unsigned char hash[8];
	unsigned flags;
	int error;

	/* Says which parts follow. */
	item = &change->item;
	flags = 0;
	if (item->original != NULL)
		flags |= LOG_PUT_ORIGINAL;
	if (item->outside)
		flags |= LOG_PUT_OUTSIDE;
	if (item->inject)
		flags |= LOG_PUT_INJECT;
	if (change->existed)
		flags |= LOG_PUT_EXISTED;

	/* Writes the tree, the index and the flags. */
	error = wb_buffer_append_byte(out, (unsigned char)change->tree);
	if (error != 0)
		return error;
	error = wb_idb_varint_append(out, change->index);
	if (error != 0)
		return error;
	error = wb_buffer_append_byte(out, (unsigned char)flags);
	if (error != 0)
		return error;

	/* Writes the key and, when there is one, the key that keeps -0. */
	error = wb_idb_run_append(out, item->key, item->key_length);
	if (error != 0)
		return error;
	if (item->original != NULL) {
		error = wb_idb_run_append(out, item->original, item->original_length);
		if (error != 0)
			return error;
	}

	/* Writes a value inside as its own bytes. */
	if (!item->outside) {
		error = wb_idb_run_append(out, item->payload, item->payload_length);
		if (error != 0)
			return error;
		return 0;
	}

	/* Writes where a value outside lies: its number, its length and the hash of its bytes. */
	error = wb_idb_varint_append(out, item->value_number);
	if (error != 0)
		return error;
	error = wb_idb_varint_append(out, item->value_length);
	if (error != 0)
		return error;
	wb_idb_put_u64(hash, item->value_hash);
	error = wb_buffer_append(out, hash, sizeof(hash));
	if (error != 0)
		return error;

	/* Succeeded: the put is at the end. */
	return 0;
}

/* Reads a number that must fit in 32 bits, such as a store's or an index's. */
static int
log_number_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	uint32_t *value)
{
	uint64_t read;
	int error;

	/* Reads the varint and refuses what 32 bits cannot hold rather than cut it. */
	error = wb_idb_varint_read(bytes, length, at, &read);
	if (error != 0)
		return error;
	if (read > UINT32_MAX)
		return EINVAL;

	/* Succeeded: the number. */
	*value = (uint32_t)read;
	return 0;
}

/* Reads one change at *at, moving *at past it, and checks it by the rules. */
static int
log_change_parse(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	struct wb_idb_log_change *change)
{
	int error;

	/* Starts with nothing, so that what a change does not hold is zero. */
	memset(change, 0, sizeof(*change));

	/* The kind, then the store. */
	if (*at >= length)
		return EINVAL;
	change->kind = bytes[*at];
	(*at)++;
	error = log_number_read(bytes, length, at, &change->store);
	if (error != 0)
		return error;

	/* Reads what the kind adds. */
	switch (change->kind) {
	case WB_IDB_CHANGE_PUT:
		error = log_put_parse(bytes, length, at, change);
		if (error != 0)
			return error;
		break;
	case WB_IDB_CHANGE_DELETE:
		if (*at >= length)
			return EINVAL;
		change->tree = bytes[*at];
		(*at)++;
		error = log_number_read(bytes, length, at, &change->index);
		if (error != 0)
			return error;
		error = wb_idb_run_read(bytes, length, at, &change->item.key, &change->item.key_length);
		if (error != 0)
			return error;
		break;
	case WB_IDB_CHANGE_CLEAR:
		break;
	case WB_IDB_CHANGE_GENERATOR:
	case WB_IDB_CHANGE_DROP:
		error = wb_idb_varint_read(bytes, length, at, &change->number);
		if (error != 0)
			return error;
		break;
	default:
		return EINVAL;
	}

	/* The change must follow the rules. */
	error = log_change_check(change);
	if (error != 0)
		return error;

	/* Succeeded: the change is read. */
	return 0;
}

/* Reads the tree, the flags, the keys and the value of a put. */
static int
log_put_parse(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	struct wb_idb_log_change *change)
{
	struct wb_idb_leaf_item *item;
	unsigned flags;
	int error;

	/* The tree and the index. */
	if (*at >= length)
		return EINVAL;
	change->tree = bytes[*at];
	(*at)++;
	error = log_number_read(bytes, length, at, &change->index);
	if (error != 0)
		return error;

	/* The flags, none unknown. */
	if (*at >= length)
		return EINVAL;
	flags = bytes[*at];
	(*at)++;
	if ((flags & ~(LOG_PUT_ORIGINAL | LOG_PUT_OUTSIDE | LOG_PUT_INJECT | LOG_PUT_EXISTED)) != 0)
		return EINVAL;
	item = &change->item;
	if ((flags & LOG_PUT_OUTSIDE) != 0)
		item->outside = 1;
	if ((flags & LOG_PUT_INJECT) != 0)
		item->inject = 1;
	if ((flags & LOG_PUT_EXISTED) != 0)
		change->existed = 1;

	/* The key and, when there is one, the key that keeps -0. */
	error = wb_idb_run_read(bytes, length, at, &item->key, &item->key_length);
	if (error != 0)
		return error;
	if ((flags & LOG_PUT_ORIGINAL) != 0) {
		error = wb_idb_run_read(bytes, length, at, &item->original, &item->original_length);
		if (error != 0)
			return error;
	}

	/* A value inside is its own bytes. */
	if (!item->outside) {
		error = wb_idb_run_read(bytes, length, at, &item->payload, &item->payload_length);
		if (error != 0)
			return error;
		return 0;
	}

	/* A value outside is its number, its length and the hash of its bytes. */
	error = wb_idb_varint_read(bytes, length, at, &item->value_number);
	if (error != 0)
		return error;
	error = wb_idb_varint_read(bytes, length, at, &item->value_length);
	if (error != 0)
		return error;
	if (length - *at < 8U)
		return EINVAL;
	item->value_hash = wb_idb_get_u64(bytes + *at);
	*at += 8U;

	/* Succeeded: the put is read. */
	return 0;
}
