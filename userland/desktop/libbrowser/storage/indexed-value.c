/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Serialized IndexedDB value codec, iterative tape validator, key-path
 * evaluator, multiEntry extractor, and virtual key-injection overlay.
 */

#include "storage/indexed-value.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* IEEE 754 binary64 masks and the single canonical quiet NaN bit pattern. */
#define VAL_DBL_SIGN_MASK	UINT64_C(0x8000000000000000)
#define VAL_DBL_EXP_MASK	UINT64_C(0x7ff0000000000000)
#define VAL_DBL_MANT_MASK	UINT64_C(0x000fffffffffffff)
#define VAL_DBL_CANON_NAN	UINT64_C(0x7ff8000000000000)

/* Largest exact integer representable in an IEEE 754 double (2^53 - 1). */
#define VAL_SAFE_INT_MAX	UINT64_C(9007199254740991)

/* The most bytes an ArrayBuffer of the engine may hold, which no resizable buffer's limit passes. */
#define VAL_BUFFER_BYTES_MAX	UINT64_C(1073741824)

/* The farthest a Date's time may be from the epoch, in milliseconds. */
#define VAL_DATE_TIME_MAX	8.64e15

/* Every double from 2^52 up is a whole number. */
#define VAL_DBL_WHOLE_FROM	4503599627370496.0

/* Initial allocation capacity for validator stacks and object tables. */
#define VAL_INIT_CAPACITY	16U

/* What multiEntry may gather above twice its distinct keys before it drops the repeats. */
#define VAL_MULTI_HELD_SLACK	(1024U * 1024U)

/*
 * Container frame kinds pushed on the iterative heap stack during
 * wb_idb_value_open.
 */
enum val_open_kind {
	VAL_OPEN_ARRAY,
	/* The elements of an array that has other properties, then those. */
	VAL_OPEN_NAMED_ELEMENTS,
	VAL_OPEN_ARRAY_NAMES,
	VAL_OPEN_OBJECT,
	VAL_OPEN_MAP,
	VAL_OPEN_SET,
	/* The one value an Error's cause is. */
	VAL_OPEN_CAUSE,
	/* The files of a FileList, which are Files or references to Files. */
	VAL_OPEN_FILES
};

/*
 * Kind of value held at the current step of a key-path traversal.
 */
enum val_eval_kind {
	VAL_EVAL_NODE,
	VAL_EVAL_NUMBER,
	VAL_EVAL_STRING,
	VAL_EVAL_INJECTED_CHAIN,
	VAL_EVAL_INJECTED_KEY
};

/*
 * One active container during iterative grammar validation in
 * wb_idb_value_open.
 */
struct val_open_frame {
	uint32_t object_id;
	uint32_t remaining;
	unsigned char kind;
};

/*
 * One property name of an object, as its bytes in the value.  A value's strings
 * have one spelling each, so two names are one name only when all three agree.
 */
struct val_name {
	const unsigned char *bytes;
	size_t length;
	unsigned width;
};

/*
 * TypedArray interface name and element size in bytes.
 */
struct val_view_entry {
	const char *name;
	size_t elem_size;
};

/*
 * Geometry interface name and permitted numeric coordinate counts.
 */
struct val_geometry_entry {
	const char *name;
	uint32_t count_a;
	uint32_t count_b;
};

/*
 * One UTF-16 dot-separated segment of a key path.
 */
struct val_segment {
	const uint16_t *units;
	size_t length;
};

/*
 * Anchored injection overlay computed once from an injected path P:
 * anchor_id is the deepest existing object along P, and the remaining
 * segments start at rem_offset inside injected->path.
 */
struct val_inject_anchor {
	int active;
	uint32_t anchor_id;
	const uint16_t *path;
	size_t path_length;
	size_t rem_offset;
	const unsigned char *key;
	size_t key_length;
	const unsigned char *original;
	size_t original_length;
};

/*
 * Current value reached while evaluating a key path.
 */
struct val_eval_state {
	int kind;
	size_t pos;
	double number;
	const unsigned char *str_bytes;
	size_t str_length;
	unsigned str_width;
	size_t chain_offset;
};

/*
 * One active array on the fixed-depth stack used when converting an array
 * value into an IndexedDB key (for iterative traversal and cycle detection).
 */
struct val_key_frame {
	uint32_t object_id;
	size_t next_pos;
	uint32_t remaining;
};

/*
 * Candidate key produced during multiEntry extraction, paired with its
 * original array order so deduplication keeps the first occurrence.
 */
struct val_multi_entry {
	struct wb_idb_key_writer writer;
	size_t order;
};

/* The twelve supported TypedArray view names and element byte sizes; read-only, program lifetime. */
static const struct val_view_entry val_views[] = {
	{ "Int8Array", 1U },
	{ "Uint8Array", 1U },
	{ "Uint8ClampedArray", 1U },
	{ "Int16Array", 2U },
	{ "Uint16Array", 2U },
	{ "Int32Array", 4U },
	{ "Uint32Array", 4U },
	{ "Float16Array", 2U },
	{ "Float32Array", 4U },
	{ "Float64Array", 8U },
	{ "BigInt64Array", 8U },
	{ "BigUint64Array", 8U }
};

/* The seven supported geometry interface names and coordinate counts; read-only, program lifetime. */
static const struct val_geometry_entry val_geometries[] = {
	{ "DOMRect", 4U, 4U },
	{ "DOMRectReadOnly", 4U, 4U },
	{ "DOMPoint", 4U, 4U },
	{ "DOMPointReadOnly", 4U, 4U },
	{ "DOMQuad", 16U, 16U },
	{ "DOMMatrix", 6U, 16U },
	{ "DOMMatrixReadOnly", 6U, 16U }
};

static int val_double_is_nan(uint64_t bits);
static int val_double_is_finite(uint64_t bits);
static int val_double_is_whole(double number);
static int val_valid_date(double number);
static int val_double_is_small_int(uint64_t bits, double number, unsigned *small_out);
static size_t val_leb128_encode(uint32_t value, unsigned char *out);
static int val_leb128_decode(const unsigned char *bytes, size_t length, size_t *at, uint32_t *out);
static int val_read_item_at(const unsigned char *bytes, size_t length, size_t *at, struct wb_idb_value_item *item);
static void val_read_buffer_bytes(const unsigned char *bytes, size_t length, size_t pos, struct wb_idb_value_item *item);
static int val_open_read_buffer_body(struct wb_idb_value_reader *reader, unsigned char tag, size_t *buf_length);
static int val_item_equals_ascii(const struct wb_idb_value_item *item, const char *ascii);
static int val_segment_equals_ascii(const struct val_segment *segment, const char *ascii);
static int val_segments_equal(const struct val_segment *left, const struct val_segment *right);
static int val_segment_equals_item(const struct val_segment *segment, const struct wb_idb_value_item *item);
static int val_item_as_uint(const struct wb_idb_value_item *item, uint64_t limit, uint64_t *out);
static int val_valid_bigint_string(const struct wb_idb_value_item *item);
static int val_valid_regexp_flags(const struct wb_idb_value_item *item);
static size_t val_view_elem_size(const struct wb_idb_value_item *item);
static int val_geometry_valid(const struct wb_idb_value_item *item, uint64_t count);
static int val_open_add_object(struct wb_idb_object_span **objects, size_t *count, size_t *capacity, uint32_t start, uint32_t *id_out);
static int val_open_push_frame(struct val_open_frame **stack, size_t *count, size_t *capacity, uint32_t object_id, uint32_t remaining, unsigned char kind);
static int val_tag_is_array(unsigned char tag);
static int val_name_is_array_index(const struct wb_idb_value_item *item);
static int val_name_compare(const void *left, const void *right);
static int val_open_check_names(const struct wb_idb_value *value);
static int val_open_read_property_count(struct wb_idb_value_reader *reader, size_t min_bytes, uint32_t *count_out);
static int val_open_read_buffer_ref(struct wb_idb_value_reader *reader, struct wb_idb_object_span **objects, size_t *object_count, size_t *object_cap, size_t *buf_length);
static int val_find_object_id(const struct wb_idb_value *value, size_t pos, uint32_t *id_out);
static int val_tag_is_object(unsigned char tag);
static size_t val_resolve_ref(const struct wb_idb_value *value, size_t pos);
static size_t val_skip_node(const struct wb_idb_value *value, size_t pos);
static int val_next_segment(const uint16_t *path, size_t path_length, size_t *cursor, struct val_segment *segment);
static int val_lookup_node_property(const struct wb_idb_value *value, size_t node_pos, const struct val_segment *segment, struct val_eval_state *next);
static int val_anchor_injected(const struct wb_idb_value *value, const struct wb_idb_injected *injected, struct val_inject_anchor *anchor);
static int val_key_length_property(const unsigned char *key, size_t key_length, double *length_out);
static int val_eval_single_path(const struct wb_idb_value *value, const uint16_t *path, size_t path_length, const struct val_inject_anchor *anchor, struct val_eval_state *state);
static int val_write_encoded_key(const unsigned char *bytes, size_t length, int original, struct wb_idb_key_writer *writer, int *result);
static int val_write_scalar_node(const struct wb_idb_value *value, size_t pos, struct wb_idb_key_writer *writer, int *result);
static int val_write_node_key(const struct wb_idb_value *value, size_t pos, struct wb_idb_key_writer *writer, int *result);
static int val_write_eval_key(const struct wb_idb_value *value, const struct val_eval_state *state, const struct val_inject_anchor *anchor, struct wb_idb_key_writer *writer, int *result);
static int val_key_list_push(struct wb_idb_key_list *list, struct wb_idb_key_writer *writer);
static int val_multi_compare(const void *left, const void *right);
static void val_multi_writer_reset(struct wb_idb_key_writer *writer);
static int val_multi_keep(const struct wb_idb_key_writer *writer, struct wb_idb_key_writer *kept);
static size_t val_multi_compact(struct val_multi_entry *entries, size_t entry_count, size_t *held);
static int val_extract_multi(const struct wb_idb_value *value, size_t array_pos, const struct val_inject_anchor *anchor, struct wb_idb_key_list *out, int *result);

/*
 * Begins a serialized value: appends the version-1 header byte to out, which
 * is to hold nothing but this value.
 */
int
wb_idb_value_begin(
	struct wb_idb_value_writer *writer,
	struct wb_buffer *out)
{
	int error;

	/* Refuses a missing writer or output buffer, and leaves a failed writer unusable. */
	if (writer == NULL)
		return EINVAL;
	writer->out = NULL;
	writer->items = 0;
	if (out == NULL)
		return EINVAL;

	/* Enforces the 1 GiB serialized value byte ceiling. */
	if (out->length >= WB_IDB_VALUE_BYTES_MAX)
		return E2BIG;

	/* Appends format version 1. */
	error = wb_buffer_append_byte(out, WB_IDB_VALUE_VERSION);
	if (error != 0)
		return error;

	writer->out = out;

	/* Succeeded: the version byte is written. */
	return 0;
}

/*
 * Appends one tape item in canonical serialized form.
 *
 * E2BIG, with nothing written, for an item past the count ceiling or one that
 * would take the value past the byte ceiling.
 */
int
wb_idb_value_put(
	struct wb_idb_value_writer *writer,
	const struct wb_idb_item *item)
{
	struct wb_buffer *out;
	unsigned char header[6];
	unsigned char num_bytes[9];
	uint64_t bits;
	unsigned small_int;
	size_t header_len;
	size_t payload_len;
	size_t total_len;
	size_t index;
	int is_nan;
	int is_small;
	int wide;
	int error;

	/* Refuses missing arguments or a writer that was never begun. */
	if (writer == NULL || writer->out == NULL || item == NULL)
		return EINVAL;
	out = writer->out;

	/* Enforces the per-value item count ceiling before anything is written. */
	if (writer->items >= WB_IDB_VALUE_ITEMS_MAX)
		return E2BIG;

	/* Dispatches on the item type to write its unique canonical encoding. */
	switch (item->type) {
	case WB_IDB_ITEM_UNDEFINED:
		if (out->length >= WB_IDB_VALUE_BYTES_MAX)
			return E2BIG;
		error = wb_buffer_append_byte(out, WB_IDB_VAL_TAG_UNDEFINED);
		if (error != 0)
			return error;
		break;

	case WB_IDB_ITEM_NULL:
		if (out->length >= WB_IDB_VALUE_BYTES_MAX)
			return E2BIG;
		error = wb_buffer_append_byte(out, WB_IDB_VAL_TAG_NULL);
		if (error != 0)
			return error;
		break;

	case WB_IDB_ITEM_FALSE:
		if (out->length >= WB_IDB_VALUE_BYTES_MAX)
			return E2BIG;
		error = wb_buffer_append_byte(out, WB_IDB_VAL_TAG_FALSE);
		if (error != 0)
			return error;
		break;

	case WB_IDB_ITEM_TRUE:
		if (out->length >= WB_IDB_VALUE_BYTES_MAX)
			return E2BIG;
		error = wb_buffer_append_byte(out, WB_IDB_VAL_TAG_TRUE);
		if (error != 0)
			return error;
		break;

	case WB_IDB_ITEM_NUMBER:
		memcpy(&bits, &item->number, sizeof(bits));
		is_nan = val_double_is_nan(bits);
		if (is_nan)
			bits = VAL_DBL_CANON_NAN;
		is_small = val_double_is_small_int(bits, item->number, &small_int);
		if (is_small) {
			if (out->length >= WB_IDB_VALUE_BYTES_MAX)
				return E2BIG;
			error = wb_buffer_append_byte(out, (unsigned char)(WB_IDB_VAL_TAG_INT_BASE + small_int));
			if (error != 0)
				return error;
			break;
		}

		if (9U > WB_IDB_VALUE_BYTES_MAX - out->length)
			return E2BIG;
		num_bytes[0] = WB_IDB_VAL_TAG_NUMBER;
		for (index = 0; index < 8U; index++)
			num_bytes[1U + index] = (unsigned char)((bits >> (index * 8U)) & 0xffU);
		error = wb_buffer_append(out, num_bytes, 9U);
		if (error != 0)
			return error;
		break;

	case WB_IDB_ITEM_STRING:
		if (item->units == NULL && item->length != 0)
			return EINVAL;
		if (item->length > UINT32_C(0xffffffff))
			return E2BIG;

		/* A single printable ASCII unit uses its direct 1-byte form. */
		if (item->length == 1U &&
		    item->units[0] >= WB_IDB_VAL_TAG_ASCII_MIN &&
		    item->units[0] <= WB_IDB_VAL_TAG_ASCII_MAX) {
			if (out->length >= WB_IDB_VALUE_BYTES_MAX)
				return E2BIG;
			error = wb_buffer_append_byte(out, (unsigned char)item->units[0]);
			if (error != 0)
				return error;
			break;
		}

		/* Chooses 1-byte Latin-1 encoding unless any unit is 0x100 or above. */
		wide = 0;
		for (index = 0; index < item->length; index++) {
			if (item->units[index] > 0xffU) {
				wide = 1;
				break;
			}
		}

		/* Computes the encoded header and payload sizes and checks the 1 GiB limit. */
		if (wide) {
			header[0] = WB_IDB_VAL_TAG_STRING_2;
			if (item->length > WB_IDB_VALUE_BYTES_MAX / 2U)
				return E2BIG;
			payload_len = item->length * 2U;
		} else {
			header[0] = WB_IDB_VAL_TAG_STRING_1;
			payload_len = item->length;
		}

		header_len = 1U + val_leb128_encode((uint32_t)item->length, header + 1);
		if (payload_len > WB_IDB_VALUE_BYTES_MAX - header_len)
			return E2BIG;
		total_len = header_len + payload_len;
		if (total_len > WB_IDB_VALUE_BYTES_MAX - out->length)
			return E2BIG;

		/* Reserves the whole string before mutating out so OOM leaves out intact. */
		error = wb_buffer_reserve(out, total_len);
		if (error != 0)
			return error;
		memcpy(out->data + out->length, header, header_len);
		out->length += header_len;
		if (wide) {
			for (index = 0; index < item->length; index++) {
				out->data[out->length] = (unsigned char)(item->units[index] & 0xffU);
				out->data[out->length + 1U] = (unsigned char)(item->units[index] >> 8);
				out->length += 2U;
			}
		} else {
			for (index = 0; index < item->length; index++) {
				out->data[out->length] = (unsigned char)(item->units[index] & 0xffU);
				out->length++;
			}
		}

		out->data[out->length] = '\0';
		break;

	case WB_IDB_ITEM_BYTES:
		if (item->bytes == NULL && item->length != 0)
			return EINVAL;
		if (item->length > UINT32_C(0xffffffff))
			return E2BIG;

		/* Bytes of every length take the one form, a tag, the length and the bytes. */
		header[0] = WB_IDB_VAL_TAG_BYTES;
		header_len = 1U + val_leb128_encode((uint32_t)item->length, header + 1);
		if (item->length > WB_IDB_VALUE_BYTES_MAX - header_len)
			return E2BIG;
		total_len = header_len + item->length;
		if (total_len > WB_IDB_VALUE_BYTES_MAX - out->length)
			return E2BIG;

		/* Reserves the whole item before mutating out so OOM leaves out intact. */
		error = wb_buffer_reserve(out, total_len);
		if (error != 0)
			return error;
		memcpy(out->data + out->length, header, header_len);
		out->length += header_len;
		if (item->length != 0)
			memcpy(out->data + out->length, item->bytes, item->length);
		out->length += item->length;
		out->data[out->length] = '\0';
		break;

	default:
		return EINVAL;
	}

	writer->items++;

	/* Succeeded: the item has been appended in canonical form. */
	return 0;
}

/*
 * Initializes a streaming item reader after checking the version byte and size
 * limit.
 */
int
wb_idb_value_reader_init(
	struct wb_idb_value_reader *reader,
	const unsigned char *bytes,
	size_t length)
{
	/* Validates arguments, size ceiling, and leading format version byte. */
	if (reader == NULL)
		return EINVAL;
	memset(reader, 0, sizeof(*reader));
	if (bytes == NULL || length == 0)
		return EINVAL;
	if (length > WB_IDB_VALUE_BYTES_MAX)
		return E2BIG;
	if (bytes[0] != WB_IDB_VALUE_VERSION)
		return ENOTSUP;

	/* Starts immediately after the version byte. */
	reader->bytes = bytes;
	reader->length = length;
	reader->at = 1U;
	reader->items = 0;

	/* Succeeded: the reader is positioned at the first item. */
	return 0;
}

/*
 * Reads the next canonical item from a serialized value without copying string
 * payloads.
 */
int
wb_idb_value_reader_next(
	struct wb_idb_value_reader *reader,
	struct wb_idb_value_item *item)
{
	int error;

	/* Refuses missing arguments or an uninitialized reader. */
	if (reader == NULL || item == NULL)
		return EINVAL;
	memset(item, 0, sizeof(*item));
	if (reader->bytes == NULL || reader->at > reader->length)
		return EINVAL;

	/* Signals end of stream once all bytes have been consumed. */
	if (reader->at == reader->length) {
		item->type = WB_IDB_ITEM_DONE;
		return 0;
	}

	/* Enforces the per-value item count ceiling. */
	if (reader->items >= WB_IDB_VALUE_ITEMS_MAX)
		return E2BIG;

	/* Decodes one item at reader->at and advances the cursor. */
	error = val_read_item_at(reader->bytes, reader->length, &reader->at, item);
	if (error != 0)
		return error;
	reader->items++;

	/* Succeeded: item holds the next decoded tape element. */
	return 0;
}

/*
 * Reads the UTF-16 code unit at index from a decoded WB_IDB_ITEM_STRING.
 */
uint16_t
wb_idb_value_item_unit(
	const struct wb_idb_value_item *item,
	size_t index)
{
	uint16_t unit;

	/* Unpacks a 1-byte Latin-1 unit or a 2-byte little-endian UTF-16 unit. */
	if (item->width == 1U) {
		unit = (uint16_t)item->bytes[index];
	} else {
		unit = (uint16_t)((uint16_t)item->bytes[index * 2U] |
				  ((uint16_t)item->bytes[index * 2U + 1U] << 8));
	}

	/* Succeeded: returns the code unit at index. */
	return unit;
}

/*
 * Validates an entire serialized value in one iterative pass and builds its
 * pre-order object span table.
 *
 * A value accepted here conforms to the structured-clone tape grammar, encodes
 * each item in its one form, and nests no deeper than a reader can follow;
 * every object reference and buffer view is well-formed.  It need not be one
 * the writer makes: the order of a regular expression's flags and of an
 * object's names, an Error's name outside the seven, a Map's or a Set's
 * repeated key and the case of a Blob's type are let be.  Neither is a regular
 * expression's source looked into, so a reader may still refuse, with an
 * exception, a value accepted here.
 */
int
wb_idb_value_open(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_value *value)
{
	struct wb_idb_value_reader reader;
	struct wb_idb_value_item item;
	struct wb_idb_value_item second;
	struct wb_idb_value_item third;
	struct wb_idb_value_item fourth;
	struct wb_idb_object_span *objects;
	struct val_open_frame *stack;
	size_t object_count;
	size_t object_cap;
	size_t stack_count;
	size_t stack_cap;
	size_t min_bytes;
	size_t remaining_bytes;
	size_t elem_size;
	size_t buf_length;
	size_t tag_pos;
	size_t pixels;
	uint64_t count_u64;
	uint64_t offset_u64;
	uint64_t width_u64;
	uint64_t height_u64;
	uint64_t ref_id;
	uint64_t bits;
	uint32_t obj_id;
	uint32_t geom_index;
	uint32_t names;
	unsigned char tag;
	unsigned char kind;
	int pushed_container;
	int in_files;
	int valid;
	int error;

	/* Clears output so any early failure leaves value empty. */
	if (value == NULL)
		return EINVAL;
	memset(value, 0, sizeof(*value));

	/* Checks the format version and byte ceiling. */
	error = wb_idb_value_reader_init(&reader, bytes, length);
	if (error != 0)
		return error;

	/* Walks the grammar iteratively using heap-backed object and frame tables. */
	objects = NULL;
	stack = NULL;
	object_count = 0;
	object_cap = 0;
	stack_count = 0;
	stack_cap = 0;
	min_bytes = 1U;
	for (;;) {
		/* Fails immediately when remaining bytes cannot satisfy pending items. */
		remaining_bytes = reader.length - reader.at;
		if (remaining_bytes < min_bytes) {
			error = EINVAL;
			goto fail;
		}

		/* Reads the property name before each property value. */
		kind = VAL_OPEN_ARRAY;
		if (stack_count > 0)
			kind = stack[stack_count - 1U].kind;
		if (kind == VAL_OPEN_OBJECT || kind == VAL_OPEN_ARRAY_NAMES) {
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			/* An array's elements are not named again, nor is its length. */
			if (kind == VAL_OPEN_ARRAY_NAMES) {
				valid = !val_name_is_array_index(&item) && !val_item_equals_ascii(&item, "length");
				if (!valid) {
					error = EINVAL;
					goto fail;
				}
			}

			min_bytes--;
		}

		/* Reads the next value's leading single-letter tag. */
		tag_pos = reader.at;
		error = wb_idb_value_reader_next(&reader, &item);
		if (error != 0)
			goto fail;
		if (item.type != WB_IDB_ITEM_STRING || item.width != 1U || item.length != 1U) {
			error = EINVAL;
			goto fail;
		}

		min_bytes--;
		tag = item.bytes[0];
		pushed_container = 0;

		/* A FileList holds Files, each written out or as a reference to one. */
		in_files = 0;
		if (stack_count > 0 && stack[stack_count - 1U].kind == VAL_OPEN_FILES)
			in_files = 1;
		if (in_files && tag != 'F' && tag != 'r') {
			error = EINVAL;
			goto fail;
		}

		/* Validates the tag's payload and updates object spans and open frames. */
		switch (tag) {
		case 'u':
		case 'n':
		case 't':
		case 'f':
			break;

		case 'h':
			if (stack_count == 0 ||
			    (stack[stack_count - 1U].kind != VAL_OPEN_ARRAY &&
			     stack[stack_count - 1U].kind != VAL_OPEN_NAMED_ELEMENTS)) {
				error = EINVAL;
				goto fail;
			}

			break;

		case 'd':
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_NUMBER) {
				error = EINVAL;
				goto fail;
			}

			break;

		case 's':
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			break;

		case 'i':
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			valid = val_valid_bigint_string(&item);
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			break;

		case 'r':
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (object_count == 0) {
				error = EINVAL;
				goto fail;
			}

			error = val_item_as_uint(&item, (uint64_t)(object_count - 1U), &ref_id);
			if (error != 0)
				goto fail;
			if (in_files && bytes[objects[ref_id].start] != 'F') {
				error = EINVAL;
				goto fail;
			}

			break;

		case 'a':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes ||
			    (size_t)count_u64 > remaining_bytes - min_bytes) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				objects[obj_id].end = (uint32_t)reader.at;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)count_u64, VAL_OPEN_ARRAY);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64;
				pushed_container = 1;
			}

			break;

		case 'A':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;

			/* After the elements come the count of the names and at least one name and value. */
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes - min_bytes ||
			    remaining_bytes - min_bytes - (size_t)count_u64 < 3U) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				error = val_open_read_property_count(&reader, min_bytes, &names);
				if (error != 0)
					goto fail;
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, names, VAL_OPEN_ARRAY_NAMES);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)names * 2U;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)count_u64, VAL_OPEN_NAMED_ELEMENTS);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64 + 3U;
			}

			pushed_container = 1;
			break;

		case 'o':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes / 2U ||
			    (size_t)count_u64 * 2U > remaining_bytes - min_bytes) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				objects[obj_id].end = (uint32_t)reader.at;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)count_u64, VAL_OPEN_OBJECT);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64 * 2U;
				pushed_container = 1;
			}

			break;

		case 'D':
		case 'N':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_NUMBER) {
				error = EINVAL;
				goto fail;
			}

			/* A Date holds a time it can be made with, a Number object anything. */
			if (tag == 'D') {
				valid = val_valid_date(item.number);
				if (!valid) {
					error = EINVAL;
					goto fail;
				}
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'B':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_TRUE && item.type != WB_IDB_ITEM_FALSE) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'S':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'J':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			valid = val_valid_bigint_string(&item);
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'R':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			valid = val_valid_regexp_flags(&second);
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'Q':
		case 'E':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING || second.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'X':
		case 'Z':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = val_open_read_buffer_body(&reader, tag, &buf_length);
			if (error != 0)
				goto fail;
			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'C':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING || second.type != WB_IDB_ITEM_STRING) {
				error = EINVAL;
				goto fail;
			}

			/* The cause is the one value the Error holds. */
			error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, 1U, VAL_OPEN_CAUSE);
			if (error != 0)
				goto fail;
			min_bytes++;
			pushed_container = 1;
			break;

		case 'Y':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes ||
			    (size_t)count_u64 > remaining_bytes - min_bytes) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				objects[obj_id].end = (uint32_t)reader.at;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)count_u64, VAL_OPEN_FILES);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64;
				pushed_container = 1;
			}

			break;

		case 'V':
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			elem_size = val_view_elem_size(&item);
			if (elem_size == 0U) {
				error = EINVAL;
				goto fail;
			}

			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = val_open_read_buffer_ref(&reader, &objects, &object_count, &object_cap, &buf_length);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &third);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&second, (uint64_t)buf_length, &offset_u64);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&third, VAL_SAFE_INT_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if ((offset_u64 % elem_size) != 0U) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 > (uint64_t)((buf_length - (size_t)offset_u64) / elem_size)) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'W':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = val_open_read_buffer_ref(&reader, &objects, &object_count, &object_cap, &buf_length);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &third);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&second, (uint64_t)buf_length, &offset_u64);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&third, (uint64_t)(buf_length - (size_t)offset_u64), &count_u64);
			if (error != 0)
				goto fail;
			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'M':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes / 2U ||
			    (size_t)count_u64 * 2U > remaining_bytes - min_bytes) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				objects[obj_id].end = (uint32_t)reader.at;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)(count_u64 * 2U), VAL_OPEN_MAP);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64 * 2U;
				pushed_container = 1;
			}

			break;

		case 'T':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			remaining_bytes = reader.length - reader.at;
			error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count_u64);
			if (error != 0)
				goto fail;
			if (remaining_bytes < min_bytes ||
			    (size_t)count_u64 > remaining_bytes ||
			    (size_t)count_u64 > remaining_bytes - min_bytes) {
				error = EINVAL;
				goto fail;
			}

			if (count_u64 == 0U) {
				objects[obj_id].end = (uint32_t)reader.at;
			} else {
				error = val_open_push_frame(&stack, &stack_count, &stack_cap, obj_id, (uint32_t)count_u64, VAL_OPEN_SET);
				if (error != 0)
					goto fail;
				min_bytes += (size_t)count_u64;
				pushed_container = 1;
			}

			break;

		case 'G':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&second, 16U, &count_u64);
			if (error != 0)
				goto fail;
			valid = val_geometry_valid(&item, count_u64);
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			for (geom_index = 0; geom_index < (uint32_t)count_u64; geom_index++) {
				error = wb_idb_value_reader_next(&reader, &third);
				if (error != 0)
					goto fail;
				if (third.type != WB_IDB_ITEM_NUMBER) {
					error = EINVAL;
					goto fail;
				}
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'L':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING || second.type != WB_IDB_ITEM_BYTES) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'F':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &third);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &fourth);
			if (error != 0)
				goto fail;
			if (item.type != WB_IDB_ITEM_STRING ||
			    second.type != WB_IDB_ITEM_NUMBER ||
			    third.type != WB_IDB_ITEM_STRING ||
			    fourth.type != WB_IDB_ITEM_BYTES) {
				error = EINVAL;
				goto fail;
			}

			/* The time is a whole number of milliseconds, and no negative zero. */
			memcpy(&bits, &second.number, sizeof(bits));
			valid = val_double_is_finite(bits);
			if (valid)
				valid = val_double_is_whole(second.number);
			if (bits == VAL_DBL_SIGN_MASK)
				valid = 0;
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		case 'I':
			error = val_open_add_object(&objects, &object_count, &object_cap, (uint32_t)tag_pos, &obj_id);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &item);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &second);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &third);
			if (error != 0)
				goto fail;
			error = wb_idb_value_reader_next(&reader, &fourth);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&item, VAL_SAFE_INT_MAX, &width_u64);
			if (error != 0)
				goto fail;
			error = val_item_as_uint(&second, VAL_SAFE_INT_MAX, &height_u64);
			if (error != 0)
				goto fail;
			if (width_u64 == 0U || height_u64 == 0U) {
				error = EINVAL;
				goto fail;
			}

			valid = val_item_equals_ascii(&third, "srgb");
			if (!valid) {
				error = EINVAL;
				goto fail;
			}

			if (fourth.type != WB_IDB_ITEM_BYTES || (fourth.length % 4U) != 0U) {
				error = EINVAL;
				goto fail;
			}

			pixels = fourth.length / 4U;
			if (width_u64 > (uint64_t)pixels ||
			    height_u64 > (uint64_t)pixels ||
			    (pixels % (size_t)width_u64) != 0U ||
			    (pixels / (size_t)width_u64) != (size_t)height_u64) {
				error = EINVAL;
				goto fail;
			}

			objects[obj_id].end = (uint32_t)reader.at;
			break;

		default:
			error = EINVAL;
			goto fail;
		}

		/* Continues directly into a newly opened non-empty container. */
		if (pushed_container)
			continue;

		/* Closes every finished container frame and records its end offset. */
		while (stack_count > 0) {
			stack[stack_count - 1U].remaining--;
			if (stack[stack_count - 1U].remaining > 0U)
				break;

			/* A named array's elements are followed by its other properties. */
			if (stack[stack_count - 1U].kind == VAL_OPEN_NAMED_ELEMENTS) {
				min_bytes -= 3U;
				error = val_open_read_property_count(&reader, min_bytes, &names);
				if (error != 0)
					goto fail;
				stack[stack_count - 1U].kind = VAL_OPEN_ARRAY_NAMES;
				stack[stack_count - 1U].remaining = names;
				min_bytes += (size_t)names * 2U;
				break;
			}

			objects[stack[stack_count - 1U].object_id].end = (uint32_t)reader.at;
			stack_count--;
		}

		if (stack_count == 0)
			break;
	}

	/* Requires the root value to consume the entire byte buffer. */
	if (reader.at != reader.length) {
		error = EINVAL;
		goto fail;
	}

	/* Publishes the validated value. */
	value->bytes = bytes;
	value->length = length;
	value->objects = objects;
	value->object_count = object_count;

	/* Refuses an object that has one name twice, which takes the whole table to see. */
	error = val_open_check_names(value);
	if (error != 0)
		goto fail;

	/* Frees only the temporary frame stack. */
	free(stack);

	/* Succeeded: value is open and validated. */
	return 0;

fail:
	free(stack);
	free(objects);
	memset(value, 0, sizeof(*value));
	return error;
}

/*
 * Releases the object table owned by an opened value.
 */
void
wb_idb_value_close(
	struct wb_idb_value *value)
{
	/* Ignores a NULL value. */
	if (value == NULL)
		return;

	/* Frees the object span array and zeroes the structure. */
	free(value->objects);
	memset(value, 0, sizeof(*value));
}

/*
 * Initializes an empty key list.
 */
void
wb_idb_key_list_init(
	struct wb_idb_key_list *list)
{
	/* Starts with no allocated array. */
	list->items = NULL;
	list->count = 0;
	list->capacity = 0;
}

/*
 * Releases every encoded key inside list while keeping its outer array storage.
 */
void
wb_idb_key_list_clear(
	struct wb_idb_key_list *list)
{
	size_t index;

	/* Releases each key writer stored in the list. */
	for (index = 0; index < list->count; index++)
		wb_idb_key_writer_release(&list->items[index]);
	list->count = 0;
}

/*
 * Releases all keys and outer array memory owned by list.
 */
void
wb_idb_key_list_release(
	struct wb_idb_key_list *list)
{
	/* Ignores a NULL list. */
	if (list == NULL)
		return;

	/* Releases every entry and then the array itself. */
	wb_idb_key_list_clear(list);
	free(list->items);
	list->items = NULL;
	list->capacity = 0;
}

/*
 * Reports whether an auto-generated key can be injected at path into value.
 *
 * Walks all segments before the final property name; returns 1 when the root
 * and every existing intermediate value along the walk are numbered objects
 * (missing intermediate properties allow injection because objects will be
 * created), or 0 otherwise.
 */
int
wb_idb_value_injectable(
	const struct wb_idb_value *value,
	const uint16_t *path,
	size_t path_length)
{
	struct val_segment segment;
	struct val_eval_state next;
	size_t cursor;
	size_t pos;
	int is_object;
	int has_segment;
	int found;

	/* Refuses missing inputs or an empty path, which cannot receive injection. */
	if (value == NULL || value->bytes == NULL || path_length == 0)
		return 0;
	if (path == NULL)
		return 0;

	/* The root value itself must be an object. */
	pos = val_resolve_ref(value, 1U);
	is_object = val_tag_is_object(value->bytes[pos]);
	if (!is_object)
		return 0;

	/* Walks each segment except the final property name. */
	cursor = 0;
	for (;;) {
		has_segment = val_next_segment(path, path_length, &cursor, &segment);
		if (!has_segment)
			break;

		/* Stops once segment is the final name of the path. */
		if (cursor > path_length)
			break;

		/* Follows an existing property; a missing one means injection succeeds. */
		found = val_lookup_node_property(value, pos, &segment, &next);
		if (!found)
			return 1;
		if (next.kind != VAL_EVAL_NODE)
			return 0;
		pos = val_resolve_ref(value, next.pos);
		is_object = val_tag_is_object(value->bytes[pos]);
		if (!is_object)
			return 0;
	}

	/* Succeeded: the target container is an object that accepts injection. */
	return 1;
}

/*
 * Evaluates a single key path or a sequence of key paths against value and
 * encodes the resulting key(s) into out.
 */
int
wb_idb_value_keys(
	const struct wb_idb_value *value,
	const struct wb_idb_key_path *path,
	const struct wb_idb_injected *injected,
	struct wb_idb_key_list *out,
	int *result)
{
	struct val_inject_anchor anchor;
	struct val_eval_state state;
	struct wb_idb_key_writer writer;
	size_t index;
	int is_array;
	int found;
	int key_status;
	int error;

	/* Validates required pointers and key path structure. */
	if (value == NULL || value->bytes == NULL || path == NULL || out == NULL || result == NULL)
		return EINVAL;
	*result = WB_IDB_KEY_ABSENT;
	wb_idb_key_list_clear(out);
	if (path->items == NULL)
		return EINVAL;
	if (path->is_sequence) {
		if (path->count == 0 || path->multi_entry != 0)
			return EINVAL;
	} else {
		if (path->count != 1U)
			return EINVAL;
	}

	for (index = 0; index < path->count; index++) {
		if (path->items[index].units == NULL && path->items[index].length != 0)
			return EINVAL;
	}

	/* Resolves the optional injected key anchor once before evaluating paths. */
	memset(&anchor, 0, sizeof(anchor));
	if (injected != NULL) {
		error = val_anchor_injected(value, injected, &anchor);
		if (error != 0)
			return error;
	}

	/* Handles a sequence of paths by encoding one compound array key. */
	if (path->is_sequence) {
		wb_idb_key_writer_begin(&writer);
		error = wb_idb_key_writer_array_open(&writer);
		if (error != 0) {
			wb_idb_key_writer_release(&writer);
			if (error == ENOMEM) {
				wb_idb_key_list_release(out);
				return error;
			}

			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		/* Evaluates each path in order; the first absent or invalid element decides. */
		for (index = 0; index < path->count; index++) {
			found = val_eval_single_path(value,
						     path->items[index].units,
						     path->items[index].length,
						     &anchor,
						     &state);
			if (!found) {
				wb_idb_key_writer_release(&writer);
				*result = WB_IDB_KEY_ABSENT;
				return 0;
			}

			error = val_write_eval_key(value, &state, &anchor, &writer, &key_status);
			if (error != 0) {
				wb_idb_key_writer_release(&writer);
				wb_idb_key_list_release(out);
				return error;
			}

			if (key_status != WB_IDB_KEY_FOUND) {
				wb_idb_key_writer_release(&writer);
				*result = key_status;
				return 0;
			}
		}

		/* Closes and publishes the compound array key. */
		error = wb_idb_key_writer_array_close(&writer);
		if (error == 0)
			error = wb_idb_key_writer_end(&writer);
		if (error != 0) {
			wb_idb_key_writer_release(&writer);
			if (error == ENOMEM) {
				wb_idb_key_list_release(out);
				return error;
			}

			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		error = val_key_list_push(out, &writer);
		if (error != 0) {
			wb_idb_key_writer_release(&writer);
			wb_idb_key_list_release(out);
			return error;
		}

		*result = WB_IDB_KEY_FOUND;
		return 0;
	}

	/* Evaluates a single key path. */
	found = val_eval_single_path(value,
				     path->items[0].units,
				     path->items[0].length,
				     &anchor,
				     &state);
	if (!found) {
		*result = WB_IDB_KEY_ABSENT;
		return 0;
	}

	/* Handles multiEntry array expansion when requested on an array value. */
	if (path->multi_entry) {
		if (state.kind == VAL_EVAL_NODE) {
			state.pos = val_resolve_ref(value, state.pos);
			is_array = val_tag_is_array(value->bytes[state.pos]);
			if (is_array) {
				error = val_extract_multi(value, state.pos, NULL, out, result);
				if (error != 0) {
					wb_idb_key_list_release(out);
					return error;
				}

				return 0;
			}
		} else if (state.kind == VAL_EVAL_INJECTED_KEY &&
			   anchor.key[0] == WB_IDB_KEY_TAG_ARRAY) {
			error = val_extract_multi(value, 0U, &anchor, out, result);
			if (error != 0) {
				wb_idb_key_list_release(out);
				return error;
			}

			return 0;
		}
	}

	/* Encodes the single resolved value as one key. */
	wb_idb_key_writer_begin(&writer);
	error = val_write_eval_key(value, &state, &anchor, &writer, &key_status);
	if (error != 0) {
		wb_idb_key_writer_release(&writer);
		wb_idb_key_list_release(out);
		return error;
	}

	if (key_status != WB_IDB_KEY_FOUND) {
		wb_idb_key_writer_release(&writer);
		*result = key_status;
		return 0;
	}

	error = wb_idb_key_writer_end(&writer);
	if (error != 0) {
		wb_idb_key_writer_release(&writer);
		wb_idb_key_list_release(out);
		return error;
	}

	error = val_key_list_push(out, &writer);
	if (error != 0) {
		wb_idb_key_writer_release(&writer);
		wb_idb_key_list_release(out);
		return error;
	}

	*result = WB_IDB_KEY_FOUND;

	/* Succeeded: out holds the extracted key(s). */
	return 0;
}

/* Reports whether IEEE 754 binary64 bits represent NaN. */
static int
val_double_is_nan(
	uint64_t bits)
{
	/* Exponent all ones with a nonzero significand is NaN. */
	if ((bits & VAL_DBL_EXP_MASK) == VAL_DBL_EXP_MASK &&
	    (bits & VAL_DBL_MANT_MASK) != 0U)
		return 1;

	/* Succeeded: not NaN. */
	return 0;
}

/* Reports whether IEEE 754 binary64 bits represent a finite number. */
static int
val_double_is_finite(
	uint64_t bits)
{
	/* Any exponent below 0x7ff is finite. */
	if ((bits & VAL_DBL_EXP_MASK) != VAL_DBL_EXP_MASK)
		return 1;

	/* Succeeded: infinite or NaN. */
	return 0;
}

/* Reports whether a finite number has no fraction. */
static int
val_double_is_whole(
	double number)
{
	int64_t whole;

	/* A large number has no bits left for a fraction. */
	if (number >= VAL_DBL_WHOLE_FROM || number <= -VAL_DBL_WHOLE_FROM)
		return 1;

	/* A smaller one converts exactly when it is whole. */
	whole = (int64_t)number;
	if ((double)whole != number)
		return 0;

	/* Succeeded: the number is whole. */
	return 1;
}

/* Reports whether a number is the time of a Date: NaN, or whole milliseconds in the range of one, never -0. */
static int
val_valid_date(
	double number)
{
	uint64_t bits;
	int is_nan;
	int is_whole;

	/* An invalid Date holds NaN. */
	memcpy(&bits, &number, sizeof(bits));
	is_nan = val_double_is_nan(bits);
	if (is_nan)
		return 1;

	/* A Date never holds -0, nor a time out of its range. */
	if (bits == VAL_DBL_SIGN_MASK)
		return 0;
	if (number < -VAL_DATE_TIME_MAX || number > VAL_DATE_TIME_MAX)
		return 0;

	/* Nor a part of a millisecond. */
	is_whole = val_double_is_whole(number);
	if (!is_whole)
		return 0;

	/* Succeeded: the number is a Date's. */
	return 1;
}

/* Reports whether bits represent an integer +0..+127 (excluding -0.0) that uses the 1-byte tag. */
static int
val_double_is_small_int(
	uint64_t bits,
	double number,
	unsigned *small_out)
{
	unsigned integer;

	/* Excludes negative numbers and -0.0, which must keep its sign bit. */
	if ((bits & VAL_DBL_SIGN_MASK) != 0U)
		return 0;
	if ((bits & VAL_DBL_EXP_MASK) == VAL_DBL_EXP_MASK)
		return 0;
	if (number < 0.0 || number > 127.0)
		return 0;

	/* Checks that the double has no fractional part. */
	integer = (unsigned)number;
	if ((double)integer != number)
		return 0;
	*small_out = integer;

	/* Succeeded: number fits in 0x80..0xff. */
	return 1;
}

/* Encodes a 32-bit unsigned integer into canonical unsigned LEB128 (1..5 bytes). */
static size_t
val_leb128_encode(
	uint32_t value,
	unsigned char *out)
{
	size_t count;
	unsigned char byte;

	/* Emits 7 bits at a time with bit 7 set on every non-final byte. */
	count = 0;
	do {
		byte = (unsigned char)(value & 0x7fU);
		value >>= 7;
		if (value != 0U)
			byte = (unsigned char)(byte | 0x80U);
		out[count] = byte;
		count++;
	} while (value != 0U);

	/* Succeeded: returns the number of LEB128 bytes emitted. */
	return count;
}

/* Decodes a canonical 32-bit unsigned LEB128 value, rejecting trailing zeros and overflow. */
static int
val_leb128_decode(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	uint32_t *out)
{
	uint32_t value;
	unsigned shift;
	unsigned count;
	unsigned char byte;

	/* Reads up to 5 bytes, enforcing minimal length and 32-bit range. */
	value = 0U;
	shift = 0U;
	for (count = 0; count < 5U; count++) {
		if (*at >= length)
			return EINVAL;
		byte = bytes[*at];
		(*at)++;

		/* The fifth byte may carry only the top 4 bits (bits 28..31) and must end. */
		if (count == 4U) {
			if (byte == 0U || byte > 0x0fU)
				return EINVAL;
			value |= (uint32_t)byte << 28;
			*out = value;
			return 0;
		}

		/* Final byte of a multi-byte encoding must be nonzero to stay canonical. */
		if ((byte & 0x80U) == 0U) {
			if (count > 0U && byte == 0U)
				return EINVAL;
			value |= (uint32_t)byte << shift;
			*out = value;
			return 0;
		}

		value |= (uint32_t)(byte & 0x7fU) << shift;
		shift += 7U;
	}

	/* Unreachable because count 4 always returns. */
	return EINVAL;
}

/* Decodes one canonical wire item at *at and advances *at past it. */
static int
val_read_item_at(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	struct wb_idb_value_item *item)
{
	unsigned char tag;
	uint64_t bits;
	uint32_t str_len;
	unsigned small_int;
	size_t pos;
	size_t index;
	int is_nan;
	int is_small;
	int has_wide;
	int error;

	/* Checks there is at least a leading tag byte. */
	if (*at >= length)
		return EINVAL;
	memset(item, 0, sizeof(*item));
	pos = *at;
	tag = bytes[pos];
	pos++;

	/* Single-byte printable ASCII strings occupy 0x20..0x7e. */
	if (tag >= WB_IDB_VAL_TAG_ASCII_MIN && tag <= WB_IDB_VAL_TAG_ASCII_MAX) {
		item->type = WB_IDB_ITEM_STRING;
		item->bytes = bytes + (*at);
		item->length = 1U;
		item->width = 1U;
		*at = pos;
		return 0;
	}

	/* Small non-negative integer numbers 0..127 occupy 0x80..0xff. */
	if (tag >= WB_IDB_VAL_TAG_INT_BASE) {
		item->type = WB_IDB_ITEM_NUMBER;
		item->number = (double)(tag - WB_IDB_VAL_TAG_INT_BASE);
		*at = pos;
		return 0;
	}

	/* Dispatches on the low tag bytes 0x00..0x07. */
	switch (tag) {
	case WB_IDB_VAL_TAG_UNDEFINED:
		item->type = WB_IDB_ITEM_UNDEFINED;
		*at = pos;
		return 0;

	case WB_IDB_VAL_TAG_NULL:
		item->type = WB_IDB_ITEM_NULL;
		*at = pos;
		return 0;

	case WB_IDB_VAL_TAG_FALSE:
		item->type = WB_IDB_ITEM_FALSE;
		*at = pos;
		return 0;

	case WB_IDB_VAL_TAG_TRUE:
		item->type = WB_IDB_ITEM_TRUE;
		*at = pos;
		return 0;

	case WB_IDB_VAL_TAG_NUMBER:
		if (length - pos < 8U)
			return EINVAL;
		bits = 0U;
		for (index = 0; index < 8U; index++)
			bits |= (uint64_t)bytes[pos + index] << (index * 8U);
		is_nan = val_double_is_nan(bits);
		if (is_nan && bits != VAL_DBL_CANON_NAN)
			return EINVAL;
		memcpy(&item->number, &bits, sizeof(bits));
		is_small = val_double_is_small_int(bits, item->number, &small_int);
		if (is_small)
			return EINVAL;
		item->type = WB_IDB_ITEM_NUMBER;
		*at = pos + 8U;
		return 0;

	case WB_IDB_VAL_TAG_STRING_1:
		error = val_leb128_decode(bytes, length, &pos, &str_len);
		if (error != 0)
			return error;
		if ((size_t)str_len > length - pos)
			return EINVAL;
		if (str_len == 1U &&
		    bytes[pos] >= WB_IDB_VAL_TAG_ASCII_MIN &&
		    bytes[pos] <= WB_IDB_VAL_TAG_ASCII_MAX)
			return EINVAL;
		item->type = WB_IDB_ITEM_STRING;
		item->bytes = bytes + pos;
		item->length = (size_t)str_len;
		item->width = 1U;
		*at = pos + (size_t)str_len;
		return 0;

	case WB_IDB_VAL_TAG_STRING_2:
		error = val_leb128_decode(bytes, length, &pos, &str_len);
		if (error != 0)
			return error;
		if ((size_t)str_len > (length - pos) / 2U)
			return EINVAL;
		has_wide = 0;
		for (index = 0; index < (size_t)str_len; index++) {
			if (bytes[pos + index * 2U + 1U] != 0U) {
				has_wide = 1;
				break;
			}
		}

		if (!has_wide)
			return EINVAL;
		item->type = WB_IDB_ITEM_STRING;
		item->bytes = bytes + pos;
		item->length = (size_t)str_len;
		item->width = 2U;
		*at = pos + (size_t)str_len * 2U;
		return 0;

	case WB_IDB_VAL_TAG_BYTES:
		error = val_leb128_decode(bytes, length, &pos, &str_len);
		if (error != 0)
			return error;
		if ((size_t)str_len > length - pos)
			return EINVAL;
		item->type = WB_IDB_ITEM_BYTES;
		item->bytes = bytes + pos;
		item->length = (size_t)str_len;
		item->width = 1U;
		*at = pos + (size_t)str_len;
		return 0;

	default:
		return EINVAL;
	}
}

/* Reads the bytes of the validated ArrayBuffer ('X' or 'Z') object that starts at pos. */
static void
val_read_buffer_bytes(
	const unsigned char *bytes,
	size_t length,
	size_t pos,
	struct wb_idb_value_item *item)
{
	size_t at;

	/* A resizable buffer's bytes follow the most it may grow to. */
	at = pos + 1U;
	if (bytes[pos] == 'Z')
		(void)val_read_item_at(bytes, length, &at, item);

	/* The bytes themselves. */
	(void)val_read_item_at(bytes, length, &at, item);
}

/* Reads and validates what follows an ArrayBuffer's letter ('X' or 'Z'), giving its length in bytes. */
static int
val_open_read_buffer_body(
	struct wb_idb_value_reader *reader,
	unsigned char tag,
	size_t *buf_length)
{
	struct wb_idb_value_item item;
	uint64_t most;
	int error;

	/* The most a resizable buffer may grow to. */
	most = VAL_SAFE_INT_MAX;
	if (tag == 'Z') {
		error = wb_idb_value_reader_next(reader, &item);
		if (error != 0)
			return error;
		error = val_item_as_uint(&item, VAL_BUFFER_BYTES_MAX, &most);
		if (error != 0)
			return error;
	}

	/* The bytes, which may not be longer than that. */
	error = wb_idb_value_reader_next(reader, &item);
	if (error != 0)
		return error;
	if (item.type != WB_IDB_ITEM_BYTES)
		return EINVAL;
	if ((uint64_t)item.length > most)
		return EINVAL;

	/* Succeeded: buf_length is the buffer's length. */
	*buf_length = item.length;
	return 0;
}

/* Reports whether a decoded item is a string matching an ASCII literal. */
static int
val_item_equals_ascii(
	const struct wb_idb_value_item *item,
	const char *ascii)
{
	size_t len;
	int differs;

	/* ASCII strings always have canonical width 1. */
	if (item->type != WB_IDB_ITEM_STRING || item->width != 1U)
		return 0;
	len = strlen(ascii);
	if (item->length != len)
		return 0;
	if (len != 0) {
		differs = memcmp(item->bytes, ascii, len);
		if (differs != 0)
			return 0;
	}

	/* Succeeded: the string matches ascii. */
	return 1;
}

/* Reports whether a UTF-16 path segment matches an ASCII literal. */
static int
val_segment_equals_ascii(
	const struct val_segment *segment,
	const char *ascii)
{
	size_t len;
	size_t index;

	/* Compares length first, then each UTF-16 code unit. */
	len = strlen(ascii);
	if (segment->length != len)
		return 0;
	for (index = 0; index < len; index++) {
		if (segment->units[index] != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}

	/* Succeeded: the segment matches ascii. */
	return 1;
}

/* Reports whether two UTF-16 path segments contain the same code units. */
static int
val_segments_equal(
	const struct val_segment *left,
	const struct val_segment *right)
{
	int cmp;

	/* Rejects differing lengths immediately. */
	if (left->length != right->length)
		return 0;

	/* Empty segments match without reading pointers. */
	if (left->length == 0)
		return 1;

	/* Compares raw UTF-16 code units. */
	cmp = memcmp(left->units, right->units, left->length * sizeof(uint16_t));
	if (cmp != 0)
		return 0;

	/* Succeeded: both segments have identical code units. */
	return 1;
}

/* Reports whether a UTF-16 path segment equals a decoded string item. */
static int
val_segment_equals_item(
	const struct val_segment *segment,
	const struct wb_idb_value_item *item)
{
	size_t index;
	uint16_t unit;

	/* Rejects mismatched lengths before scanning code units. */
	if (item->type != WB_IDB_ITEM_STRING || segment->length != item->length)
		return 0;
	for (index = 0; index < segment->length; index++) {
		unit = wb_idb_value_item_unit(item, index);
		if (segment->units[index] != unit)
			return 0;
	}

	/* Succeeded: every UTF-16 code unit matches. */
	return 1;
}

/* Extracts a non-negative integer within [0, limit] from a number item. */
static int
val_item_as_uint(
	const struct wb_idb_value_item *item,
	uint64_t limit,
	uint64_t *out)
{
	uint64_t bits;
	uint64_t whole;
	int finite;

	/* Refuses non-numbers, negative values (including -0.0), and non-finite values. */
	if (item->type != WB_IDB_ITEM_NUMBER)
		return EINVAL;
	memcpy(&bits, &item->number, sizeof(bits));
	if ((bits & VAL_DBL_SIGN_MASK) != 0U)
		return EINVAL;
	finite = val_double_is_finite(bits);
	if (!finite)
		return EINVAL;
	if (item->number > (double)limit || item->number > (double)VAL_SAFE_INT_MAX)
		return EINVAL;

	/* Requires an exact integer without fractional part. */
	whole = (uint64_t)item->number;
	if ((double)whole != item->number)
		return EINVAL;
	if (whole > limit)
		return EINVAL;
	*out = whole;

	/* Succeeded: whole holds the exact integer. */
	return 0;
}

/* Reports whether an item is a BigInt as its decimal string: 0, or -?[1-9][0-9]*. */
static int
val_valid_bigint_string(
	const struct wb_idb_value_item *item)
{
	size_t index;
	unsigned char ch;

	/* Must be a non-empty 1-byte string within the BigInt digit limit. */
	if (item->type != WB_IDB_ITEM_STRING || item->width != 1U)
		return 0;
	if (item->length == 0 || item->length > WB_IDB_VALUE_BIGINT_MAX)
		return 0;

	/* Allows one leading minus sign followed by at least one ASCII digit. */
	index = 0;
	if (item->bytes[0] == '-') {
		if (item->length < 2U)
			return 0;
		index = 1U;
	}

	/* A number has one spelling: no leading zero, and no minus before zero. */
	if (item->bytes[index] == '0' && (item->length > index + 1U || index != 0U))
		return 0;

	for (; index < item->length; index++) {
		ch = item->bytes[index];
		if (ch < '0' || ch > '9')
			return 0;
	}

	/* Succeeded: the BigInt decimal string is valid. */
	return 1;
}

/* Reports whether an item is a valid ECMAScript RegExp flags string. */
static int
val_valid_regexp_flags(
	const struct wb_idb_value_item *item)
{
	unsigned seen;
	unsigned bit;
	size_t index;
	unsigned char ch;

	/* Flags are ASCII letters from dgimsuvy, each at most once, without u+v. */
	if (item->type != WB_IDB_ITEM_STRING || item->width != 1U)
		return 0;
	seen = 0U;
	for (index = 0; index < item->length; index++) {
		ch = item->bytes[index];
		switch (ch) {
		case 'd':
			bit = 0x01U;
			break;
		case 'g':
			bit = 0x02U;
			break;
		case 'i':
			bit = 0x04U;
			break;
		case 'm':
			bit = 0x08U;
			break;
		case 's':
			bit = 0x10U;
			break;
		case 'u':
			bit = 0x20U;
			break;
		case 'v':
			bit = 0x40U;
			break;
		case 'y':
			bit = 0x80U;
			break;
		default:
			return 0;
		}

		if ((seen & bit) != 0U)
			return 0;
		seen |= bit;
	}

	if ((seen & 0x60U) == 0x60U)
		return 0;

	/* Succeeded: the flags string is valid. */
	return 1;
}

/* Returns the element size in bytes for a TypedArray view name, or 0 if unknown. */
static size_t
val_view_elem_size(
	const struct wb_idb_value_item *item)
{
	size_t index;
	int matches;

	/* Scans the twelve supported TypedArray view names. */
	for (index = 0; index < sizeof(val_views) / sizeof(val_views[0]); index++) {
		matches = val_item_equals_ascii(item, val_views[index].name);
		if (matches)
			return val_views[index].elem_size;
	}

	/* Not a supported TypedArray view name. */
	return 0U;
}

/* Reports whether a geometry interface name and coordinate count match the reader table. */
static int
val_geometry_valid(
	const struct wb_idb_value_item *item,
	uint64_t count)
{
	size_t index;
	int matches;

	/* Checks the seven supported geometry interfaces and their legal lengths. */
	for (index = 0; index < sizeof(val_geometries) / sizeof(val_geometries[0]); index++) {
		matches = val_item_equals_ascii(item, val_geometries[index].name);
		if (matches) {
			if (count == (uint64_t)val_geometries[index].count_a ||
			    count == (uint64_t)val_geometries[index].count_b)
				return 1;
			return 0;
		}
	}

	/* Unknown geometry interface name. */
	return 0;
}

/* Appends a new object span entry during wb_idb_value_open. */
static int
val_open_add_object(
	struct wb_idb_object_span **objects,
	size_t *count,
	size_t *capacity,
	uint32_t start,
	uint32_t *id_out)
{
	struct wb_idb_object_span *grown;
	size_t next_cap;

	/* Grows the object table geometrically when full. */
	if (*count == *capacity) {
		next_cap = *capacity * 2U;
		if (next_cap < VAL_INIT_CAPACITY)
			next_cap = VAL_INIT_CAPACITY;
		if (next_cap > ((size_t)-1) / sizeof(*grown))
			return ENOMEM;
		grown = realloc(*objects, next_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*objects = grown;
		*capacity = next_cap;
	}

	/* Records the object's starting byte offset and returns its index. */
	(*objects)[*count].start = start;
	(*objects)[*count].end = 0U;
	*id_out = (uint32_t)(*count);
	(*count)++;

	/* Succeeded: the object slot is allocated. */
	return 0;
}

/* Pushes one container frame onto the validator's heap stack. */
static int
val_open_push_frame(
	struct val_open_frame **stack,
	size_t *count,
	size_t *capacity,
	uint32_t object_id,
	uint32_t remaining,
	unsigned char kind)
{
	struct val_open_frame *grown;
	size_t next_cap;

	/* A reader follows the containers by recursion, so only so many may be open. */
	if (*count >= WB_IDB_VALUE_DEPTH_MAX)
		return E2BIG;

	/* Grows the frame stack geometrically when full. */
	if (*count == *capacity) {
		next_cap = *capacity * 2U;
		if (next_cap < VAL_INIT_CAPACITY)
			next_cap = VAL_INIT_CAPACITY;
		if (next_cap > ((size_t)-1) / sizeof(*grown))
			return ENOMEM;
		grown = realloc(*stack, next_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*stack = grown;
		*capacity = next_cap;
	}

	/* Appends the new container frame. */
	(*stack)[*count].object_id = object_id;
	(*stack)[*count].remaining = remaining;
	(*stack)[*count].kind = kind;
	(*count)++;

	/* Succeeded: the frame is pushed. */
	return 0;
}

/* Reports whether a tape letter is an array's, with other properties or without. */
static int
val_tag_is_array(
	unsigned char tag)
{
	/* The two letters of an array. */
	if (tag == 'a' || tag == 'A')
		return 1;

	/* Succeeded: it is no array. */
	return 0;
}

/* Reports whether a name is an array index as a property: the decimal form of 0 to 2^32 - 2. */
static int
val_name_is_array_index(
	const struct wb_idb_value_item *item)
{
	uint64_t value;
	size_t index;

	/* Digits are one byte each, and ten of them hold the largest index. */
	if (item->width != 1U || item->length == 0U || item->length > 10U)
		return 0;
	if (item->bytes[0] == '0' && item->length > 1U)
		return 0;
	value = 0U;
	for (index = 0; index < item->length; index++) {
		if (item->bytes[index] < '0' || item->bytes[index] > '9')
			return 0;
		value = value * 10U + (uint64_t)(item->bytes[index] - '0');
	}

	/* The largest 32-bit number is a length, not an index. */
	if (value >= UINT32_MAX)
		return 0;

	/* Succeeded: the name is an index. */
	return 1;
}

/* Orders property names by width, length and bytes. */
static int
val_name_compare(
	const void *left,
	const void *right)
{
	const struct val_name *a;
	const struct val_name *b;
	int cmp;

	/* The cheap differences come first. */
	a = (const struct val_name *)left;
	b = (const struct val_name *)right;
	if (a->width != b->width)
		return a->width < b->width ? -1 : 1;
	if (a->length != b->length)
		return a->length < b->length ? -1 : 1;

	/* Then the units themselves. */
	cmp = 0;
	if (a->length != 0U)
		cmp = memcmp(a->bytes, b->bytes, a->length * a->width);

	/* Succeeded: zero means one name. */
	return cmp;
}

/* Refuses a value in which an object holds two properties of one name. */
static int
val_open_check_names(
	const struct wb_idb_value *value)
{
	struct wb_idb_value_item item;
	struct val_name *names;
	struct val_name *grown;
	size_t capacity;
	size_t count;
	size_t object;
	size_t index;
	size_t at;
	unsigned char tag;
	int cmp;
	int error;

	names = NULL;
	capacity = 0;
	error = 0;
	for (object = 0; error == 0 && object < value->object_count; object++) {
		at = (size_t)value->objects[object].start;
		tag = value->bytes[at];
		if (tag != 'o' && tag != 'A')
			continue;

		/* A named array's names follow its elements. */
		at++;
		if (tag == 'A') {
			(void)val_read_item_at(value->bytes, value->length, &at, &item);
			count = (size_t)item.number;
			for (index = 0; index < count; index++)
				at = val_skip_node(value, at);
		}

		/* One property cannot repeat a name. */
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		count = (size_t)item.number;
		if (count < 2U)
			continue;

		/* Grows the table to the largest object met. */
		if (count > capacity) {
			grown = realloc(names, count * sizeof(*names));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}

			names = grown;
			capacity = count;
		}

		/* Collects the names, passing over each value. */
		for (index = 0; index < count; index++) {
			(void)val_read_item_at(value->bytes, value->length, &at, &item);
			names[index].bytes = item.bytes;
			names[index].length = item.length;
			names[index].width = item.width;
			at = val_skip_node(value, at);
		}

		/* Sorted, two names that are one stand together. */
		qsort(names, count, sizeof(*names), val_name_compare);
		for (index = 1U; index < count; index++) {
			cmp = val_name_compare(&names[index - 1U], &names[index]);
			if (cmp == 0) {
				error = EINVAL;
				break;
			}
		}
	}

	free(names);

	/* Succeeded or not: error says which. */
	return error;
}

/* Reads the count of an array's other properties: at least one, each a name and a value the bytes left can hold. */
static int
val_open_read_property_count(
	struct wb_idb_value_reader *reader,
	size_t min_bytes,
	uint32_t *count_out)
{
	struct wb_idb_value_item item;
	size_t remaining;
	uint64_t count;
	int error;

	/* An array with no other property is written as 'a'. */
	error = wb_idb_value_reader_next(reader, &item);
	if (error != 0)
		return error;
	error = val_item_as_uint(&item, (uint64_t)WB_IDB_VALUE_ITEMS_MAX, &count);
	if (error != 0)
		return error;
	if (count == 0U)
		return EINVAL;

	/* Each takes two items at least, beyond those already owed. */
	remaining = reader->length - reader->at;
	if (remaining < min_bytes ||
	    (size_t)count > remaining / 2U ||
	    (size_t)count * 2U > remaining - min_bytes)
		return EINVAL;
	*count_out = (uint32_t)count;

	/* Succeeded: count_out holds the count. */
	return 0;
}

/* Reads and validates the ArrayBuffer value ('X', 'Z' or 'r' to one of them) inside a 'V' or 'W' view. */
static int
val_open_read_buffer_ref(
	struct wb_idb_value_reader *reader,
	struct wb_idb_object_span **objects,
	size_t *object_count,
	size_t *object_cap,
	size_t *buf_length)
{
	struct wb_idb_value_item tag_item;
	struct wb_idb_value_item payload;
	size_t buf_start;
	uint64_t ref_id;
	uint32_t buf_id;
	unsigned char tag;
	int error;

	/* Reads the buffer tag, which may only be 'X', 'Z' or 'r'. */
	buf_start = reader->at;
	error = wb_idb_value_reader_next(reader, &tag_item);
	if (error != 0)
		return error;
	if (tag_item.type != WB_IDB_ITEM_STRING || tag_item.width != 1U || tag_item.length != 1U)
		return EINVAL;
	tag = tag_item.bytes[0];

	/* Handles an inline ArrayBuffer and assigns the next object number. */
	if (tag == 'X' || tag == 'Z') {
		error = val_open_add_object(objects, object_count, object_cap, (uint32_t)buf_start, &buf_id);
		if (error != 0)
			return error;
		error = val_open_read_buffer_body(reader, tag, buf_length);
		if (error != 0)
			return error;
		(*objects)[buf_id].end = (uint32_t)reader->at;
		return 0;
	}

	/* Handles a back-reference ('r') that must target an earlier ArrayBuffer object. */
	if (tag == 'r') {
		error = wb_idb_value_reader_next(reader, &payload);
		if (error != 0)
			return error;
		if (*object_count == 0)
			return EINVAL;
		error = val_item_as_uint(&payload, (uint64_t)(*object_count - 1U), &ref_id);
		if (error != 0)
			return error;
		tag = reader->bytes[(*objects)[ref_id].start];
		if (tag != 'X' && tag != 'Z')
			return EINVAL;
		val_read_buffer_bytes(reader->bytes, reader->length, (size_t)(*objects)[ref_id].start, &payload);
		*buf_length = payload.length;
		return 0;
	}

	/* Any other tag is invalid for a view's buffer. */
	return EINVAL;
}

/* Finds the object id whose span starts at byte offset pos via binary search. */
static int
val_find_object_id(
	const struct wb_idb_value *value,
	size_t pos,
	uint32_t *id_out)
{
	size_t low;
	size_t high;
	size_t mid;
	uint32_t target;

	/* Searches the strictly increasing object start table. */
	*id_out = 0U;
	low = 0;
	high = value->object_count;
	target = (uint32_t)pos;
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (value->objects[mid].start == target) {
			*id_out = (uint32_t)mid;
			return 1;
		}

		if (value->objects[mid].start < target)
			low = mid + 1U;
		else
			high = mid;
	}

	/* No object starts at pos. */
	return 0;
}

/* Reports whether a tape letter identifies a numbered object (non-primitive). */
static int
val_tag_is_object(
	unsigned char tag)
{
	/* Primitive and reference letters carry no object number. */
	switch (tag) {
	case 'u':
	case 'n':
	case 't':
	case 'f':
	case 'd':
	case 's':
	case 'i':
	case 'r':
	case 'h':
		return 0;

	default:
		return 1;
	}
}

/* Dereferences a 'r' back-reference at pos to its target object's byte offset. */
static size_t
val_resolve_ref(
	const struct wb_idb_value *value,
	size_t pos)
{
	struct wb_idb_value_item ref_item;
	size_t at;
	uint64_t ref_id;

	/* Leaves non-reference nodes untouched. */
	if (value->bytes[pos] != 'r')
		return pos;

	/* Reads the validated object number and returns the target's start offset. */
	at = pos + 1U;
	(void)val_read_item_at(value->bytes, value->length, &at, &ref_item);
	ref_id = (uint64_t)ref_item.number;

	/* Succeeded: returns the referenced object's start offset. */
	return (size_t)value->objects[ref_id].start;
}

/* Advances past one validated node starting at pos without recursion or allocation. */
static size_t
val_skip_node(
	const struct wb_idb_value *value,
	size_t pos)
{
	struct wb_idb_value_item payload;
	unsigned char tag;
	uint32_t obj_id;
	size_t at;
	int is_object;

	/* Jumps directly to the recorded end offset for any numbered object. */
	tag = value->bytes[pos];
	is_object = val_tag_is_object(tag);
	if (is_object) {
		(void)val_find_object_id(value, pos, &obj_id);
		return (size_t)value->objects[obj_id].end;
	}

	/* Single-item primitives occupy only their 1-byte tag. */
	if (tag == 'u' || tag == 'n' || tag == 't' || tag == 'f' || tag == 'h')
		return pos + 1U;

	/* Two-item primitives ('d', 's', 'i', 'r') skip their tag and one payload item. */
	at = pos + 1U;
	(void)val_read_item_at(value->bytes, value->length, &at, &payload);

	/* Succeeded: at points immediately after the skipped node. */
	return at;
}

/* Extracts the next dot-separated segment from path; cursor advances past the dot (or to path_length + 1 at end). */
static int
val_next_segment(
	const uint16_t *path,
	size_t path_length,
	size_t *cursor,
	struct val_segment *segment)
{
	size_t start;
	size_t end;

	/* Empty paths and exhausted cursors yield no further segments. */
	segment->units = NULL;
	segment->length = 0U;
	if (path_length == 0 || *cursor > path_length)
		return 0;

	/* Scans forward until U+002E ('.') or the end of the path. */
	start = *cursor;
	end = start;
	while (end < path_length && path[end] != (uint16_t)'.')
		end++;
	segment->units = path + start;
	segment->length = end - start;
	*cursor = end + 1U;

	/* Succeeded: segment holds the next name. */
	return 1;
}

/* Looks up one property name on a validated node (after resolving any 'r'). */
static int
val_lookup_node_property(
	const struct wb_idb_value *value,
	size_t node_pos,
	const struct val_segment *segment,
	struct val_eval_state *next)
{
	struct wb_idb_value_item item;
	struct wb_idb_value_item second;
	struct wb_idb_value_item third;
	struct wb_idb_value_item fourth;
	size_t pos;
	size_t at;
	size_t prop_pos;
	size_t found_pos;
	uint64_t count;
	uint64_t index;
	unsigned char tag;
	int found;
	int matches;

	/* Dereferences back-references before inspecting the target node. */
	memset(next, 0, sizeof(*next));
	pos = val_resolve_ref(value, node_pos);
	tag = value->bytes[pos];
	at = pos + 1U;

	/* Resolves built-in properties and the own properties of plain objects and arrays. */
	switch (tag) {
	case 's':
	case 'S':
		matches = val_segment_equals_ascii(segment, "length");
		if (!matches)
			return 0;
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		next->kind = VAL_EVAL_NUMBER;
		next->number = (double)item.length;
		return 1;

	case 'a':
		matches = val_segment_equals_ascii(segment, "length");
		if (!matches)
			return 0;
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		next->kind = VAL_EVAL_NUMBER;
		next->number = item.number;
		return 1;

	case 'A':
	case 'o':
		if (tag == 'A') {
			(void)val_read_item_at(value->bytes, value->length, &at, &item);
			matches = val_segment_equals_ascii(segment, "length");
			if (matches) {
				next->kind = VAL_EVAL_NUMBER;
				next->number = item.number;
				return 1;
			}

			/* The other names follow the elements. */
			count = (uint64_t)item.number;
			for (index = 0; index < count; index++)
				at = val_skip_node(value, at);
		}

		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		count = (uint64_t)item.number;
		found = 0;
		found_pos = 0;
		for (index = 0; index < count; index++) {
			(void)val_read_item_at(value->bytes, value->length, &at, &second);
			prop_pos = at;
			matches = val_segment_equals_item(segment, &second);
			if (matches) {
				found = 1;
				found_pos = prop_pos;
			}

			at = val_skip_node(value, prop_pos);
		}

		if (!found)
			return 0;
		next->kind = VAL_EVAL_NODE;
		next->pos = found_pos;
		return 1;

	case 'L':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		(void)val_read_item_at(value->bytes, value->length, &at, &second);
		matches = val_segment_equals_ascii(segment, "size");
		if (matches) {
			next->kind = VAL_EVAL_NUMBER;
			next->number = (double)second.length;
			return 1;
		}

		matches = val_segment_equals_ascii(segment, "type");
		if (matches) {
			next->kind = VAL_EVAL_STRING;
			next->str_bytes = item.bytes;
			next->str_length = item.length;
			next->str_width = item.width;
			return 1;
		}

		return 0;

	case 'F':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		(void)val_read_item_at(value->bytes, value->length, &at, &second);
		(void)val_read_item_at(value->bytes, value->length, &at, &third);
		(void)val_read_item_at(value->bytes, value->length, &at, &fourth);
		matches = val_segment_equals_ascii(segment, "size");
		if (matches) {
			next->kind = VAL_EVAL_NUMBER;
			next->number = (double)fourth.length;
			return 1;
		}

		matches = val_segment_equals_ascii(segment, "type");
		if (matches) {
			next->kind = VAL_EVAL_STRING;
			next->str_bytes = third.bytes;
			next->str_length = third.length;
			next->str_width = third.width;
			return 1;
		}

		matches = val_segment_equals_ascii(segment, "name");
		if (matches) {
			next->kind = VAL_EVAL_STRING;
			next->str_bytes = item.bytes;
			next->str_length = item.length;
			next->str_width = item.width;
			return 1;
		}

		matches = val_segment_equals_ascii(segment, "lastModified");
		if (matches) {
			next->kind = VAL_EVAL_NUMBER;
			next->number = second.number;
			return 1;
		}

		return 0;

	case 'E':
	case 'C':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		(void)val_read_item_at(value->bytes, value->length, &at, &second);

		/* The cause, when there is one, is the value that follows. */
		matches = val_segment_equals_ascii(segment, "cause");
		if (matches && tag == 'C') {
			next->kind = VAL_EVAL_NODE;
			next->pos = at;
			return 1;
		}

		matches = val_segment_equals_ascii(segment, "message");
		if (!matches)
			return 0;
		next->kind = VAL_EVAL_STRING;
		next->str_bytes = second.bytes;
		next->str_length = second.length;
		next->str_width = second.width;
		return 1;

	case 'R':
		matches = val_segment_equals_ascii(segment, "lastIndex");
		if (!matches)
			return 0;
		next->kind = VAL_EVAL_NUMBER;
		next->number = 0.0;
		return 1;

	default:
		return 0;
	}
}

/* Validates injected and finds the deepest existing object along its path P. */
static int
val_anchor_injected(
	const struct wb_idb_value *value,
	const struct wb_idb_injected *injected,
	struct val_inject_anchor *anchor)
{
	struct val_segment segment;
	struct val_eval_state next;
	size_t used;
	size_t cursor;
	size_t seg_start;
	size_t pos;
	uint32_t obj_id;
	int is_object;
	int has_segment;
	int found;
	int error;

	/* Validates the injected path and encoded key bytes first. */
	memset(anchor, 0, sizeof(*anchor));
	if (injected->path == NULL || injected->path_length == 0)
		return EINVAL;
	error = wb_idb_key_measure(injected->key, injected->key_length, 0, &used);
	if (error != 0 || used != injected->key_length)
		return EINVAL;
	if (injected->original_length != 0) {
		if (injected->original == NULL || injected->original_length != injected->key_length)
			return EINVAL;
		error = wb_idb_key_measure(injected->original, injected->original_length, 1, &used);
		if (error != 0 || used != injected->original_length)
			return EINVAL;
	}

	/* The root must be an object to anchor an injected key. */
	pos = val_resolve_ref(value, 1U);
	is_object = val_tag_is_object(value->bytes[pos]);
	if (!is_object)
		return EINVAL;

	/* Walks existing intermediate objects along P, stopping before the last segment or first gap. */
	cursor = 0;
	seg_start = 0;
	for (;;) {
		seg_start = cursor;
		has_segment = val_next_segment(injected->path, injected->path_length, &cursor, &segment);
		if (!has_segment)
			return EINVAL;
		if (cursor > injected->path_length)
			break;
		found = val_lookup_node_property(value, pos, &segment, &next);
		if (!found)
			break;
		if (next.kind != VAL_EVAL_NODE)
			return EINVAL;
		pos = val_resolve_ref(value, next.pos);
		is_object = val_tag_is_object(value->bytes[pos]);
		if (!is_object)
			return EINVAL;
	}

	/* Records the deepest existing object's id and where the virtual suffix begins. */
	(void)val_find_object_id(value, pos, &obj_id);
	anchor->active = 1;
	anchor->anchor_id = obj_id;
	anchor->path = injected->path;
	anchor->path_length = injected->path_length;
	anchor->rem_offset = seg_start;
	anchor->key = injected->key;
	anchor->key_length = injected->key_length;
	anchor->original = injected->original;
	anchor->original_length = injected->original_length;

	/* Succeeded: the virtual injection overlay is anchored. */
	return 0;
}

/* Computes .length on an encoded string or array key; returns 1 if defined, 0 otherwise. */
static int
val_key_length_property(
	const unsigned char *key,
	size_t key_length,
	double *length_out)
{
	size_t at;
	size_t elem_used;
	size_t count;
	unsigned char lead;

	/* String keys count UTF-16 code units up to the trailing 0x00. */
	if (key_length < 2U)
		return 0;
	if (key[0] == WB_IDB_KEY_TAG_STRING) {
		at = 1U;
		count = 0;
		while (at < key_length) {
			lead = key[at];
			if (lead == WB_IDB_KEY_TAG_END)
				break;
			if (lead <= 0x7fU)
				at++;
			else if (lead < 0xc0U)
				at += 2U;
			else
				at += 3U;
			count++;
		}

		*length_out = (double)count;
		return 1;
	}

	/* Array keys count top-level elements inside the outer 0x50..0x00 envelope. */
	if (key[0] == WB_IDB_KEY_TAG_ARRAY) {
		at = 1U;
		count = 0;
		while (at < key_length && key[at] != WB_IDB_KEY_TAG_END) {
			(void)wb_idb_key_measure(key + at, key_length - at, 1, &elem_used);
			at += elem_used;
			count++;
		}

		*length_out = (double)count;
		return 1;
	}

	/* Numbers, dates, and binary keys have no length property here. */
	return 0;
}

/* Evaluates one dot-separated key path against value with an optional injection overlay. */
static int
val_eval_single_path(
	const struct wb_idb_value *value,
	const uint16_t *path,
	size_t path_length,
	const struct val_inject_anchor *anchor,
	struct val_eval_state *state)
{
	struct val_segment segment;
	struct val_segment expected;
	struct val_eval_state next;
	size_t cursor;
	size_t rem_cursor;
	size_t pos;
	uint32_t obj_id;
	int is_object;
	int has_segment;
	int matches;
	int found;

	/* Starts at the root value; an empty path evaluates directly to the root. */
	memset(state, 0, sizeof(*state));
	state->kind = VAL_EVAL_NODE;
	state->pos = 1U;
	if (path_length == 0)
		return 1;

	/* Advances one dot-separated segment at a time. */
	cursor = 0;
	for (;;) {
		has_segment = val_next_segment(path, path_length, &cursor, &segment);
		if (!has_segment)
			break;

		/* Evaluates the segment against the current state kind. */
		switch (state->kind) {
		case VAL_EVAL_NODE:
			pos = val_resolve_ref(value, state->pos);
			is_object = val_tag_is_object(value->bytes[pos]);

			/* Redirects into the virtual injection chain when crossing the anchor object. */
			if (anchor != NULL && anchor->active && is_object) {
				(void)val_find_object_id(value, pos, &obj_id);
				if (obj_id == anchor->anchor_id) {
					rem_cursor = anchor->rem_offset;
					(void)val_next_segment(anchor->path, anchor->path_length, &rem_cursor, &expected);
					matches = val_segments_equal(&segment, &expected);
					if (matches) {
						if (rem_cursor > anchor->path_length) {
							state->kind = VAL_EVAL_INJECTED_KEY;
						} else {
							state->kind = VAL_EVAL_INJECTED_CHAIN;
							state->chain_offset = rem_cursor;
						}

						continue;
					}
				}
			}

			/* Otherwise resolves the property on the real node. */
			found = val_lookup_node_property(value, pos, &segment, &next);
			if (!found)
				return 0;
			*state = next;
			break;

		case VAL_EVAL_STRING:
			matches = val_segment_equals_ascii(&segment, "length");
			if (!matches)
				return 0;
			state->kind = VAL_EVAL_NUMBER;
			state->number = (double)state->str_length;
			break;

		case VAL_EVAL_NUMBER:
			return 0;

		case VAL_EVAL_INJECTED_CHAIN:
			rem_cursor = state->chain_offset;
			has_segment = val_next_segment(anchor->path, anchor->path_length, &rem_cursor, &expected);
			if (!has_segment)
				return 0;
			matches = val_segments_equal(&segment, &expected);
			if (!matches)
				return 0;
			if (rem_cursor > anchor->path_length)
				state->kind = VAL_EVAL_INJECTED_KEY;
			else
				state->chain_offset = rem_cursor;
			break;

		case VAL_EVAL_INJECTED_KEY:
			matches = val_segment_equals_ascii(&segment, "length");
			if (!matches)
				return 0;
			found = val_key_length_property(anchor->key, anchor->key_length, &state->number);
			if (!found)
				return 0;
			state->kind = VAL_EVAL_NUMBER;
			break;

		default:
			return 0;
		}
	}

	/* Succeeded: state holds the resolved target value. */
	return 1;
}

/* Replays an already-encoded key through writer so depth, size, and -0 limits apply uniformly. */
static int
val_write_encoded_key(
	const unsigned char *bytes,
	size_t length,
	int original,
	struct wb_idb_key_writer *writer,
	int *result)
{
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	int error;

	/* Streams tokens from the encoded key into writer. */
	wb_idb_key_reader_init(&reader, bytes, length, original);
	for (;;) {
		error = wb_idb_key_reader_next(&reader, &token);
		if (error != 0) {
			wb_idb_key_reader_release(&reader);
			if (error == ENOMEM)
				return error;
			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		if (token.kind == WB_IDB_KEY_DONE)
			break;

		/* Writes the current decoded token into writer. */
		switch (token.kind) {
		case WB_IDB_KEY_NUMBER:
			error = wb_idb_key_writer_number(writer, token.number);
			break;
		case WB_IDB_KEY_DATE:
			error = wb_idb_key_writer_date(writer, token.number);
			break;
		case WB_IDB_KEY_STRING:
			error = wb_idb_key_writer_string(writer, token.units, token.length);
			break;
		case WB_IDB_KEY_BINARY:
			error = wb_idb_key_writer_binary(writer, token.bytes, token.length);
			break;
		case WB_IDB_KEY_ARRAY_OPEN:
			error = wb_idb_key_writer_array_open(writer);
			break;
		case WB_IDB_KEY_ARRAY_CLOSE:
			error = wb_idb_key_writer_array_close(writer);
			break;
		default:
			error = EINVAL;
			break;
		}

		if (error != 0) {
			wb_idb_key_reader_release(&reader);
			if (error == ENOMEM)
				return error;
			*result = WB_IDB_KEY_INVALID;
			return 0;
		}
	}

	/* Releases the reader scratch buffers. */
	wb_idb_key_reader_release(&reader);
	*result = WB_IDB_KEY_FOUND;

	/* Succeeded: the encoded key has been written into writer. */
	return 0;
}

/* Encodes one non-array node ('d', 'D', 's', 'X', 'Z', 'V', 'W') into writer. */
static int
val_write_scalar_node(
	const struct wb_idb_value *value,
	size_t pos,
	struct wb_idb_key_writer *writer,
	int *result)
{
	struct wb_idb_value_item item;
	struct wb_idb_value_item second;
	struct wb_idb_value_item third;
	size_t at;
	size_t buf_pos;
	size_t elem_size;
	size_t byte_offset;
	size_t byte_length;
	unsigned char tag;
	int error;

	/* Encodes supported scalar and binary key types; rejects all others as INVALID. */
	tag = value->bytes[pos];
	at = pos + 1U;
	switch (tag) {
	case 'd':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		error = wb_idb_key_writer_number(writer, item.number);
		break;

	case 'D':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		error = wb_idb_key_writer_date(writer, item.number);
		break;

	case 's':
		(void)val_read_item_at(value->bytes, value->length, &at, &item);
		error = wb_idb_key_writer_string_raw(writer, item.bytes, item.length, item.width);
		break;

	case 'X':
	case 'Z':
		val_read_buffer_bytes(value->bytes, value->length, pos, &item);
		error = wb_idb_key_writer_binary(writer, item.bytes, item.length);
		break;

	case 'V':
	case 'W':
		elem_size = 1U;
		if (tag == 'V') {
			(void)val_read_item_at(value->bytes, value->length, &at, &item);
			elem_size = val_view_elem_size(&item);
		}

		buf_pos = val_resolve_ref(value, at);
		at = val_skip_node(value, at);
		(void)val_read_item_at(value->bytes, value->length, &at, &second);
		(void)val_read_item_at(value->bytes, value->length, &at, &third);
		val_read_buffer_bytes(value->bytes, value->length, buf_pos, &item);
		byte_offset = (size_t)(uint64_t)second.number;
		byte_length = (size_t)(uint64_t)third.number * elem_size;
		if (byte_length == 0)
			error = wb_idb_key_writer_binary(writer, NULL, 0U);
		else
			error = wb_idb_key_writer_binary(writer, item.bytes + byte_offset, byte_length);
		break;

	default:
		*result = WB_IDB_KEY_INVALID;
		return 0;
	}

	/* Propagates ENOMEM; treats NaN and size/depth overflows as INVALID keys. */
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		*result = WB_IDB_KEY_INVALID;
		return 0;
	}

	*result = WB_IDB_KEY_FOUND;

	/* Succeeded: the scalar key has been emitted. */
	return 0;
}

/* Converts a node (including nested arrays with cycle and hole detection) into writer. */
static int
val_write_node_key(
	const struct wb_idb_value *value,
	size_t pos,
	struct wb_idb_key_writer *writer,
	int *result)
{
	struct val_key_frame frames[WB_IDB_KEY_DEPTH_MAX];
	struct wb_idb_value_item len_item;
	size_t frame_count;
	size_t target;
	size_t elem_pos;
	size_t after_pos;
	size_t at;
	size_t ancestor;
	uint32_t obj_id;
	int is_array;
	int error;

	/* Handles non-array values without entering the array stack loop. */
	target = val_resolve_ref(value, pos);
	is_array = val_tag_is_array(value->bytes[target]);
	if (!is_array) {
		error = val_write_scalar_node(value, target, writer, result);
		if (error != 0)
			return error;
		return 0;
	}

	/* Opens the outermost array onto the fixed-depth stack. */
	if (writer->depth >= WB_IDB_KEY_DEPTH_MAX) {
		*result = WB_IDB_KEY_INVALID;
		return 0;
	}

	error = wb_idb_key_writer_array_open(writer);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		*result = WB_IDB_KEY_INVALID;
		return 0;
	}

	(void)val_find_object_id(value, target, &obj_id);
	at = target + 1U;
	(void)val_read_item_at(value->bytes, value->length, &at, &len_item);
	frames[0].object_id = obj_id;
	frames[0].next_pos = at;
	frames[0].remaining = (uint32_t)(uint64_t)len_item.number;
	frame_count = 1U;

	/* Iteratively encodes all nested array elements, rejecting holes and ancestor cycles. */
	while (frame_count > 0) {
		if (frames[frame_count - 1U].remaining == 0U) {
			error = wb_idb_key_writer_array_close(writer);
			if (error == ENOMEM)
				return error;
			if (error != 0) {
				*result = WB_IDB_KEY_INVALID;
				return 0;
			}

			frame_count--;
			continue;
		}

		/* Advances the parent array cursor past the current element first. */
		elem_pos = frames[frame_count - 1U].next_pos;
		after_pos = val_skip_node(value, elem_pos);
		frames[frame_count - 1U].next_pos = after_pos;
		frames[frame_count - 1U].remaining--;

		/* Resolves back-references and rejects sparse holes immediately. */
		target = val_resolve_ref(value, elem_pos);
		if (value->bytes[target] == 'h') {
			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		/* Opens a nested array after checking active ancestors for a cycle. */
		is_array = val_tag_is_array(value->bytes[target]);
		if (is_array) {
			(void)val_find_object_id(value, target, &obj_id);
			for (ancestor = 0; ancestor < frame_count; ancestor++) {
				if (frames[ancestor].object_id == obj_id) {
					*result = WB_IDB_KEY_INVALID;
					return 0;
				}
			}

			if (frame_count >= WB_IDB_KEY_DEPTH_MAX || writer->depth >= WB_IDB_KEY_DEPTH_MAX) {
				*result = WB_IDB_KEY_INVALID;
				return 0;
			}

			error = wb_idb_key_writer_array_open(writer);
			if (error == ENOMEM)
				return error;
			if (error != 0) {
				*result = WB_IDB_KEY_INVALID;
				return 0;
			}

			at = target + 1U;
			(void)val_read_item_at(value->bytes, value->length, &at, &len_item);
			frames[frame_count].object_id = obj_id;
			frames[frame_count].next_pos = at;
			frames[frame_count].remaining = (uint32_t)(uint64_t)len_item.number;
			frame_count++;
			continue;
		}

		/* Encodes a scalar element inside the current array. */
		error = val_write_scalar_node(value, target, writer, result);
		if (error != 0)
			return error;
		if (*result != WB_IDB_KEY_FOUND)
			return 0;
	}

	*result = WB_IDB_KEY_FOUND;

	/* Succeeded: the full array key has been emitted. */
	return 0;
}

/* Converts an evaluated key-path state into writer. */
static int
val_write_eval_key(
	const struct wb_idb_value *value,
	const struct val_eval_state *state,
	const struct val_inject_anchor *anchor,
	struct wb_idb_key_writer *writer,
	int *result)
{
	const unsigned char *key_bytes;
	size_t key_length;
	int is_original;
	int error;

	/* Dispatches based on the kind of evaluated value. */
	switch (state->kind) {
	case VAL_EVAL_NODE:
		error = val_write_node_key(value, state->pos, writer, result);
		if (error != 0)
			return error;
		return 0;

	case VAL_EVAL_NUMBER:
		error = wb_idb_key_writer_number(writer, state->number);
		if (error == ENOMEM)
			return error;
		if (error != 0) {
			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		*result = WB_IDB_KEY_FOUND;
		return 0;

	case VAL_EVAL_STRING:
		error = wb_idb_key_writer_string_raw(writer, state->str_bytes, state->str_length, state->str_width);
		if (error == ENOMEM)
			return error;
		if (error != 0) {
			*result = WB_IDB_KEY_INVALID;
			return 0;
		}

		*result = WB_IDB_KEY_FOUND;
		return 0;

	case VAL_EVAL_INJECTED_CHAIN:
		/* Intermediate virtual objects are plain objects and cannot be keys. */
		*result = WB_IDB_KEY_INVALID;
		return 0;

	case VAL_EVAL_INJECTED_KEY:
		key_bytes = anchor->key;
		key_length = anchor->key_length;
		is_original = 0;
		if (anchor->original != NULL && anchor->original_length != 0) {
			key_bytes = anchor->original;
			key_length = anchor->original_length;
			is_original = 1;
		}

		error = val_write_encoded_key(key_bytes, key_length, is_original, writer, result);
		if (error != 0)
			return error;
		return 0;

	default:
		*result = WB_IDB_KEY_INVALID;
		return 0;
	}
}

/* Moves a finished key writer into list; leaves writer cleared on success. */
static int
val_key_list_push(
	struct wb_idb_key_list *list,
	struct wb_idb_key_writer *writer)
{
	struct wb_idb_key_writer *grown;
	size_t next_cap;

	/* Grows the key list array when full. */
	if (list->count == list->capacity) {
		next_cap = list->capacity * 2U;
		if (next_cap < 4U)
			next_cap = 4U;
		if (next_cap > ((size_t)-1) / sizeof(*grown))
			return ENOMEM;
		grown = realloc(list->items, next_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->items = grown;
		list->capacity = next_cap;
	}

	/* Transfers ownership of writer's buffers into the list slot. */
	list->items[list->count] = *writer;
	list->count++;
	wb_idb_key_writer_begin(writer);

	/* Succeeded: the key has been appended to list. */
	return 0;
}

/* Comparator for qsort ordering multiEntry keys by encoded key bytes, then original index. */
static int
val_multi_compare(
	const void *left,
	const void *right)
{
	const struct val_multi_entry *a;
	const struct val_multi_entry *b;
	int cmp;

	/* Orders by comparison key bytes first. */
	a = (const struct val_multi_entry *)left;
	b = (const struct val_multi_entry *)right;
	cmp = wb_idb_key_compare(a->writer.key.data, a->writer.key.length, b->writer.key.data, b->writer.key.length);
	if (cmp != 0)
		return cmp;

	/* Breaks ties by first-seen order so deduplication retains the first occurrence. */
	if (a->order < b->order)
		return -1;
	if (a->order > b->order)
		return 1;

	/* Equal entries. */
	return 0;
}

/* Empties a begun writer for its next key; its buffers keep their storage. */
static void
val_multi_writer_reset(
	struct wb_idb_key_writer *writer)
{
	/* Drops the bytes of the last key. */
	wb_buffer_clear(&writer->key);
	wb_buffer_clear(&writer->original);

	/* Returns to the state of a writer that holds no value. */
	writer->minus_zero = 0;
	writer->depth = 0;
	writer->has_root = 0;
	writer->ended = 0;
	writer->failed = 0;
}

/* Copies the finished key of writer into kept, which then owns bytes of its own. */
static int
val_multi_keep(
	const struct wb_idb_key_writer *writer,
	struct wb_idb_key_writer *kept)
{
	int error;

	/* Takes the state of the finished key, with buffers that hold nothing yet. */
	*kept = *writer;
	wb_buffer_init(&kept->key);
	wb_buffer_init(&kept->original);

	/* Copies the comparison bytes. */
	error = wb_buffer_append(&kept->key, writer->key.data, writer->key.length);
	if (error != 0)
		return error;

	/* Copies the bytes that keep -0, which only a key holding one has. */
	if (writer->minus_zero) {
		error = wb_buffer_append(&kept->original, writer->original.data, writer->original.length);
		if (error != 0) {
			wb_idb_key_writer_release(kept);
			return error;
		}
	}

	/* Succeeded: kept is the same key as writer's. */
	return 0;
}

/*
 * Sorts the gathered keys and drops every repeat, keeping of each run the one
 * the array held first.  Gives the number of keys left and, in held, the bytes
 * they hold.
 */
static size_t
val_multi_compact(
	struct val_multi_entry *entries,
	size_t entry_count,
	size_t *held)
{
	size_t index;
	size_t count;
	int cmp;

	/* Puts equal keys next to each other, the first of them leading. */
	qsort(entries, entry_count, sizeof(*entries), val_multi_compare);

	/* Moves the leader of each run down and releases those behind it. */
	count = 0;
	*held = 0;
	for (index = 0; index < entry_count; index++) {
		if (count > 0) {
			cmp = wb_idb_key_compare(entries[count - 1U].writer.key.data,
						 entries[count - 1U].writer.key.length,
						 entries[index].writer.key.data,
						 entries[index].writer.key.length);
			if (cmp == 0) {
				wb_idb_key_writer_release(&entries[index].writer);
				continue;
			}
		}

		entries[count] = entries[index];
		*held += sizeof(*entries) + entries[count].writer.key.capacity + entries[count].writer.original.capacity;
		count++;
	}

	/* Succeeded: the keys left are distinct and in key order. */
	return count;
}

/*
 * Extracts the sorted, unique multiEntry keys of an array: the array node at
 * array_pos, or, when anchor is given, the anchor's injected array key.
 *
 * A hole refuses a real array.  An element naming an object that an earlier
 * element already named is passed over: its key is gathered already, or it is
 * no key.  Without that, a few bytes of references to one large buffer would
 * cost a whole key each.
 *
 * Different objects can still give equal keys, so the repeats are also dropped
 * on the way, whenever what is gathered has passed twice what was left the time
 * before.
 */
static int
val_extract_multi(
	const struct wb_idb_value *value,
	size_t array_pos,
	const struct val_inject_anchor *anchor,
	struct wb_idb_key_list *out,
	int *result)
{
	struct wb_idb_value_item len_item;
	struct val_multi_entry *entries;
	struct val_multi_entry *grown;
	struct wb_idb_key_writer writer;
	struct wb_idb_key_writer kept;
	const unsigned char *source;
	unsigned char *seen;
	unsigned char seen_bit;
	size_t source_length;
	size_t source_at;
	size_t used;
	size_t at;
	size_t element;
	size_t target;
	size_t count;
	size_t order;
	size_t entry_count;
	size_t entry_cap;
	size_t next_cap;
	size_t index;
	size_t held;
	size_t held_distinct;
	uint32_t obj_id;
	int is_original;
	int is_object;
	int key_status;
	int cmp;
	int error;

	source = NULL;
	source_length = 0;
	source_at = 0;
	is_original = 0;
	at = 0;
	count = 0;
	seen = NULL;
	if (anchor != NULL) {
		/* Takes the original bytes when there are any, so that -0 survives the splitting. */
		source = anchor->key;
		source_length = anchor->key_length;
		if (anchor->original != NULL && anchor->original_length != 0) {
			source = anchor->original;
			source_length = anchor->original_length;
			is_original = 1;
		}

		/* The elements lie inside the outer 0x50..0x00 envelope. */
		source_at = 1U;
	} else {
		/* Reads the array length and looks for holes before allocating. */
		at = array_pos + 1U;
		(void)val_read_item_at(value->bytes, value->length, &at, &len_item);
		count = (size_t)len_item.number;
		element = at;
		for (index = 0; index < count; index++) {
			if (value->bytes[element] == 'h') {
				*result = WB_IDB_KEY_INVALID;
				return 0;
			}

			element = val_skip_node(value, element);
		}

		/* One bit a numbered object: which of them an element has named. */
		seen = calloc(value->object_count / 8U + 1U, 1U);
		if (seen == NULL)
			return ENOMEM;
	}

	/* Converts every keyable element, all in one writer, and ignores elements that are not valid keys. */
	entries = NULL;
	entry_count = 0;
	entry_cap = 0;
	held = 0;
	held_distinct = 0;
	wb_idb_key_writer_begin(&writer);
	for (order = 0; ; order++) {
		if (anchor != NULL) {
			/* Stops at the end of the injected array. */
			if (source_at >= source_length || source[source_at] == WB_IDB_KEY_TAG_END)
				break;

			/* Converts the next element of the injected array. */
			error = wb_idb_key_measure(source + source_at, source_length - source_at, is_original, &used);
			if (error != 0)
				goto fail;
			val_multi_writer_reset(&writer);
			error = val_write_encoded_key(source + source_at, used, is_original, &writer, &key_status);
			source_at += used;
		} else {
			/* Stops after the last element. */
			if (order == count)
				break;
			element = at;
			at = val_skip_node(value, at);

			/* An object is converted the first time it is named only. */
			target = val_resolve_ref(value, element);
			is_object = val_tag_is_object(value->bytes[target]);
			if (is_object) {
				(void)val_find_object_id(value, target, &obj_id);
				seen_bit = (unsigned char)(1U << (obj_id % 8U));
				if ((seen[obj_id / 8U] & seen_bit) != 0U)
					continue;
				seen[obj_id / 8U] = (unsigned char)(seen[obj_id / 8U] | seen_bit);
			}

			/* Converts the element. */
			val_multi_writer_reset(&writer);
			error = val_write_node_key(value, element, &writer, &key_status);
		}

		if (error != 0)
			goto fail;
		if (key_status != WB_IDB_KEY_FOUND)
			continue;

		error = wb_idb_key_writer_end(&writer);
		if (error != 0)
			goto fail;

		/* Keeps the key with its place in the array. */
		if (entry_count == entry_cap) {
			next_cap = entry_cap * 2U;
			if (next_cap < 8U)
				next_cap = 8U;
			if (next_cap > ((size_t)-1) / sizeof(*grown)) {
				error = ENOMEM;
				goto fail;
			}

			grown = realloc(entries, next_cap * sizeof(*grown));
			if (grown == NULL) {
				error = ENOMEM;
				goto fail;
			}

			entries = grown;
			entry_cap = next_cap;
		}

		/* Copies the key out of the writer, which the next element uses again. */
		error = val_multi_keep(&writer, &kept);
		if (error != 0)
			goto fail;
		entries[entry_count].writer = kept;
		entries[entry_count].order = order;
		entry_count++;

		/* Drops the repeats once they may make up most of what is gathered. */
		held += sizeof(*entries) + kept.key.capacity + kept.original.capacity;
		if (held > held_distinct * 2U + VAL_MULTI_HELD_SLACK) {
			entry_count = val_multi_compact(entries, entry_count, &held);
			held_distinct = held;
		}
	}

	/* Frees the memory the keys were made in. */
	wb_idb_key_writer_release(&writer);

	/* Sorts keys into canonical key order, and keeps the first of each run of equal ones. */
	if (entry_count > 1U)
		qsort(entries, entry_count, sizeof(*entries), val_multi_compare);
	for (index = 0; index < entry_count; index++) {
		if (out->count > 0) {
			cmp = wb_idb_key_compare(out->items[out->count - 1U].key.data,
						 out->items[out->count - 1U].key.length,
						 entries[index].writer.key.data,
						 entries[index].writer.key.length);
			if (cmp == 0) {
				wb_idb_key_writer_release(&entries[index].writer);
				continue;
			}
		}

		error = val_key_list_push(out, &entries[index].writer);
		if (error != 0) {
			for (; index < entry_count; index++)
				wb_idb_key_writer_release(&entries[index].writer);
			free(entries);
			free(seen);
			return error;
		}
	}

	free(entries);
	free(seen);
	*result = WB_IDB_KEY_FOUND;

	/* Succeeded: out holds the sorted, unique multiEntry keys. */
	return 0;

fail:
	wb_idb_key_writer_release(&writer);
	for (index = 0; index < entry_count; index++)
		wb_idb_key_writer_release(&entries[index].writer);
	free(entries);
	free(seen);
	return error;
}
