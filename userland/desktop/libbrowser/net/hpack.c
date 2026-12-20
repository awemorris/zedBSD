/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HPACK's integers, strings, static table, dynamic tables, decoder and
 * encoder (net/hpack.h).  The Huffman code is in hpack-huffman.c.
 */

#include "net/hpack.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The prefix sizes of the representations, in bits (RFC 7541 6). */
#define HPACK_PREFIX_INDEXED		7U
#define HPACK_PREFIX_INCREMENTAL	6U
#define HPACK_PREFIX_SIZE_UPDATE	5U
#define HPACK_PREFIX_LITERAL		4U
#define HPACK_PREFIX_STRING		7U

/* The patterns that start a representation, with the bits of the prefix cleared (RFC 7541 6.1 to 6.3). */
#define HPACK_PATTERN_INDEXED		0x80U
#define HPACK_PATTERN_INCREMENTAL	0x40U
#define HPACK_PATTERN_SIZE_UPDATE	0x20U
#define HPACK_PATTERN_NEVER_INDEXED	0x10U
#define HPACK_PATTERN_NOT_INDEXED	0x00U

/* The flag that makes a string's octets a Huffman code (RFC 7541 5.2). */
#define HPACK_STRING_HUFFMAN		0x80U

/* The octet of a continuation that says another follows (RFC 7541 5.1). */
#define HPACK_CONTINUES			0x80U

/*
 * One entry of a dynamic table: its name and value in one allocation of
 * name_length + value_length octets (bytes, the name first), owned by the
 * table that holds the entry (or, during an encoder's block, by the undo
 * record that holds an evicted one).
 */
struct hpack_entry {
	uint8_t *bytes;
	uint32_t name_length;
	uint32_t value_length;
};

/*
 * One entry of the static table: the name and the value, as C strings (the
 * value is empty where RFC 7541 Appendix A gives none).
 */
struct hpack_static_entry {
	const char *name;
	const char *value;
};

/*
 * One string being read from a block: its octets, and where they are
 * when the decoder made them in its scratch buffer (the buffer may move
 * while the other string of the field is read, so the place is kept as an
 * offset until both are read).  in_table is 1 when the octets are an entry of
 * the dynamic table's, which the decoder copies when it keeps them.
 */
struct hpack_view {
	const uint8_t *bytes;
	size_t length;
	size_t offset;
	int in_scratch;
	int in_table;
};

/*
 * The static table, entry 1 first.
 *
 * Values referenced: RFC 7541 Appendix A (the static table).
 */
static const struct hpack_static_entry hpack_static_table[HPACK_STATIC_ENTRIES] = {
	{ ":authority", "" },	/* 1 */
	{ ":method", "GET" },	/* 2 */
	{ ":method", "POST" },	/* 3 */
	{ ":path", "/" },	/* 4 */
	{ ":path", "/index.html" },	/* 5 */
	{ ":scheme", "http" },	/* 6 */
	{ ":scheme", "https" },	/* 7 */
	{ ":status", "200" },	/* 8 */
	{ ":status", "204" },	/* 9 */
	{ ":status", "206" },	/* 10 */
	{ ":status", "304" },	/* 11 */
	{ ":status", "400" },	/* 12 */
	{ ":status", "404" },	/* 13 */
	{ ":status", "500" },	/* 14 */
	{ "accept-charset", "" },	/* 15 */
	{ "accept-encoding", "gzip, deflate" },	/* 16 */
	{ "accept-language", "" },	/* 17 */
	{ "accept-ranges", "" },	/* 18 */
	{ "accept", "" },	/* 19 */
	{ "access-control-allow-origin", "" },	/* 20 */
	{ "age", "" },	/* 21 */
	{ "allow", "" },	/* 22 */
	{ "authorization", "" },	/* 23 */
	{ "cache-control", "" },	/* 24 */
	{ "content-disposition", "" },	/* 25 */
	{ "content-encoding", "" },	/* 26 */
	{ "content-language", "" },	/* 27 */
	{ "content-length", "" },	/* 28 */
	{ "content-location", "" },	/* 29 */
	{ "content-range", "" },	/* 30 */
	{ "content-type", "" },	/* 31 */
	{ "cookie", "" },	/* 32 */
	{ "date", "" },	/* 33 */
	{ "etag", "" },	/* 34 */
	{ "expect", "" },	/* 35 */
	{ "expires", "" },	/* 36 */
	{ "from", "" },	/* 37 */
	{ "host", "" },	/* 38 */
	{ "if-match", "" },	/* 39 */
	{ "if-modified-since", "" },	/* 40 */
	{ "if-none-match", "" },	/* 41 */
	{ "if-range", "" },	/* 42 */
	{ "if-unmodified-since", "" },	/* 43 */
	{ "last-modified", "" },	/* 44 */
	{ "link", "" },	/* 45 */
	{ "location", "" },	/* 46 */
	{ "max-forwards", "" },	/* 47 */
	{ "proxy-authenticate", "" },	/* 48 */
	{ "proxy-authorization", "" },	/* 49 */
	{ "range", "" },	/* 50 */
	{ "referer", "" },	/* 51 */
	{ "refresh", "" },	/* 52 */
	{ "retry-after", "" },	/* 53 */
	{ "server", "" },	/* 54 */
	{ "set-cookie", "" },	/* 55 */
	{ "strict-transport-security", "" },	/* 56 */
	{ "transfer-encoding", "" },	/* 57 */
	{ "user-agent", "" },	/* 58 */
	{ "vary", "" },	/* 59 */
	{ "via", "" },	/* 60 */
	{ "www-authenticate", "" },	/* 61 */
};

static size_t hpack_entry_size(const struct hpack_entry *entry);
static int hpack_table_init(struct hpack_table *table, size_t limit);
static void hpack_table_release(struct hpack_table *table);
static struct hpack_entry *hpack_table_entry(const struct hpack_table *table, size_t position);
static void hpack_table_evict(struct hpack_table *table);
static void hpack_table_shrink(struct hpack_table *table, size_t size);
static int hpack_entry_make(struct hpack_entry *entry, const uint8_t *name, size_t name_length, const uint8_t *value, size_t value_length);
static void hpack_table_push(struct hpack_table *table, const struct hpack_entry *entry);
static int hpack_table_lookup(const struct hpack_table *table, uint32_t index, struct hpack_view *name, struct hpack_view *value);
static int hpack_read_integer(const uint8_t *block, size_t size, size_t *position, unsigned prefix_bits, uint32_t *value);
static int hpack_read_string(const uint8_t *block, size_t size, size_t *position, struct wb_buffer *scratch, struct hpack_view *view);
static void hpack_view_resolve(struct hpack_view *view, const struct wb_buffer *scratch);
static int hpack_read_literal(struct hpack_decoder *decoder, const uint8_t *block, size_t size, size_t *position, unsigned prefix_bits,
    struct wb_buffer *scratch, struct hpack_view *name, struct hpack_view *value);
static int hpack_decoder_insert(struct hpack_table *table, const struct hpack_view *name, const struct hpack_view *value);
static int hpack_write_integer(struct wb_buffer *out, unsigned prefix_bits, unsigned pattern, uint32_t value);
static int hpack_write_string(const struct hpack_encoder *encoder, struct wb_buffer *out, const uint8_t *bytes, size_t length);
static uint32_t hpack_find_static(const struct hpack_field *field, int whole);
static uint32_t hpack_find_dynamic(const struct hpack_table *table, const struct hpack_field *field, int whole);
static int hpack_encoder_add(struct hpack_encoder *encoder, const struct hpack_field *field);
static void hpack_encoder_restore(struct hpack_encoder *encoder);
static int hpack_encode_field(struct hpack_encoder *encoder, const struct hpack_field *field, struct wb_buffer *out);
static void hpack_cut(struct wb_buffer *out, size_t length);

/*
 * Starts a decoder whose dynamic table may hold up to limit octets.
 */
int
hpack_decoder_init(
	struct hpack_decoder *decoder,
	size_t limit)
{
	int error;

	/* A missing decoder breaks the contract; otherwise it starts from nothing, whatever the struct held. */
	if (decoder == NULL)
		return EINVAL;
	memset(decoder, 0, sizeof(*decoder));

	/* A limit past what a decoder may hold breaks the contract too, and leaves the decoder all zero. */
	if (limit > HPACK_DECODER_LIMIT_MAX)
		return EINVAL;

	/* Allocates the ring of the table, which starts as large as it may become. */
	error = hpack_table_init(&decoder->table, limit);
	if (error != 0)
		return error;

	/* Succeeded: the decoder holds an empty table. */
	return 0;
}

/*
 * Frees what a decoder holds.
 */
void
hpack_decoder_release(
	struct hpack_decoder *decoder)
{
	/* Frees the entries and the ring, and leaves the decoder all zero. */
	hpack_table_release(&decoder->table);
	decoder->block_started = 0;
}

/*
 * Decodes one whole field block into its fields.
 */
int
hpack_decode_block(
	struct hpack_decoder *decoder,
	const uint8_t *block,
	size_t size,
	size_t list_limit,
	struct wb_buffer *scratch,
	hpack_sink sink,
	void *context)
{
	struct hpack_view name;
	struct hpack_view value;
	struct hpack_field field;
	size_t position;
	size_t list_size;
	size_t copy_limit;
	size_t copied;
	size_t field_size;
	uint32_t index;
	uint32_t new_size;
	unsigned octet;
	unsigned indexing;
	int add;
	int stopped;
	int result;
	int error;

	/* A missing decoder, buffer or sink, or octets that are not there, break the contract. */
	if (decoder == NULL || scratch == NULL || sink == NULL)
		return EINVAL;
	if (decoder->table.entries == NULL)
		return EINVAL;
	if (block == NULL && size != 0)
		return EINVAL;

	/* A new block: no field has come yet, nothing is counted, and nothing has gone wrong. */
	decoder->block_started = 0;
	position = 0;
	list_size = 0;

	/* What the block may copy out of the dynamic table (net/hpack.h), saturated rather than wrapped. */
	if (size > (SIZE_MAX - HPACK_DECODER_COPY_BASE) / HPACK_DECODER_COPY_PER_OCTET)
		copy_limit = SIZE_MAX;
	else
		copy_limit = size * HPACK_DECODER_COPY_PER_OCTET + HPACK_DECODER_COPY_BASE;
	copied = 0;
	stopped = 0;
	result = 0;

	/* Reads the representations one after another until the block ends. */
	while (position < size) {
		/* The strings of the last field are no longer needed. */
		wb_buffer_clear(scratch);
		memset(&name, 0, sizeof(name));
		memset(&value, 0, sizeof(value));
		octet = block[position];
		add = 0;

		/* The first bits say which representation this is (RFC 7541 6). */
		if ((octet & HPACK_PATTERN_INDEXED) != 0U) {
			/* An indexed field (6.1): its name and value are the table's. */
			error = hpack_read_integer(block, size, &position, HPACK_PREFIX_INDEXED, &index);
			if (error != 0)
				return error;
			error = hpack_table_lookup(&decoder->table, index, &name, &value);
			if (error != 0)
				return error;
			indexing = HPACK_INDEX;
			decoder->block_started = 1;
		} else if ((octet & 0xc0U) == HPACK_PATTERN_INCREMENTAL) {
			/* A literal that is added to the table (6.2.1). */
			error = hpack_read_literal(decoder, block, size, &position, HPACK_PREFIX_INCREMENTAL, scratch, &name, &value);
			if (error != 0)
				return error;

			/* A name taken from the dynamic table is copied into the new entry: the block may not make that work grow past its share. */
			if (name.in_table != 0) {
				if (name.length > copy_limit - copied)
					return EOVERFLOW;
				copied += name.length;
			}
			indexing = HPACK_INDEX;
			add = 1;
			decoder->block_started = 1;
		} else if ((octet & 0xe0U) == HPACK_PATTERN_SIZE_UPDATE) {
			/* A change of the table's size (6.3): it may only lead the block (4.2), and not pass the limit. */
			if (decoder->block_started != 0)
				return EPROTO;
			error = hpack_read_integer(block, size, &position, HPACK_PREFIX_SIZE_UPDATE, &new_size);
			if (error != 0)
				return error;
			if (new_size > decoder->table.limit)
				return EPROTO;

			/* The table takes the size, and gives up the oldest entries that no longer fit (4.3). */
			decoder->table.max_size = new_size;
			hpack_table_shrink(&decoder->table, new_size);
			continue;
		} else if ((octet & 0xf0U) == HPACK_PATTERN_NEVER_INDEXED) {
			/* A literal that no table may keep, and no intermediary may add to one (6.2.3). */
			error = hpack_read_literal(decoder, block, size, &position, HPACK_PREFIX_LITERAL, scratch, &name, &value);
			if (error != 0)
				return error;
			indexing = HPACK_NEVER_INDEX;
			decoder->block_started = 1;
		} else {
			/* A literal that is not added to the table (6.2.2). */
			error = hpack_read_literal(decoder, block, size, &position, HPACK_PREFIX_LITERAL, scratch, &name, &value);
			if (error != 0)
				return error;
			indexing = HPACK_NO_INDEX;
			decoder->block_started = 1;
		}

		/* The strings the decoder made may have moved while the field was read; they are in place now. */
		hpack_view_resolve(&name, scratch);
		hpack_view_resolve(&value, scratch);

		/* Counts the field against the list the caller allows (RFC 9113 6.5.2); the first field past it ends the calls to sink. */
		if (stopped == 0) {
			field_size = name.length + value.length + HPACK_ENTRY_OVERHEAD;
			if (field_size > list_limit - list_size) {
				stopped = 1;
				if (result == 0)
					result = E2BIG;
			} else {
				list_size += field_size;
			}
		}

		/* Gives the field to the sink; an error of the sink ends the calls too, and is the result when it is the first. */
		if (stopped == 0) {
			field.name = name.bytes;
			field.name_length = name.length;
			field.value = value.bytes;
			field.value_length = value.length;
			field.indexing = indexing;
			error = sink(context, &field);
			if (error != 0) {
				stopped = 1;
				if (result == 0)
					result = error;
			}
		}

		/* A literal with indexing goes into the table whether or not the sink saw it, so the table stays in step with the peer's. */
		if (add != 0) {
			error = hpack_decoder_insert(&decoder->table, &name, &value);
			if (error != 0)
				return error;
		}
	}

	/* Reports the first of the list being too large and the sink's error, or that all went well. */
	return result;
}

/*
 * Starts an encoder whose own dynamic table holds up to size octets.
 */
int
hpack_encoder_init(
	struct hpack_encoder *encoder,
	size_t size)
{
	int error;

	/* A missing encoder breaks the contract; otherwise it starts from nothing, whatever the struct held. */
	if (encoder == NULL)
		return EINVAL;
	memset(encoder, 0, sizeof(*encoder));

	/* A table larger than any HTTP/2 decoder is sure to hold breaks the contract too, and leaves the encoder all zero. */
	if (size > HPACK_ENCODER_SIZE_MAX)
		return EINVAL;

	/* Allocates the ring of the table. */
	error = hpack_table_init(&encoder->table, size);
	if (error != 0)
		return error;

	/* Allocates the room for the entries a block may evict: no more than the table can hold. */
	encoder->evicted = calloc(encoder->table.capacity, sizeof(*encoder->evicted));
	if (encoder->evicted == NULL) {
		hpack_table_release(&encoder->table);
		memset(encoder, 0, sizeof(*encoder));
		return ENOMEM;
	}

	/* The peer's decoder starts with 4096, so a table of the encoder's own that is smaller is announced at the first block. */
	encoder->own_size = size;
	encoder->peer_limit = HPACK_ENCODER_SIZE_MAX;
	encoder->update_min = size;
	encoder->update_to = size;
	encoder->update_due = 0;
	if (size < HPACK_ENCODER_SIZE_MAX)
		encoder->update_due = 1;
	encoder->huffman = HPACK_HUFFMAN_AUTO;

	/* Succeeded: the encoder holds an empty table. */
	return 0;
}

/*
 * Frees what an encoder holds.
 */
void
hpack_encoder_release(
	struct hpack_encoder *encoder)
{
	size_t index;

	/* Frees the entries a pending block evicted, which are not in the table. */
	if (encoder->evicted != NULL) {
		for (index = 0; index < encoder->evicted_count; index++)
			free(encoder->evicted[index].bytes);
	}

	/* Frees the table, the room of the undo record, and leaves the encoder all zero. */
	hpack_table_release(&encoder->table);
	free(encoder->evicted);
	memset(encoder, 0, sizeof(*encoder));
}

/*
 * Takes the peer decoder's table size limit.
 */
void
hpack_encoder_set_peer_limit(
	struct hpack_encoder *encoder,
	size_t limit)
{
	size_t new_size;

	/* The table is no larger than the encoder's own, nor than the peer allows. */
	encoder->peer_limit = limit;
	new_size = encoder->own_size;
	if (limit < new_size)
		new_size = limit;

	/* The same size as now changes nothing, and nothing needs announcing. */
	if (new_size == encoder->table.max_size)
		return;

	/* Takes the size, and gives up the oldest entries that no longer fit (RFC 7541 4.3). */
	encoder->table.max_size = new_size;
	hpack_table_shrink(&encoder->table, new_size);

	/*
	 * Notes what the next block must announce (RFC 7541 4.2): the first
	 * change starts it; a later one lowers the smallest size when it goes
	 * below it, and always sets the size now.
	 */
	if (encoder->update_due == 0) {
		encoder->update_due = 1;
		encoder->update_min = new_size;
		encoder->update_to = new_size;
	} else {
		if (new_size < encoder->update_min)
			encoder->update_min = new_size;
		encoder->update_to = new_size;
	}
}

/*
 * Sets how the encoder codes its string literals.
 */
void
hpack_encoder_set_huffman(
	struct hpack_encoder *encoder,
	int mode)
{
	/* A mode that is not one of the three is the default. */
	if (mode != HPACK_HUFFMAN_NEVER && mode != HPACK_HUFFMAN_ALWAYS)
		mode = HPACK_HUFFMAN_AUTO;
	encoder->huffman = mode;
}

/*
 * Appends one field block's representations.
 */
int
hpack_encode_block(
	struct hpack_encoder *encoder,
	const struct hpack_field *fields,
	size_t count,
	struct wb_buffer *out)
{
	size_t start;
	size_t index;
	int error;

	/* A missing encoder or buffer, fields that are not there, or a block already pending, break the contract. */
	if (encoder == NULL || out == NULL)
		return EINVAL;
	if (encoder->table.entries == NULL || encoder->pending != 0)
		return EINVAL;
	if (fields == NULL && count != 0)
		return EINVAL;

	/* Every name and value must be octets that are there, and short enough to be a string of HPACK. */
	for (index = 0; index < count; index++) {
		if (fields[index].name_length > HPACK_INTEGER_LIMIT || fields[index].value_length > HPACK_INTEGER_LIMIT)
			return EINVAL;
		if (fields[index].name == NULL && fields[index].name_length != 0)
			return EINVAL;
		if (fields[index].value == NULL && fields[index].value_length != 0)
			return EINVAL;
	}

	/* From here the block changes the table, so the encoder is pending until the caller commits or rolls back. */
	start = out->length;
	encoder->pending = 1;
	encoder->added = 0;
	encoder->evicted_count = 0;

	/* Announces the change of the table's size first: the smallest size and then the size now, or the size now alone (RFC 7541 4.2). */
	if (encoder->update_due != 0) {
		if (encoder->update_min < encoder->update_to) {
			error = hpack_write_integer(out, HPACK_PREFIX_SIZE_UPDATE, HPACK_PATTERN_SIZE_UPDATE, (uint32_t)encoder->update_min);
			if (error != 0)
				goto failed;
		}
		error = hpack_write_integer(out, HPACK_PREFIX_SIZE_UPDATE, HPACK_PATTERN_SIZE_UPDATE, (uint32_t)encoder->update_to);
		if (error != 0)
			goto failed;
	}

	/* Writes the fields one after another; each changes the table before the next is looked up. */
	for (index = 0; index < count; index++) {
		error = hpack_encode_field(encoder, &fields[index], out);
		if (error != 0)
			goto failed;
	}

	/* Succeeded: the block is appended, and the encoder waits for the caller to commit or roll it back. */
	return 0;

failed:
	/* Undoes the table's changes and cuts the octets back, as if the block was never begun. */
	hpack_encoder_restore(encoder);
	hpack_cut(out, start);
	return error;
}

/*
 * Makes the pending block final.
 */
void
hpack_encoder_commit(
	struct hpack_encoder *encoder)
{
	size_t index;

	/* A block that is not pending has nothing to make final. */
	if (encoder->pending == 0)
		return;

	/* The entries the block evicted are gone for good. */
	for (index = 0; index < encoder->evicted_count; index++)
		free(encoder->evicted[index].bytes);
	encoder->evicted_count = 0;
	encoder->added = 0;

	/* The peer has been told the size, so nothing is due until it changes again. */
	encoder->update_due = 0;
	encoder->update_min = encoder->table.max_size;
	encoder->update_to = encoder->table.max_size;
	encoder->pending = 0;
}

/*
 * Undoes the pending block.
 */
void
hpack_encoder_rollback(
	struct hpack_encoder *encoder)
{
	/* A block that is not pending has nothing to undo. */
	if (encoder->pending == 0)
		return;

	/* Puts the table back as it was when the block began; the size updates stay due. */
	hpack_encoder_restore(encoder);
}

/*
 * Sets the length of a buffer back to what it was, keeping it NUL-ended.
 */
static void
hpack_cut(
	struct wb_buffer *out,
	size_t length)
{
	/* A buffer that never held anything has nothing to cut. */
	if (out->data == NULL)
		return;

	/* The octets after length go, and the terminator comes back. */
	out->length = length;
	out->data[length] = '\0';
}

/*
 * Counts what an entry adds to the size of its table (RFC 7541 4.1).
 */
static size_t
hpack_entry_size(
	const struct hpack_entry *entry)
{
	/* The octets of the name and the value, and the overhead. */
	return (size_t)entry->name_length + (size_t)entry->value_length + HPACK_ENTRY_OVERHEAD;
}

/*
 * Starts an empty dynamic table of the given limit.
 */
static int
hpack_table_init(
	struct hpack_table *table,
	size_t limit)
{
	/* An empty table that may grow as far as its limit. */
	memset(table, 0, sizeof(*table));
	table->limit = limit;
	table->max_size = limit;

	/* The ring has a slot for every entry the limit can hold, and one more. */
	table->capacity = limit / HPACK_ENTRY_OVERHEAD + 1U;
	table->entries = calloc(table->capacity, sizeof(*table->entries));
	if (table->entries == NULL) {
		memset(table, 0, sizeof(*table));
		return ENOMEM;
	}

	/* Succeeded: the table is ready. */
	return 0;
}

/*
 * Frees the entries and the ring of a dynamic table.
 */
static void
hpack_table_release(
	struct hpack_table *table)
{
	size_t position;

	/* Frees every entry's octets; a table never started has no ring. */
	if (table->entries != NULL) {
		for (position = 0; position < table->count; position++)
			free(hpack_table_entry(table, position)->bytes);
	}

	/* Frees the ring, and leaves the table all zero. */
	free(table->entries);
	memset(table, 0, sizeof(*table));
}

/*
 * Finds the entry at a position of the table, the newest being 0.
 */
static struct hpack_entry *
hpack_table_entry(
	const struct hpack_table *table,
	size_t position)
{
	/* The ring's slots follow the newest entry's, wrapping round. */
	return &table->entries[(table->first + position) % table->capacity];
}

/*
 * Removes the oldest entry of a table and frees it.
 */
static void
hpack_table_evict(
	struct hpack_table *table)
{
	struct hpack_entry *entry;

	/* The oldest entry is the last of the count. */
	entry = hpack_table_entry(table, table->count - 1U);
	table->size -= hpack_entry_size(entry);
	table->count--;
	free(entry->bytes);
	memset(entry, 0, sizeof(*entry));
}

/*
 * Evicts the oldest entries until the table's entries take no more than a size.
 */
static void
hpack_table_shrink(
	struct hpack_table *table,
	size_t size)
{
	/* Takes entries from the oldest end, one at a time (RFC 7541 4.3). */
	while (table->size > size && table->count > 0U)
		hpack_table_evict(table);
}

/*
 * Makes an entry from a name and a value, copying their octets.
 */
static int
hpack_entry_make(
	struct hpack_entry *entry,
	const uint8_t *name,
	size_t name_length,
	const uint8_t *value,
	size_t value_length)
{
	size_t total;
	uint8_t *bytes;

	/* One allocation holds both; it is never empty, so that a NULL result means no memory. */
	total = name_length + value_length;
	bytes = malloc(total != 0U ? total : 1U);
	if (bytes == NULL)
		return ENOMEM;

	/* The name first, then the value. */
	if (name_length != 0U)
		memcpy(bytes, name, name_length);
	if (value_length != 0U)
		memcpy(bytes + name_length, value, value_length);

	/* The entry owns the octets. */
	entry->bytes = bytes;
	entry->name_length = (uint32_t)name_length;
	entry->value_length = (uint32_t)value_length;

	/* Succeeded: the entry is made. */
	return 0;
}

/*
 * Puts an entry in front of a table as its newest; the table has room for it.
 */
static void
hpack_table_push(
	struct hpack_table *table,
	const struct hpack_entry *entry)
{
	/* The newest entry's slot is the one before the last newest, wrapping round. */
	table->first = (table->first + table->capacity - 1U) % table->capacity;
	table->entries[table->first] = *entry;
	table->count++;
	table->size += hpack_entry_size(entry);
}

/*
 * Finds an entry of the static or the dynamic table by its index (RFC 7541 2.3.3).
 */
static int
hpack_table_lookup(
	const struct hpack_table *table,
	uint32_t index,
	struct hpack_view *name,
	struct hpack_view *value)
{
	const struct hpack_entry *entry;
	size_t dynamic;

	/* Index 0 is not an entry (RFC 7541 6.1). */
	if (index == 0U)
		return EPROTO;

	/* The static table comes first. */
	if (index <= HPACK_STATIC_ENTRIES) {
		name->bytes = (const uint8_t *)hpack_static_table[index - 1U].name;
		name->length = strlen(hpack_static_table[index - 1U].name);
		value->bytes = (const uint8_t *)hpack_static_table[index - 1U].value;
		value->length = strlen(hpack_static_table[index - 1U].value);
		name->in_table = 0;
		value->in_table = 0;
		return 0;
	}

	/* The dynamic table follows, its newest entry first; an index past it names nothing. */
	dynamic = (size_t)index - HPACK_STATIC_ENTRIES;
	if (dynamic > table->count)
		return EPROTO;
	entry = hpack_table_entry(table, dynamic - 1U);
	name->bytes = entry->bytes;
	name->length = entry->name_length;
	value->bytes = entry->bytes + entry->name_length;
	value->length = entry->value_length;
	name->in_table = 1;
	value->in_table = 1;

	/* Succeeded: the views are of the table's own octets. */
	return 0;
}

/*
 * Reads an integer of a prefix of the given bits at a position of a block (RFC 7541 5.1).
 */
static int
hpack_read_integer(
	const uint8_t *block,
	size_t size,
	size_t *position,
	unsigned prefix_bits,
	uint32_t *value)
{
	uint64_t total;
	unsigned mask;
	unsigned shift;
	unsigned continuation;
	unsigned octet;

	/* The first octet holds the prefix; the integer may end there. */
	if (*position >= size)
		return EPROTO;
	mask = (1U << prefix_bits) - 1U;
	total = block[*position] & mask;
	(*position)++;
	if (total < mask) {
		*value = (uint32_t)total;
		return 0;
	}

	/* Otherwise each octet adds seven bits, the least significant first, until one says it is the last. */
	shift = 0;
	continuation = 0;
	for (;;) {
		/* A block that ends here, or a fifth octet, is no integer this decoder takes. */
		if (*position >= size)
			return EPROTO;
		if (continuation >= HPACK_INTEGER_BYTES)
			return EPROTO;
		octet = block[*position];
		(*position)++;
		continuation++;

		/* Adds the seven bits, and refuses a value past the limit before it can grow further. */
		total += (uint64_t)(octet & 0x7fU) << shift;
		if (total > HPACK_INTEGER_LIMIT)
			return EPROTO;

		/* The last octet ends the integer. */
		if ((octet & HPACK_CONTINUES) == 0U)
			break;
		shift += 7U;
	}

	/* Succeeded: the integer is read. */
	*value = (uint32_t)total;
	return 0;
}

/*
 * Reads a string at a position of a block, decoding the Huffman code into the scratch buffer when it has one (RFC 7541 5.2).
 */
static int
hpack_read_string(
	const uint8_t *block,
	size_t size,
	size_t *position,
	struct wb_buffer *scratch,
	struct hpack_view *view)
{
	const uint8_t *octets;
	uint32_t length;
	int huffman;
	int error;

	/* The first octet says whether the octets are a Huffman code; the length follows in its prefix. */
	if (*position >= size)
		return EPROTO;
	huffman = (block[*position] & HPACK_STRING_HUFFMAN) != 0U;
	error = hpack_read_integer(block, size, position, HPACK_PREFIX_STRING, &length);
	if (error != 0)
		return error;

	/* The octets must all be in the block. */
	if (length > size - *position)
		return EPROTO;
	octets = block + *position;
	*position += length;

	/* Raw octets, and an empty string with any flag, are the block's own. */
	if (huffman == 0 || length == 0U) {
		view->bytes = octets;
		view->length = length;
		view->in_scratch = 0;
		view->in_table = 0;
		return 0;
	}

	/* A Huffman code is decoded at the end of the scratch buffer, where its place is noted. */
	view->offset = scratch->length;
	error = hpack_huffman_decode(octets, length, scratch);
	if (error != 0)
		return error;
	view->length = scratch->length - view->offset;
	view->in_scratch = 1;
	view->in_table = 0;

	/* Succeeded: the string is read. */
	return 0;
}

/*
 * Points a string the decoder made at its place in the scratch buffer, now it will not move.
 */
static void
hpack_view_resolve(
	struct hpack_view *view,
	const struct wb_buffer *scratch)
{
	/* Only a string made in the scratch buffer needs it. */
	if (view->in_scratch != 0)
		view->bytes = scratch->data + view->offset;
}

/*
 * Reads a literal representation's name and value after its first octet (RFC 7541 6.2).
 */
static int
hpack_read_literal(
	struct hpack_decoder *decoder,
	const uint8_t *block,
	size_t size,
	size_t *position,
	unsigned prefix_bits,
	struct wb_buffer *scratch,
	struct hpack_view *name,
	struct hpack_view *value)
{
	struct hpack_view ignored;
	uint32_t index;
	int error;

	/* The prefix holds the index of the name, or 0 when the name follows as a string. */
	error = hpack_read_integer(block, size, position, prefix_bits, &index);
	if (error != 0)
		return error;

	/* The name is a table's entry, or a string. */
	if (index != 0U) {
		error = hpack_table_lookup(&decoder->table, index, name, &ignored);
		if (error != 0)
			return error;
	} else {
		error = hpack_read_string(block, size, position, scratch, name);
		if (error != 0)
			return error;
	}

	/* The value is always a string. */
	error = hpack_read_string(block, size, position, scratch, value);
	if (error != 0)
		return error;

	/* Succeeded: the name and the value are read. */
	return 0;
}

/*
 * Adds a decoded field to a decoder's table (RFC 7541 4.4).
 */
static int
hpack_decoder_insert(
	struct hpack_table *table,
	const struct hpack_view *name,
	const struct hpack_view *value)
{
	struct hpack_entry entry;
	size_t size;
	int error;

	/* An entry larger than the table empties it and is not added. */
	size = name->length + value->length + HPACK_ENTRY_OVERHEAD;
	if (size > table->max_size) {
		hpack_table_shrink(table, 0);
		return 0;
	}

	/* Copies the octets before anything is evicted: the name may be an entry's that the insertion evicts. */
	error = hpack_entry_make(&entry, name->bytes, name->length, value->bytes, value->length);
	if (error != 0)
		return error;

	/* Evicts from the oldest end until the entry fits, and adds it as the newest. */
	hpack_table_shrink(table, table->max_size - size);
	hpack_table_push(table, &entry);

	/* Succeeded: the entry is the table's newest. */
	return 0;
}

/*
 * Appends an integer with a prefix of the given bits, its first octet carrying a pattern (RFC 7541 5.1).
 */
static int
hpack_write_integer(
	struct wb_buffer *out,
	unsigned prefix_bits,
	unsigned pattern,
	uint32_t value)
{
	unsigned mask;
	int error;

	/* An integer that fits the prefix is one octet. */
	mask = (1U << prefix_bits) - 1U;
	if (value < mask) {
		error = wb_buffer_append_byte(out, (unsigned char)(pattern | value));
		if (error != 0)
			return error;
		return 0;
	}

	/* Otherwise the prefix is filled and the rest follows seven bits at a time, the least significant first. */
	error = wb_buffer_append_byte(out, (unsigned char)(pattern | mask));
	if (error != 0)
		return error;
	value -= mask;
	while (value >= 128U) {
		error = wb_buffer_append_byte(out, (unsigned char)((value % 128U) | HPACK_CONTINUES));
		if (error != 0)
			return error;
		value /= 128U;
	}
	error = wb_buffer_append_byte(out, (unsigned char)value);
	if (error != 0)
		return error;

	/* Succeeded: the integer is appended. */
	return 0;
}

/*
 * Appends a string literal, as the encoder's mode says (RFC 7541 5.2).
 */
static int
hpack_write_string(
	const struct hpack_encoder *encoder,
	struct wb_buffer *out,
	const uint8_t *bytes,
	size_t length)
{
	size_t coded;
	int huffman;
	int error;

	/* Decides whether the Huffman code is used: the mode says, and the default uses it when it is shorter; an empty string is never coded. */
	huffman = 0;
	coded = 0;
	if (length != 0U) {
		coded = hpack_huffman_length(bytes, length);
		if (encoder->huffman == HPACK_HUFFMAN_ALWAYS)
			huffman = 1;
		else if (encoder->huffman == HPACK_HUFFMAN_AUTO && coded < length)
			huffman = 1;
	}

	/* The Huffman code: the flag and the coded length, then the code. */
	if (huffman != 0) {
		error = hpack_write_integer(out, HPACK_PREFIX_STRING, HPACK_STRING_HUFFMAN, (uint32_t)coded);
		if (error != 0)
			return error;
		error = hpack_huffman_encode(bytes, length, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* The raw octets: the length, then the octets. */
	error = hpack_write_integer(out, HPACK_PREFIX_STRING, 0U, (uint32_t)length);
	if (error != 0)
		return error;
	if (length != 0U) {
		error = wb_buffer_append(out, bytes, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the string is appended. */
	return 0;
}

/*
 * Finds a field's name, or its name and value, in the static table; returns the index, or 0 when it has none.
 */
static uint32_t
hpack_find_static(
	const struct hpack_field *field,
	int whole)
{
	size_t length;
	uint32_t index;

	/* Walks the table from its first entry, so that the lowest index wins. */
	for (index = 1U; index <= HPACK_STATIC_ENTRIES; index++) {
		/* The name must be the same. */
		length = strlen(hpack_static_table[index - 1U].name);
		if (length != field->name_length)
			continue;
		if (length != 0U && memcmp(hpack_static_table[index - 1U].name, field->name, length) != 0)
			continue;

		/* When the value matters, it must be the same too. */
		if (whole != 0) {
			length = strlen(hpack_static_table[index - 1U].value);
			if (length != field->value_length)
				continue;
			if (length != 0U && memcmp(hpack_static_table[index - 1U].value, field->value, length) != 0)
				continue;
		}

		/* The entry is the one. */
		return index;
	}

	/* The table does not hold it. */
	return 0;
}

/*
 * Finds a field's name, or its name and value, in a dynamic table, the newest first; returns the index, or 0 when it has none.
 */
static uint32_t
hpack_find_dynamic(
	const struct hpack_table *table,
	const struct hpack_field *field,
	int whole)
{
	const struct hpack_entry *entry;
	size_t position;

	/* Walks the entries from the newest, so that the lowest index wins. */
	for (position = 0; position < table->count; position++) {
		/* The name must be the same. */
		entry = hpack_table_entry(table, position);
		if (entry->name_length != field->name_length)
			continue;
		if (field->name_length != 0U && memcmp(entry->bytes, field->name, field->name_length) != 0)
			continue;

		/* When the value matters, it must be the same too. */
		if (whole != 0) {
			if (entry->value_length != field->value_length)
				continue;
			if (field->value_length != 0U &&
			    memcmp(entry->bytes + entry->name_length, field->value, field->value_length) != 0)
				continue;
		}

		/* The entry is the one: its index follows the static table's. */
		return (uint32_t)(HPACK_STATIC_ENTRIES + 1U + position);
	}

	/* The table does not hold it. */
	return 0;
}

/*
 * Adds a field to an encoder's table as its newest entry, noting what it evicts so that a rollback can put it back (RFC 7541 4.4).
 */
static int
hpack_encoder_add(
	struct hpack_encoder *encoder,
	const struct hpack_field *field)
{
	struct hpack_table *table;
	struct hpack_entry entry;
	struct hpack_entry *oldest;
	size_t size;
	int error;

	/* Copies the octets first, so that a failure leaves the table as it was. */
	table = &encoder->table;
	size = field->name_length + field->value_length + HPACK_ENTRY_OVERHEAD;
	error = hpack_entry_make(&entry, field->name, field->name_length, field->value, field->value_length);
	if (error != 0)
		return error;

	/* Evicts from the oldest end until the entry fits. */
	while (table->size + size > table->max_size && table->count > 0U) {
		oldest = hpack_table_entry(table, table->count - 1U);
		if (table->count <= encoder->added) {
			/* An entry this block added is gone for good: nothing of it is to be put back. */
			hpack_table_evict(table);
			encoder->added--;
		} else {
			/* An entry from before the block is kept aside, oldest first, to be put back or freed. */
			encoder->evicted[encoder->evicted_count] = *oldest;
			encoder->evicted_count++;
			table->size -= hpack_entry_size(oldest);
			table->count--;
			memset(oldest, 0, sizeof(*oldest));
		}
	}

	/* The entry is the newest. */
	hpack_table_push(table, &entry);
	encoder->added++;

	/* Succeeded: the entry is in the table. */
	return 0;
}

/*
 * Puts an encoder's table back as it was when the pending block began, and ends the pending state.
 */
static void
hpack_encoder_restore(
	struct hpack_encoder *encoder)
{
	struct hpack_table *table;
	struct hpack_entry *entry;
	size_t index;

	/* Removes the entries the block added, the newest first. */
	table = &encoder->table;
	while (encoder->added > 0U) {
		entry = hpack_table_entry(table, 0);
		table->size -= hpack_entry_size(entry);
		table->count--;
		free(entry->bytes);
		memset(entry, 0, sizeof(*entry));
		table->first = (table->first + 1U) % table->capacity;
		encoder->added--;
	}

	/* Puts back the entries the block evicted at the oldest end, the one evicted last first. */
	for (index = encoder->evicted_count; index > 0U; index--) {
		entry = hpack_table_entry(table, table->count);
		*entry = encoder->evicted[index - 1U];
		table->count++;
		table->size += hpack_entry_size(entry);
		memset(&encoder->evicted[index - 1U], 0, sizeof(encoder->evicted[index - 1U]));
	}

	/* Nothing is left of the undo record. */
	encoder->evicted_count = 0;
	encoder->pending = 0;
}

/*
 * Appends one field's representation, and changes the table as the peer's decoder will (RFC 7541 6).
 */
static int
hpack_encode_field(
	struct hpack_encoder *encoder,
	const struct hpack_field *field,
	struct wb_buffer *out)
{
	unsigned indexing;
	unsigned pattern;
	unsigned prefix_bits;
	uint32_t name_index;
	uint32_t whole_index;
	size_t size;
	int error;

	/* A value that is not an indexing is taken as not indexed. */
	indexing = field->indexing;
	if (indexing != HPACK_INDEX && indexing != HPACK_NEVER_INDEX)
		indexing = HPACK_NO_INDEX;

	/* A field to be indexed that a table already holds is one indexed field, the static table's index first (6.1). */
	if (indexing == HPACK_INDEX) {
		whole_index = hpack_find_static(field, 1);
		if (whole_index == 0U)
			whole_index = hpack_find_dynamic(&encoder->table, field, 1);
		if (whole_index != 0U) {
			error = hpack_write_integer(out, HPACK_PREFIX_INDEXED, HPACK_PATTERN_INDEXED, whole_index);
			if (error != 0)
				return error;
			return 0;
		}
	}

	/* The name is by index when a table holds it, the static table first. */
	name_index = hpack_find_static(field, 0);
	if (name_index == 0U)
		name_index = hpack_find_dynamic(&encoder->table, field, 0);

	/* An entry larger than the table would empty it (RFC 7541 4.4), so it is written without indexing. */
	size = field->name_length + field->value_length + HPACK_ENTRY_OVERHEAD;
	if (indexing == HPACK_INDEX && size > encoder->table.max_size)
		indexing = HPACK_NO_INDEX;

	/* The first octet carries the kind of literal. */
	if (indexing == HPACK_INDEX) {
		pattern = HPACK_PATTERN_INCREMENTAL;
		prefix_bits = HPACK_PREFIX_INCREMENTAL;
	} else if (indexing == HPACK_NEVER_INDEX) {
		pattern = HPACK_PATTERN_NEVER_INDEXED;
		prefix_bits = HPACK_PREFIX_LITERAL;
	} else {
		pattern = HPACK_PATTERN_NOT_INDEXED;
		prefix_bits = HPACK_PREFIX_LITERAL;
	}

	/* Writes the kind with the name's index, the name when it has no index, and the value. */
	error = hpack_write_integer(out, prefix_bits, pattern, name_index);
	if (error != 0)
		return error;
	if (name_index == 0U) {
		error = hpack_write_string(encoder, out, field->name, field->name_length);
		if (error != 0)
			return error;
	}
	error = hpack_write_string(encoder, out, field->value, field->value_length);
	if (error != 0)
		return error;

	/* A literal with indexing goes into the table, as it will go into the peer's. */
	if (indexing == HPACK_INDEX) {
		error = hpack_encoder_add(encoder, field);
		if (error != 0)
			return error;
	}

	/* Succeeded: the field is appended. */
	return 0;
}
