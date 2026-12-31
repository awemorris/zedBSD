/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writing and reading the header, the leaf and the value records of
 * IndexedDB (their bytes are described in indexed-disk.h).
 */

#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The first eight bytes of every record: "KLIDB\r\n" and a zero. */
#define DISK_MAGIC		"KLIDB\r\n"
#define DISK_MAGIC_BYTES	8U

/* Where the fields of the header lie. */
#define DISK_KIND_AT		8U
#define DISK_VERSION_AT		12U
#define DISK_LENGTH_AT		16U
#define DISK_CHECKSUM_AT	24U

/* The bytes of the fixed head of a leaf body, and where its item count lies. */
#define DISK_LEAF_HEAD		32U
#define DISK_LEAF_COUNT_AT	24U

/* The bytes of the fixed head of a value body. */
#define DISK_VALUE_HEAD		24U

/* The flags of an item. */
#define DISK_ITEM_ORIGINAL	0x01U
#define DISK_ITEM_OUTSIDE	0x02U
#define DISK_ITEM_INJECT	0x04U

/*
 * The fewest bytes an item takes: the flags, the shared length, the rest
 * length, one byte of key and the value length.
 */
#define DISK_ITEM_MIN		5U

/* The most bytes of a varint. */
#define DISK_VARINT_MAX		10U

/* Bytes of the encoded payload of a number key. */
#define DISK_NUMBER_BYTES	8U

/*
 * The fields of one item as they lie in a leaf: the key is the first shared
 * bytes of the key before followed by rest.
 */
struct disk_item {
	unsigned flags;
	uint64_t shared;
	const unsigned char *rest;
	size_t rest_length;
	const unsigned char *original;
	size_t original_length;
	const unsigned char *payload;
	size_t payload_length;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
};

/*
 * The payload of the number +0 and of -0 as keys encode them: the only bytes
 * by which an original key differs from the key it stands for.
 */
static const unsigned char disk_zero[DISK_NUMBER_BYTES] = { 0x80, 0, 0, 0, 0, 0, 0, 0 };
static const unsigned char disk_minus_zero[DISK_NUMBER_BYTES] = { 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static void disk_put_u32(unsigned char *out, uint32_t value);
static void disk_put_u64(unsigned char *out, uint64_t value);
static uint32_t disk_get_u32(const unsigned char *in);
static uint64_t disk_get_u64(const unsigned char *in);
static size_t disk_varint_size(uint64_t value);
static size_t disk_varint_write(unsigned char *out, uint64_t value);
static int disk_varint_read(const unsigned char *bytes, size_t length, size_t *at, uint64_t *value);
static int disk_bytes_read(const unsigned char *bytes, size_t length, size_t *at, const unsigned char **run, size_t *run_length);
static uint64_t disk_checksum(const unsigned char *record, size_t length);
static uint32_t disk_kind_version(uint32_t kind);
static int disk_in_buffer(const struct wb_buffer *buffer, const unsigned char *bytes);
static void disk_writer_fail(struct wb_idb_leaf_writer *writer, int error);
static int disk_seek(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, const unsigned char *key, size_t key_length, int *found);
static int disk_key_shape(uint32_t tree, const unsigned char *key, size_t length, int original);
static int disk_original_matches(const unsigned char *key, const unsigned char *original, size_t length);
static int disk_writer_check(const struct wb_idb_leaf_writer *writer, const struct wb_idb_leaf_item *item);
static int disk_writer_item(struct wb_idb_leaf_writer *writer, const struct wb_idb_leaf_item *item);
static int disk_item_parse(const unsigned char *items, size_t length, size_t *at, struct disk_item *item);
static int disk_key_apply(struct wb_buffer *key, size_t shared, const unsigned char *rest, size_t rest_length);
static int disk_leaf_head(struct wb_idb_leaf *leaf, const unsigned char *body, size_t length);
static int disk_leaf_walk(struct wb_idb_leaf *leaf, struct wb_buffer *key);
static int disk_leaf_item_check(const struct wb_idb_leaf *leaf, const struct wb_buffer *key, uint64_t number, const struct disk_item *item);
static int disk_restart_compare(const struct wb_idb_leaf *leaf, size_t restart, const unsigned char *key, size_t key_length, int *order);
static int disk_cursor_read(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, struct disk_item *item, size_t *after);
static uint64_t disk_value_parts(uint64_t length);

/*
 * Starts a record: the header with its length and checksum still zero.
 */
int
wb_idb_record_begin(
	struct wb_buffer *out,
	uint32_t kind,
	size_t *start)
{
	unsigned char header[WB_IDB_RECORD_HEADER];
	size_t begin;
	uint32_t version;
	int error;

	/* Refuses a missing buffer or place for the start. */
	if (out == NULL || start == NULL)
		return EINVAL;

	/* Only the kinds written here have a version. */
	version = disk_kind_version(kind);
	if (version == 0)
		return EINVAL;

	/* Fills the header; the length and the checksum are written at the end. */
	memset(header, 0, sizeof(header));
	memcpy(header, DISK_MAGIC, DISK_MAGIC_BYTES);
	disk_put_u32(header + DISK_KIND_AT, kind);
	disk_put_u32(header + DISK_VERSION_AT, version);

	/* Appends it after what the buffer holds. */
	begin = out->length;
	error = wb_buffer_append(out, header, sizeof(header));
	if (error != 0)
		return error;

	/* Succeeded: the record starts where the buffer ended. */
	*start = begin;
	return 0;
}

/*
 * Ends a record: writes the body's length and the checksum of the whole.
 */
int
wb_idb_record_end(
	struct wb_buffer *out,
	size_t start)
{
	unsigned char *record;
	size_t length;
	uint64_t checksum;

	/* Refuses a start that leaves no room for a header. */
	if (out == NULL || out->data == NULL)
		return EINVAL;
	if (start > out->length || out->length - start < WB_IDB_RECORD_HEADER)
		return EINVAL;

	/* Refuses a record the storage would not take. */
	length = out->length - start;
	if (length > WB_STORAGE_RECORD_MAX)
		return EFBIG;

	/* Writes the body's length, then the checksum over the record with its own field zero. */
	record = out->data + start;
	disk_put_u64(record + DISK_LENGTH_AT, (uint64_t)(length - WB_IDB_RECORD_HEADER));
	disk_put_u64(record + DISK_CHECKSUM_AT, 0);
	checksum = disk_checksum(record, length);
	disk_put_u64(record + DISK_CHECKSUM_AT, checksum);

	/* Succeeded: the record is whole. */
	return 0;
}

/*
 * Checks a record and gives its body: the length, then the checksum, then the
 * kind, then the version.
 */
int
wb_idb_record_check(
	const unsigned char *bytes,
	size_t length,
	uint32_t kind,
	const unsigned char **body,
	size_t *body_length)
{
	uint64_t said;
	uint64_t checksum;
	uint32_t found_kind;
	uint32_t version;
	uint32_t known;
	int compared;

	/* Refuses missing places for the answer. */
	if (body == NULL || body_length == NULL)
		return EINVAL;
	*body = NULL;
	*body_length = 0;

	/* A kind that is not read here has no version to compare with. */
	known = disk_kind_version(kind);
	if (known == 0)
		return EINVAL;

	/* A record shorter than a header or longer than the storage keeps is damaged. */
	if (bytes == NULL || length < WB_IDB_RECORD_HEADER)
		return EINVAL;
	if (length > WB_STORAGE_RECORD_MAX)
		return EINVAL;

	/* The fixed bytes every record starts with. */
	compared = memcmp(bytes, DISK_MAGIC, DISK_MAGIC_BYTES);
	if (compared != 0)
		return EINVAL;

	/* The body is exactly the rest of the record, neither cut nor followed by more. */
	said = disk_get_u64(bytes + DISK_LENGTH_AT);
	if (said != (uint64_t)(length - WB_IDB_RECORD_HEADER))
		return EINVAL;

	/* The checksum catches any changed bit. */
	checksum = disk_checksum(bytes, length);
	said = disk_get_u64(bytes + DISK_CHECKSUM_AT);
	if (said != checksum)
		return EINVAL;

	/* A record of another kind is not the one asked for. */
	found_kind = disk_get_u32(bytes + DISK_KIND_AT);
	if (found_kind != kind)
		return EINVAL;

	/* A whole record of a newer version is left to a newer engine. */
	version = disk_get_u32(bytes + DISK_VERSION_AT);
	if (version != known)
		return ENOTSUP;

	/* Succeeded: the body follows the header. */
	*body = bytes + WB_IDB_RECORD_HEADER;
	*body_length = length - WB_IDB_RECORD_HEADER;
	return 0;
}

/*
 * Gives the checksum a written or checked record holds.
 */
int
wb_idb_record_checksum(
	const unsigned char *bytes,
	size_t length,
	uint64_t *checksum)
{
	int compared;

	/* Refuses a missing place for the answer. */
	if (checksum == NULL)
		return EINVAL;
	*checksum = 0;

	/* Refuses what has no header of a record. */
	if (bytes == NULL || length < WB_IDB_RECORD_HEADER)
		return EINVAL;
	compared = memcmp(bytes, DISK_MAGIC, DISK_MAGIC_BYTES);
	if (compared != 0)
		return EINVAL;

	/* Succeeded: the field of the header. */
	*checksum = disk_get_u64(bytes + DISK_CHECKSUM_AT);
	return 0;
}

/*
 * Starts the record of a leaf and its fixed head.
 */
int
wb_idb_leaf_begin(
	struct wb_idb_leaf_writer *writer,
	struct wb_buffer *out,
	const struct wb_idb_leaf_id *id)
{
	unsigned char head[DISK_LEAF_HEAD];
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* Starts an empty writer, so that release is safe whatever follows. */
	memset(writer, 0, sizeof(*writer));
	wb_buffer_init(&writer->previous);
	writer->out = out;

	/* Refuses a tree that does not exist, or an index number on a tree that has none. */
	error = 0;
	if (out == NULL || id == NULL)
		error = EINVAL;
	else if (id->tree > WB_IDB_TREE_INDEX)
		error = EINVAL;
	else if (id->tree != WB_IDB_TREE_INDEX && id->index != 0)
		error = EINVAL;
	if (error != 0) {
		writer->error = error;
		return error;
	}

	/* The tree says how many keys each item has. */
	writer->tree = id->tree;

	/* Starts the record the leaf is written into. */
	error = wb_idb_record_begin(out, WB_IDB_RECORD_LEAF, &writer->start);
	if (error != 0) {
		writer->error = error;
		return error;
	}

	/* From here a failure takes the record back out of the buffer. */
	writer->begun = 1;

	/* Appends the head; the item count is written at the end. */
	memset(head, 0, sizeof(head));
	disk_put_u32(head, id->store);
	disk_put_u32(head + 4, id->tree);
	disk_put_u32(head + 8, id->index);
	disk_put_u64(head + 16, id->number);
	error = wb_buffer_append(out, head, sizeof(head));
	if (error != 0) {
		disk_writer_fail(writer, error);
		return error;
	}

	/* Succeeded: the writer takes items. */
	return 0;
}

/*
 * Appends one item of a leaf; its key follows the key put before.
 */
int
wb_idb_leaf_put(
	struct wb_idb_leaf_writer *writer,
	const struct wb_idb_leaf_item *item)
{
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* A writer that failed answers every call with its first error. */
	if (writer->error != 0)
		return writer->error;

	/* Refuses an item after the end, or one out of the rules. */
	if (writer->ended)
		error = EINVAL;
	else
		error = disk_writer_check(writer, item);
	if (error != 0) {
		disk_writer_fail(writer, error);
		return error;
	}

	/* Writes the item's bytes. */
	error = disk_writer_item(writer, item);
	if (error != 0) {
		disk_writer_fail(writer, error);
		return error;
	}

	/* Succeeded: the item is in the record. */
	writer->count++;
	return 0;
}

/*
 * Ends a leaf: writes how many items it holds, then ends its record.
 */
int
wb_idb_leaf_end(
	struct wb_idb_leaf_writer *writer)
{
	unsigned char *head;
	int error;

	/* Refuses a missing writer. */
	if (writer == NULL)
		return EINVAL;

	/* A writer that failed answers every call with its first error. */
	if (writer->error != 0)
		return writer->error;

	/* A leaf ends once. */
	if (writer->ended) {
		writer->error = EINVAL;
		return EINVAL;
	}

	/* Writes the item count into the head, which lies just after the record's header. */
	head = writer->out->data + writer->start + WB_IDB_RECORD_HEADER;
	disk_put_u64(head + DISK_LEAF_COUNT_AT, writer->count);

	/* Closes the record. */
	error = wb_idb_record_end(writer->out, writer->start);
	if (error != 0) {
		disk_writer_fail(writer, error);
		return error;
	}

	/* Succeeded: the record in the buffer is whole. */
	writer->ended = 1;
	return 0;
}

/*
 * Frees what a leaf writer holds; the buffer it wrote into stays.
 */
void
wb_idb_leaf_writer_release(
	struct wb_idb_leaf_writer *writer)
{
	/* A missing writer holds nothing. */
	if (writer == NULL)
		return;

	/* Frees the copy of the last key. */
	wb_buffer_release(&writer->previous);
}

/*
 * Opens a leaf record: checks its header, its head and every item.
 */
int
wb_idb_leaf_open(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_leaf *leaf)
{
	const unsigned char *body;
	size_t body_length;
	struct wb_buffer key;
	int error;

	/* Refuses a missing leaf, and starts it empty. */
	if (leaf == NULL)
		return EINVAL;
	memset(leaf, 0, sizeof(*leaf));

	/* Checks the header and finds the body. */
	error = wb_idb_record_check(bytes, length, WB_IDB_RECORD_LEAF, &body, &body_length);
	if (error != 0)
		return error;

	/* Reads the fixed head and prepares the table of the whole keys. */
	error = disk_leaf_head(leaf, body, body_length);
	if (error != 0) {
		wb_idb_leaf_close(leaf);
		return error;
	}

	/* Walks every item once, rebuilding the keys in one buffer. */
	wb_buffer_init(&key);
	error = disk_leaf_walk(leaf, &key);
	wb_buffer_release(&key);
	if (error != 0) {
		wb_idb_leaf_close(leaf);
		return error;
	}

	/* Succeeded: the leaf is checked and ready. */
	return 0;
}

/*
 * Frees what an open leaf owns.
 */
void
wb_idb_leaf_close(
	struct wb_idb_leaf *leaf)
{
	/* A missing leaf owns nothing. */
	if (leaf == NULL)
		return;

	/* Frees the table and empties the leaf. */
	free(leaf->restarts);
	memset(leaf, 0, sizeof(*leaf));
}

/*
 * Places a cursor before the first item whose key is the given key or later.
 */
int
wb_idb_leaf_seek(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	const unsigned char *key,
	size_t key_length,
	int *found)
{
	struct wb_buffer copy;
	int inside;
	int error;

	/* Refuses missing arguments. */
	if (leaf == NULL || cursor == NULL || found == NULL)
		return EINVAL;
	if (key == NULL && key_length != 0)
		return EINVAL;
	*found = 0;

	/*
	 * A key that lies in the cursor's own buffer, such as the one next gave,
	 * would change under the search as the buffer is rebuilt: seeks a copy.
	 */
	wb_buffer_init(&copy);
	inside = disk_in_buffer(&cursor->key, key);
	if (inside && key_length != 0) {
		error = wb_buffer_append(&copy, key, key_length);
		if (error != 0)
			return error;
		key = copy.data;
	}

	/* Searches the leaf, then frees the copy. */
	error = disk_seek(leaf, cursor, key, key_length, found);
	wb_buffer_release(&copy);
	if (error != 0)
		return error;

	/* Succeeded: the next item is the first one at or after the key. */
	return 0;
}

/*
 * Places a cursor before the item of the given number.
 */
int
wb_idb_leaf_at(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	uint64_t item)
{
	struct disk_item skipped;
	size_t block;
	size_t after;
	int error;

	/* Refuses missing arguments and a place past the end. */
	if (leaf == NULL || cursor == NULL)
		return EINVAL;
	if (item > leaf->count)
		return EINVAL;

	/* The end needs no key to be rebuilt. */
	if (item == leaf->count) {
		cursor->item = leaf->count;
		cursor->at = leaf->items_length;
		return 0;
	}

	/* Starts at the whole key of the item's block. */
	block = (size_t)(item / WB_IDB_LEAF_RESTART);
	cursor->item = (uint64_t)block * WB_IDB_LEAF_RESTART;
	cursor->at = leaf->restarts[block];

	/* Rebuilds the keys up to the item, which the next item builds on. */
	while (cursor->item < item) {
		/* Reads one item and moves past it. */
		error = disk_cursor_read(leaf, cursor, &skipped, &after);
		if (error != 0) {
			cursor->item = leaf->count;
			cursor->at = leaf->items_length;
			return error;
		}

		/* Moves past the item just rebuilt. */
		cursor->item++;
		cursor->at = after;
	}

	/* Succeeded: the next item is the one asked for. */
	return 0;
}

/*
 * Gives the item at a cursor and moves the cursor past it.
 */
int
wb_idb_leaf_next(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	struct wb_idb_leaf_item *item,
	int *present)
{
	struct disk_item read;
	size_t after;
	int error;

	/* Refuses missing arguments. */
	if (leaf == NULL || cursor == NULL || item == NULL || present == NULL)
		return EINVAL;
	memset(item, 0, sizeof(*item));
	*present = 0;

	/* Nothing is left at the end. */
	if (cursor->item >= leaf->count)
		return 0;

	/* Rebuilds the item's key and finds its parts. */
	error = disk_cursor_read(leaf, cursor, &read, &after);
	if (error != 0)
		return error;

	/* Hands out the key, then what belongs to it. */
	item->key = cursor->key.data;
	item->key_length = cursor->key.length;
	item->original = read.original;
	item->original_length = read.original_length;
	item->payload = read.payload;
	item->payload_length = read.payload_length;
	if ((read.flags & DISK_ITEM_OUTSIDE) != 0)
		item->outside = 1;
	if ((read.flags & DISK_ITEM_INJECT) != 0)
		item->inject = 1;
	item->value_number = read.value_number;
	item->value_length = read.value_length;
	item->value_hash = read.value_hash;

	/* Succeeded: the cursor is past the item. */
	cursor->item++;
	cursor->at = after;
	*present = 1;
	return 0;
}

/*
 * Frees the key buffer of a cursor and puts it back at the start.
 */
void
wb_idb_leaf_cursor_release(
	struct wb_idb_leaf_cursor *cursor)
{
	/* A missing cursor holds nothing. */
	if (cursor == NULL)
		return;

	/* Frees the buffer and starts over. */
	wb_buffer_release(&cursor->key);
	cursor->item = 0;
	cursor->at = 0;
}

/*
 * Appends the record of one part of a large value.
 */
int
wb_idb_value_part_write(
	struct wb_buffer *out,
	uint64_t number,
	uint32_t at,
	const unsigned char *value,
	size_t length)
{
	unsigned char head[DISK_VALUE_HEAD];
	uint64_t parts;
	size_t offset;
	size_t size;
	size_t start;
	int error;

	/* Refuses a missing buffer or value, and an empty value. */
	if (out == NULL || value == NULL || length == 0)
		return EINVAL;

	/* Refuses a part past the value's end. */
	parts = disk_value_parts((uint64_t)length);
	if (parts > UINT32_MAX || at >= parts)
		return EINVAL;

	/* Takes the bytes of this part: a full part, or what is left in the last one. */
	offset = (size_t)at * WB_IDB_VALUE_PART;
	size = length - offset;
	if (size > WB_IDB_VALUE_PART)
		size = WB_IDB_VALUE_PART;

	/* Starts the record. */
	error = wb_idb_record_begin(out, WB_IDB_RECORD_VALUE, &start);
	if (error != 0)
		return error;

	/* Appends which value and which part this is. */
	disk_put_u64(head, number);
	disk_put_u32(head + 8, at);
	disk_put_u32(head + 12, (uint32_t)parts);
	disk_put_u64(head + 16, (uint64_t)length);
	error = wb_buffer_append(out, head, sizeof(head));
	if (error != 0) {
		out->length = start;
		out->data[start] = '\0';
		return error;
	}

	/* Appends the bytes of the part. */
	error = wb_buffer_append(out, value + offset, size);
	if (error != 0) {
		out->length = start;
		out->data[start] = '\0';
		return error;
	}

	/* Ends the record. */
	error = wb_idb_record_end(out, start);
	if (error != 0) {
		out->length = start;
		out->data[start] = '\0';
		return error;
	}

	/* Succeeded: the record of the part is at the end. */
	return 0;
}

/*
 * Reads the record of one part of a large value.
 */
int
wb_idb_value_part_read(
	const unsigned char *bytes,
	size_t length,
	uint64_t number,
	uint32_t at,
	uint64_t value_length,
	const unsigned char **data,
	size_t *data_length)
{
	const unsigned char *body;
	size_t body_length;
	uint64_t parts;
	uint64_t offset;
	uint64_t size;
	uint64_t said;
	uint32_t said_at;
	uint32_t said_parts;
	int error;

	/* Refuses missing places for the answer, and a value of no bytes, which has no record. */
	if (data == NULL || data_length == NULL)
		return EINVAL;
	*data = NULL;
	*data_length = 0;
	if (value_length == 0)
		return EINVAL;

	/* Checks the header and finds the body. */
	error = wb_idb_record_check(bytes, length, WB_IDB_RECORD_VALUE, &body, &body_length);
	if (error != 0)
		return error;
	if (body_length < DISK_VALUE_HEAD)
		return EINVAL;

	/* The record must say it is that part of that value. */
	said = disk_get_u64(body);
	if (said != number)
		return EINVAL;
	said_at = disk_get_u32(body + 8);
	if (said_at != at)
		return EINVAL;
	parts = disk_value_parts(value_length);
	said_parts = disk_get_u32(body + 12);
	if (parts > UINT32_MAX || said_parts != (uint32_t)parts)
		return EINVAL;
	if (at >= said_parts)
		return EINVAL;
	said = disk_get_u64(body + 16);
	if (said != value_length)
		return EINVAL;

	/* It must hold exactly the bytes of that part. */
	offset = (uint64_t)at * WB_IDB_VALUE_PART;
	size = value_length - offset;
	if (size > WB_IDB_VALUE_PART)
		size = WB_IDB_VALUE_PART;
	if ((uint64_t)(body_length - DISK_VALUE_HEAD) != size)
		return EINVAL;

	/* Succeeded: the bytes of the part. */
	*data = body + DISK_VALUE_HEAD;
	*data_length = body_length - DISK_VALUE_HEAD;
	return 0;
}

/* Stores a 32-bit number, little-endian. */
static void
disk_put_u32(
	unsigned char *out,
	uint32_t value)
{
	unsigned index;

	/* Stores the bytes from the lowest. */
	for (index = 0;
	     index < 4;
	     index++)
		out[index] = (unsigned char)(value >> (8U * index));
}

/* Stores a 64-bit number, little-endian. */
static void
disk_put_u64(
	unsigned char *out,
	uint64_t value)
{
	unsigned index;

	/* Stores the bytes from the lowest. */
	for (index = 0;
	     index < 8;
	     index++)
		out[index] = (unsigned char)(value >> (8U * index));
}

/* Reads a little-endian 32-bit number byte by byte. */
static uint32_t
disk_get_u32(
	const unsigned char *in)
{
	uint32_t value;
	unsigned index;

	/* Builds the number from its bytes, whatever the address. */
	value = 0;
	for (index = 0;
	     index < 4;
	     index++)
		value |= (uint32_t)in[index] << (8U * index);

	/* Succeeded: the number. */
	return value;
}

/* Reads a little-endian 64-bit number byte by byte. */
static uint64_t
disk_get_u64(
	const unsigned char *in)
{
	uint64_t value;
	unsigned index;

	/* Builds the number from its bytes, whatever the address. */
	value = 0;
	for (index = 0;
	     index < 8;
	     index++)
		value |= (uint64_t)in[index] << (8U * index);

	/* Succeeded: the number. */
	return value;
}

/* Gives the bytes a number takes as a varint. */
static size_t
disk_varint_size(
	uint64_t value)
{
	size_t size;

	/* Counts one byte for every seven bits. */
	size = 1;
	while (value >= 0x80U) {
		value >>= 7;
		size++;
	}

	/* Succeeded: the length of the shortest form. */
	return size;
}

/* Writes a number as a varint, giving the bytes written; out holds DISK_VARINT_MAX. */
static size_t
disk_varint_write(
	unsigned char *out,
	uint64_t value)
{
	size_t size;

	/* Writes seven bits a byte, lowest first, marking that more follow. */
	size = 0;
	while (value >= 0x80U) {
		out[size] = (unsigned char)((value & 0x7fU) | 0x80U);
		value >>= 7;
		size++;
	}

	/* The last byte has no mark. */
	out[size] = (unsigned char)value;
	size++;

	/* Succeeded: the number of bytes. */
	return size;
}

/* Reads a varint in its shortest form at *at. */
static int
disk_varint_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	uint64_t *value)
{
	uint64_t result;
	unsigned shift;
	unsigned char byte;

	/* Gathers seven bits from each byte while the top bit is set. */
	result = 0;
	shift = 0;
	for (;;) {
		/* A number cut off by the end of the bytes is damage. */
		if (*at >= length)
			return EINVAL;

		/* Takes the next byte. */
		byte = bytes[*at];
		(*at)++;

		/* The tenth byte has room for the last bit only and nothing after it. */
		if (shift == 63U && byte > 1U)
			return EINVAL;
		/* Puts its seven bits in place; the last byte has no top bit. */
		result |= (uint64_t)(byte & 0x7fU) << shift;
		if ((byte & 0x80U) == 0)
			break;

		/* The next byte holds the seven bits above. */
		shift += 7U;
	}

	/* A last byte of zero after others is a longer form than needed. */
	if (byte == 0 && shift != 0)
		return EINVAL;

	/* Succeeded: the number read. */
	*value = result;
	return 0;
}

/* Reads a varint length and the run of that many bytes after it. */
static int
disk_bytes_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	const unsigned char **run,
	size_t *run_length)
{
	uint64_t said;
	int error;

	/* Reads the length, which must fit in the bytes that remain. */
	error = disk_varint_read(bytes, length, at, &said);
	if (error != 0)
		return error;
	if (said > (uint64_t)(length - *at))
		return EINVAL;

	/* Succeeded: the run lies here. */
	*run = bytes + *at;
	*run_length = (size_t)said;
	*at += (size_t)said;
	return 0;
}

/* Gives the checksum of a record as if its checksum field were zero. */
static uint64_t
disk_checksum(
	const unsigned char *record,
	size_t length)
{
	static const unsigned char zero[8];
	uint64_t hash;

	/* Hashes what lies before the field, the field as zeros, then what lies after. */
	hash = wb_storage_hash(record, DISK_CHECKSUM_AT);
	hash = wb_storage_hash_more(hash, zero, sizeof(zero));
	hash = wb_storage_hash_more(hash, record + WB_IDB_RECORD_HEADER, length - WB_IDB_RECORD_HEADER);

	/* Succeeded: the checksum. */
	return hash;
}

/* Gives the version of a kind of record, or 0 for a kind not read or written here. */
static uint32_t
disk_kind_version(
	uint32_t kind)
{
	/* A kind added later has its own line here. */
	switch (kind) {
	case WB_IDB_RECORD_LEAF:
		return WB_IDB_RECORD_LEAF_VERSION;
	case WB_IDB_RECORD_VALUE:
		return WB_IDB_RECORD_VALUE_VERSION;
	default:
		break;
	}

	/* Succeeded: no version. */
	return 0;
}

/* Tells whether bytes lie in the storage of a buffer, which appending may move. */
static int
disk_in_buffer(
	const struct wb_buffer *buffer,
	const unsigned char *bytes)
{
	uintptr_t start;
	uintptr_t place;

	/* An empty buffer holds nothing. */
	if (buffer->data == NULL || bytes == NULL)
		return 0;

	/* Compares addresses as numbers, which is defined for any two pointers. */
	start = (uintptr_t)buffer->data;
	place = (uintptr_t)bytes;
	if (place < start)
		return 0;
	if (place - start >= buffer->capacity)
		return 0;

	/* Succeeded: the bytes are the buffer's. */
	return 1;
}

/*
 * Keeps a writer's first error, and takes its unfinished record back out of the
 * buffer; a record that was ended is whole and stays.
 */
static void
disk_writer_fail(
	struct wb_idb_leaf_writer *writer,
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

/* Checks that the bytes are the keys an item of a tree has: one, or two in an index. */
static int
disk_key_shape(
	uint32_t tree,
	const unsigned char *key,
	size_t length,
	int original)
{
	size_t used;
	size_t more;
	int error;

	/* Measures the first key, which bounds it too. */
	error = wb_idb_key_measure(key, length, original, &used);
	if (error != 0)
		return EINVAL;

	/* A data or back item is that one key alone. */
	if (tree != WB_IDB_TREE_INDEX) {
		if (used != length)
			return EINVAL;
		return 0;
	}

	/* An index item is the index key and the primary key, and nothing after. */
	if (used >= length)
		return EINVAL;
	error = wb_idb_key_measure(key + used, length - used, original, &more);
	if (error != 0)
		return EINVAL;
	if (more != length - used)
		return EINVAL;

	/* Succeeded: the bytes are two keys. */
	return 0;
}

/*
 * Tells whether an original key is the key with -0 in place of some zeros: they
 * differ only there, and somewhere.
 */
static int
disk_original_matches(
	const unsigned char *key,
	const unsigned char *original,
	size_t length)
{
	size_t at;
	int differs;
	int compared;

	/* Walks both together; a difference can only be the eight bytes of a zero. */
	differs = 0;
	at = 0;
	while (at < length) {
		/* The bytes agree: nothing to check here. */
		if (key[at] == original[at]) {
			at++;
			continue;
		}

		/* The difference must start the payload of a number. */
		if (at == 0 || key[at - 1U] != WB_IDB_KEY_TAG_NUMBER)
			return 0;
		if (length - at < DISK_NUMBER_BYTES)
			return 0;

		/* The key holds +0 there and the original -0. */
		compared = memcmp(key + at, disk_zero, DISK_NUMBER_BYTES);
		if (compared != 0)
			return 0;
		compared = memcmp(original + at, disk_minus_zero, DISK_NUMBER_BYTES);
		if (compared != 0)
			return 0;

		/* A -0 was kept here; goes on after the number. */
		differs = 1;
		at += DISK_NUMBER_BYTES;
	}

	/* Succeeded: says whether there was a -0 to keep. */
	return differs;
}

/* Checks an item against the rules of the leaf it is put into. */
static int
disk_writer_check(
	const struct wb_idb_leaf_writer *writer,
	const struct wb_idb_leaf_item *item)
{
	int order;
	int error;
	int matches;

	/* Refuses a missing item or key. */
	if (item == NULL || item->key == NULL || item->key_length == 0)
		return EINVAL;

	/* The key must be the keys of the tree. */
	error = disk_key_shape(writer->tree, item->key, item->key_length, 0);
	if (error != 0)
		return error;

	/* Items come in the order of their keys, each one once. */
	if (writer->count != 0) {
		order = wb_idb_key_compare(item->key, item->key_length, writer->previous.data, writer->previous.length);
		if (order <= 0)
			return EINVAL;
	}

	/* An original key is the key with -0 kept, and only for a key with a -0. */
	if (item->original == NULL && item->original_length != 0)
		return EINVAL;
	if (item->original != NULL) {
		if (item->original_length != item->key_length)
			return EINVAL;
		error = disk_key_shape(writer->tree, item->original, item->original_length, 1);
		if (error != 0)
			return error;
		matches = disk_original_matches(item->key, item->original, item->key_length);
		if (matches == 0)
			return EINVAL;
	}

	/* Only a data item can have its key put into its value. */
	if (item->inject && writer->tree != WB_IDB_TREE_DATA)
		return EINVAL;

	/* An index item holds no value. */
	if (writer->tree == WB_IDB_TREE_INDEX) {
		if (item->outside || item->payload_length != 0)
			return EINVAL;
	}

	/* A value outside has some bytes; a value inside is where it says. */
	if (item->outside) {
		if (item->value_length == 0)
			return EINVAL;
	} else {
		if (item->payload == NULL && item->payload_length != 0)
			return EINVAL;
	}

	/* Succeeded: the item may be written. */
	return 0;
}

/* Writes a checked item after the last one and remembers its key. */
static int
disk_writer_item(
	struct wb_idb_leaf_writer *writer,
	const struct wb_idb_leaf_item *item)
{
	struct wb_buffer *out;
	unsigned char *at;
	size_t shared;
	size_t rest;
	size_t need;
	size_t held;
	unsigned flags;
	int error;

	/* Refuses lengths no record could hold before any is added up. */
	if (!item->outside && item->payload_length > WB_STORAGE_RECORD_MAX)
		return EFBIG;

	/* Every 16th key is whole; the others share as much of the one before as they can. */
	shared = 0;
	if (writer->count % WB_IDB_LEAF_RESTART != 0) {
		while (shared < writer->previous.length &&
		       shared < item->key_length &&
		       writer->previous.data[shared] == item->key[shared]) {
			shared++;
		}
	}

	/* Only what follows the shared beginning is written. */
	rest = item->key_length - shared;

	/* Counts the bytes of the item. */
	need = 1U + disk_varint_size(shared) + disk_varint_size(rest) + rest;
	if (item->original != NULL)
		need += disk_varint_size(item->original_length) + item->original_length;
	if (item->outside) {
		need += disk_varint_size(item->value_number) + disk_varint_size(item->value_length) + 8U;
	} else {
		need += disk_varint_size(item->payload_length) + item->payload_length;
	}

	/* Refuses an item that would take the record past what storage keeps. */
	out = writer->out;
	held = out->length - writer->start;
	if (need > WB_STORAGE_RECORD_MAX - held)
		return EFBIG;

	/* Makes room for the item and for the copy of its key. */
	error = wb_buffer_reserve(out, need);
	if (error != 0)
		return error;
	error = wb_buffer_reserve(&writer->previous, item->key_length);
	if (error != 0)
		return error;

	/* Keeps the key for the next item. */
	memcpy(writer->previous.data + shared, item->key + shared, rest);
	writer->previous.length = item->key_length;
	writer->previous.data[writer->previous.length] = '\0';

	/* Says which parts follow. */
	flags = 0;
	if (item->original != NULL)
		flags |= DISK_ITEM_ORIGINAL;
	if (item->outside)
		flags |= DISK_ITEM_OUTSIDE;
	if (item->inject)
		flags |= DISK_ITEM_INJECT;

	/* Writes the flags and the key. */
	at = out->data + out->length;
	*at = (unsigned char)flags;
	at++;
	at += disk_varint_write(at, shared);
	at += disk_varint_write(at, rest);
	memcpy(at, item->key + shared, rest);
	at += rest;

	/* Writes the key that keeps -0. */
	if (item->original != NULL) {
		at += disk_varint_write(at, item->original_length);
		memcpy(at, item->original, item->original_length);
		at += item->original_length;
	}

	/* Writes the value, or where it lies. */
	if (item->outside) {
		at += disk_varint_write(at, item->value_number);
		at += disk_varint_write(at, item->value_length);
		disk_put_u64(at, item->value_hash);
	} else {
		at += disk_varint_write(at, item->payload_length);
		if (item->payload_length != 0)
			memcpy(at, item->payload, item->payload_length);
	}

	/* Succeeded: the item is at the end of the record. */
	out->length += need;
	out->data[out->length] = '\0';
	return 0;
}

/* Reads the parts of the item at *at, checking every length. */
static int
disk_item_parse(
	const unsigned char *items,
	size_t length,
	size_t *at,
	struct disk_item *item)
{
	int error;

	/* Starts with nothing, so that the parts an item does not have are empty. */
	memset(item, 0, sizeof(*item));

	/* The flags, none unknown. */
	if (*at >= length)
		return EINVAL;
	item->flags = items[*at];
	(*at)++;
	if ((item->flags & ~(DISK_ITEM_ORIGINAL | DISK_ITEM_OUTSIDE | DISK_ITEM_INJECT)) != 0)
		return EINVAL;

	/* How much of the key before is shared, then the rest of the key. */
	error = disk_varint_read(items, length, at, &item->shared);
	if (error != 0)
		return error;
	error = disk_bytes_read(items, length, at, &item->rest, &item->rest_length);
	if (error != 0)
		return error;

	/* The key that keeps -0, when there is one. */
	if ((item->flags & DISK_ITEM_ORIGINAL) != 0) {
		error = disk_bytes_read(items, length, at, &item->original, &item->original_length);
		if (error != 0)
			return error;
	}

	/* A value inside is its own bytes. */
	if ((item->flags & DISK_ITEM_OUTSIDE) == 0) {
		error = disk_bytes_read(items, length, at, &item->payload, &item->payload_length);
		if (error != 0)
			return error;
		return 0;
	}

	/* A value outside is its number, its length and the hash of its bytes. */
	error = disk_varint_read(items, length, at, &item->value_number);
	if (error != 0)
		return error;
	error = disk_varint_read(items, length, at, &item->value_length);
	if (error != 0)
		return error;
	if (length - *at < 8U)
		return EINVAL;
	item->value_hash = disk_get_u64(items + *at);
	*at += 8U;

	/* Succeeded: the item is read. */
	return 0;
}

/* Keeps the first shared bytes of a key and puts the rest after them. */
static int
disk_key_apply(
	struct wb_buffer *key,
	size_t shared,
	const unsigned char *rest,
	size_t rest_length)
{
	int error;

	/* Cuts to the shared part first, so that the room asked for is what the key needs. */
	key->length = shared;
	error = wb_buffer_reserve(key, rest_length);
	if (error != 0)
		return error;

	/* Appends the rest. */
	if (rest_length != 0)
		memcpy(key->data + shared, rest, rest_length);
	key->length = shared + rest_length;
	key->data[key->length] = '\0';

	/* Succeeded: the buffer holds the whole key. */
	return 0;
}

/* Reads the fixed head of a leaf body and makes the table of its whole keys. */
static int
disk_leaf_head(
	struct wb_idb_leaf *leaf,
	const unsigned char *body,
	size_t length)
{
	struct wb_idb_leaf_id id;
	uint32_t zero;
	uint64_t count;
	size_t restarts;

	/* The head comes first. */
	if (length < DISK_LEAF_HEAD)
		return EINVAL;
	id.store = disk_get_u32(body);
	id.tree = disk_get_u32(body + 4);
	id.index = disk_get_u32(body + 8);
	zero = disk_get_u32(body + 12);
	id.number = disk_get_u64(body + 16);
	count = disk_get_u64(body + DISK_LEAF_COUNT_AT);

	/* A tree that does not exist, an index number without an index, and the zero that is not. */
	if (id.tree > WB_IDB_TREE_INDEX)
		return EINVAL;
	if (id.tree != WB_IDB_TREE_INDEX && id.index != 0)
		return EINVAL;
	if (zero != 0)
		return EINVAL;

	/* The items must fit in the bytes there are, so the table is not larger than the record allows. */
	if (count > (uint64_t)(length - DISK_LEAF_HEAD) / DISK_ITEM_MIN)
		return EINVAL;

	/* Publishes the head and where the items lie. */
	leaf->items = body + DISK_LEAF_HEAD;
	leaf->items_length = length - DISK_LEAF_HEAD;
	leaf->id = id;
	leaf->count = count;

	/* An empty leaf has no whole keys to point at. */
	if (count == 0)
		return 0;

	/* Makes room for the place of every block's first item. */
	restarts = (size_t)((count + WB_IDB_LEAF_RESTART - 1U) / WB_IDB_LEAF_RESTART);
	leaf->restarts = malloc(restarts * sizeof(*leaf->restarts));
	if (leaf->restarts == NULL)
		return ENOMEM;
	leaf->restart_count = restarts;

	/* Succeeded: the head is read. */
	return 0;
}

/* Walks every item of a leaf, checking it and noting where the blocks start. */
static int
disk_leaf_walk(
	struct wb_idb_leaf *leaf,
	struct wb_buffer *key)
{
	struct disk_item item;
	uint64_t number;
	size_t at;
	size_t start;
	int error;

	/* Checks each item against the one before, then takes its key. */
	at = 0;
	for (number = 0;
	     number < leaf->count;
	     number++) {
		start = at;
		error = disk_item_parse(leaf->items, leaf->items_length, &at, &item);
		if (error != 0)
			return error;

		/* The shared length, the order and the value have their rules. */
		error = disk_leaf_item_check(leaf, key, number, &item);
		if (error != 0)
			return error;

		/* Builds the key, whose first shared bytes are still in the buffer. */
		error = disk_key_apply(key, (size_t)item.shared, item.rest, item.rest_length);
		if (error != 0)
			return error;

		/* The key must be the keys of the tree. */
		error = disk_key_shape(leaf->id.tree, key->data, key->length, 0);
		if (error != 0)
			return error;

		/* An original key is the key with -0 kept. */
		if (item.original != NULL) {
			if (item.original_length != key->length)
				return EINVAL;
			error = disk_key_shape(leaf->id.tree, item.original, item.original_length, 1);
			if (error != 0)
				return error;
			error = disk_original_matches(key->data, item.original, key->length);
			if (error == 0)
				return EINVAL;
		}

		/* Notes where each block starts. */
		if (number % WB_IDB_LEAF_RESTART == 0)
			leaf->restarts[number / WB_IDB_LEAF_RESTART] = start;
	}

	/* Nothing lies after the last item. */
	if (at != leaf->items_length)
		return EINVAL;

	/* Succeeded: every item is as written. */
	return 0;
}

/* Checks an item's shared length, order, size and value against the key before. */
static int
disk_leaf_item_check(
	const struct wb_idb_leaf *leaf,
	const struct wb_buffer *key,
	uint64_t number,
	const struct disk_item *item)
{
	size_t previous;
	size_t limit;
	size_t shared;
	int order;

	/* A key has at least one byte of its own: it is never a beginning of the one before. */
	if (item->rest_length == 0)
		return EINVAL;

	/* A whole key every 16th item; otherwise no more than the key before has. */
	previous = key->length;
	if (number % WB_IDB_LEAF_RESTART == 0) {
		if (item->shared != 0)
			return EINVAL;
	} else {
		if (item->shared > (uint64_t)previous)
			return EINVAL;
	}

	/* The length is now known to fit. */
	shared = (size_t)item->shared;

	/* The longest common beginning is written, so the next bytes must differ. */
	if (number % WB_IDB_LEAF_RESTART != 0 && shared < previous) {
		if (item->rest[0] == key->data[shared])
			return EINVAL;
	}

	/* Keys ascend: with the same beginning, the rest decides. */
	if (number != 0) {
		order = wb_idb_key_compare(item->rest, item->rest_length, key->data + shared, previous - shared);
		if (order <= 0)
			return EINVAL;
	}

	/* One key has at most the limit, two keys of an index twice that. */
	limit = WB_IDB_KEY_MAX;
	if (leaf->id.tree == WB_IDB_TREE_INDEX)
		limit = 2U * (size_t)WB_IDB_KEY_MAX;
	if (item->rest_length > limit - shared)
		return EINVAL;

	/* A value outside has some bytes. */
	if ((item->flags & DISK_ITEM_OUTSIDE) != 0 && item->value_length == 0)
		return EINVAL;

	/* Only a data item can have its key put into its value. */
	if ((item->flags & DISK_ITEM_INJECT) != 0 && leaf->id.tree != WB_IDB_TREE_DATA)
		return EINVAL;

	/* An index item holds no value. */
	if (leaf->id.tree == WB_IDB_TREE_INDEX) {
		if ((item->flags & DISK_ITEM_OUTSIDE) != 0 || item->payload_length != 0)
			return EINVAL;
	}

	/* Succeeded: the item follows the rules. */
	return 0;
}

/* Searches a leaf by the whole keys of its blocks, then item by item. */
static int
disk_seek(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	const unsigned char *key,
	size_t key_length,
	int *found)
{
	struct disk_item item;
	size_t low;
	size_t high;
	size_t middle;
	size_t block;
	size_t after;
	int order;
	int error;

	/* Finds by halves the first whole key that lies after the one sought. */
	low = 0;
	high = leaf->restart_count;
	while (low < high) {
		middle = low + (high - low) / 2U;

		/* Compares the whole key of the block with the one sought. */
		error = disk_restart_compare(leaf, middle, key, key_length, &order);
		if (error != 0)
			return error;

		/* The key sought lies in this block or a later one. */
		if (order <= 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Starts at the block before it, the only one that can hold the key. */
	block = 0;
	if (low != 0)
		block = low - 1U;
	cursor->item = 0;
	cursor->at = 0;
	if (leaf->restart_count != 0) {
		cursor->item = (uint64_t)block * WB_IDB_LEAF_RESTART;
		cursor->at = leaf->restarts[block];
	}

	/* Walks forward to the first item that is not before the key. */
	while (cursor->item < leaf->count) {
		/* Rebuilds the key of the item without moving past it. */
		error = disk_cursor_read(leaf, cursor, &item, &after);
		if (error != 0) {
			cursor->item = leaf->count;
			cursor->at = leaf->items_length;
			return error;
		}

		/* Stops before the first key that is the sought one or later. */
		order = wb_idb_key_compare(cursor->key.data, cursor->key.length, key, key_length);
		if (order >= 0) {
			if (order == 0)
				*found = 1;
			break;
		}

		/* The key is before the sought one: moves past it. */
		cursor->item++;
		cursor->at = after;
	}

	/* Succeeded: the next item is the first one at or after the key. */
	return 0;
}

/* Compares the whole key at the start of a block with a key. */
static int
disk_restart_compare(
	const struct wb_idb_leaf *leaf,
	size_t restart,
	const unsigned char *key,
	size_t key_length,
	int *order)
{
	struct disk_item item;
	size_t at;
	int error;

	/* Reads the item, whose rest is all of its key. */
	at = leaf->restarts[restart];
	error = disk_item_parse(leaf->items, leaf->items_length, &at, &item);
	if (error != 0)
		return error;

	/* Succeeded: says where the block's first key lies. */
	*order = wb_idb_key_compare(item.rest, item.rest_length, key, key_length);
	return 0;
}

/*
 * Reads the item at a cursor and builds its key in the cursor's buffer, without
 * moving the cursor; *after is where the next item starts.  Reading the same
 * item again gives the same key.
 */
static int
disk_cursor_read(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	struct disk_item *item,
	size_t *after)
{
	size_t at;
	int error;

	/* Reads the parts of the item. */
	at = cursor->at;
	error = disk_item_parse(leaf->items, leaf->items_length, &at, item);
	if (error != 0)
		return error;

	/* A cursor that was not placed for this leaf may ask for more than it holds. */
	if (item->shared > (uint64_t)cursor->key.length)
		return EINVAL;

	/* Builds the key on the one before. */
	error = disk_key_apply(&cursor->key, (size_t)item->shared, item->rest, item->rest_length);
	if (error != 0)
		return error;

	/* Succeeded: the item and where the next begins. */
	*after = at;
	return 0;
}

/* Gives how many parts a value of a length is kept in. */
static uint64_t
disk_value_parts(
	uint64_t length)
{
	uint64_t parts;

	/* One part for every full run, and one for what is left. */
	parts = length / WB_IDB_VALUE_PART;
	if (length % WB_IDB_VALUE_PART != 0)
		parts++;

	/* Succeeded: the number of parts. */
	return parts;
}
