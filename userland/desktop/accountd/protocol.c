/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writes, reads and checks the frames of the account daemon's protocol.
 *
 * Every byte that arrives is checked against a length before it is read, and
 * acp_check refuses a frame whose items do not have the types, the limits and
 * the set the operation takes.  Unknown tags and unknown operations pass, so
 * that a receiver can answer or ignore them itself.  Nothing here allocates
 * memory or holds state that outlives a call.
 */

#include "protocol.h"

#include <errno.h>
#include <string.h>

/* The bit that stands for a tag in the sets of tags below. */
#define ACP_BIT(tag)		((uint32_t)1 << (tag))

/* The largest value a u32 item without a narrower range may hold. */
#define ACP_U32_ANY		0xffffffffU

/* The size of the body of the largest frame. */
#define ACP_BODY_MAX		(ACP_FRAME_MAX - ACP_HEADER_SIZE)

/* The number of the last tag the protocol knows. */
#define ACP_TAG_LAST		ACP_TAG_CREATED

/* What the content of a tag is. */
enum acp_kind {
	ACP_KIND_NONE,
	ACP_KIND_U32,
	ACP_KIND_U64,
	ACP_KIND_ID,
	ACP_KIND_TEXT,
	ACP_KIND_BYTES,
	ACP_KIND_NESTED
};

/*
 * What one known tag may hold: the kind of its content, and the range of its
 * value (a u32) or of its length (a text or bytes).
 */
struct acp_rule {
	enum acp_kind kind;
	uint32_t minimum;
	uint32_t maximum;
};

/*
 * The items one operation takes: those that must be there and those that may
 * be.  A known tag in neither set makes the frame malformed.
 */
struct acp_operation {
	uint16_t op;
	uint32_t required;
	uint32_t optional;
};

/*
 * What the check has seen in one frame body or one nested account: the known
 * tags present, and the values the operation's rules look at.
 */
struct acp_seen {
	uint32_t present;
	uint32_t result;
	uint32_t error;
	uint32_t uses;
	uint32_t password;
	size_t secret_length;
	unsigned accounts;
};

/*
 * The rule of each known tag, indexed by the tag's number.  It is constant.
 */
static const struct acp_rule tag_rules[ACP_TAG_LAST + 1] = {
	{ ACP_KIND_NONE, 0, 0 },					/* 0: no tag */
	{ ACP_KIND_U32, 0, ACP_U32_ANY },				/* RESULT */
	{ ACP_KIND_ID, ACP_ID_LEN, ACP_ID_LEN },			/* ID */
	{ ACP_KIND_U32, ACP_SERVICE_MIN, ACP_SERVICE_MAX },		/* SERVICE */
	{ ACP_KIND_U32, 0, ACP_USES_MASK },				/* USES */
	{ ACP_KIND_U32, 0, ACP_USES_MASK },				/* OFFERED */
	{ ACP_KIND_U32, 0, ACP_U32_ANY },				/* STATE */
	{ ACP_KIND_TEXT, 0, ACP_ADDRESS_MAX },				/* ADDRESS */
	{ ACP_KIND_TEXT, 0, ACP_NAME_MAX },				/* NAME */
	{ ACP_KIND_U64, 0, 0 },						/* USED */
	{ ACP_KIND_BYTES, 0, ACP_SECRET_MAX },				/* SECRET */
	{ ACP_KIND_U32, 0, 1 },						/* PASSWORD */
	{ ACP_KIND_TEXT, 0, ACP_USER_MAX },				/* USER */
	{ ACP_KIND_U64, 0, 0 },						/* SERIAL */
	{ ACP_KIND_U32, 0, ACP_U32_ANY },				/* VALID */
	{ ACP_KIND_U32, ACP_RETRY_AFTER_MIN, ACP_RETRY_AFTER_MAX },	/* RETRY_AFTER */
	{ ACP_KIND_TEXT, 1, ACP_URL_MAX },				/* URL */
	{ ACP_KIND_TEXT, 0, ACP_DETAIL_MAX },				/* DETAIL */
	{ ACP_KIND_TEXT, 0, ACP_PAGE_MAX },				/* PAGE */
	{ ACP_KIND_TEXT, 1, ACP_LABEL_MAX },				/* LABEL */
	{ ACP_KIND_U32, 0, ACP_U32_ANY },				/* ERRNO */
	{ ACP_KIND_TEXT, 0, ACP_REFRESH_MAX },				/* REFRESH */
	{ ACP_KIND_TEXT, 0, ACP_SCOPES_MAX },				/* SCOPES */
	{ ACP_KIND_TEXT, 0, ACP_CLAIMS_MAX },				/* CLAIMS */
	{ ACP_KIND_TEXT, 0, ACP_SUBJECT_MAX },				/* SUBJECT */
	{ ACP_KIND_U32, 0, ACP_U32_ANY },				/* SERVICES */
	{ ACP_KIND_NESTED, 0, ACP_BODY_MAX },				/* ACCOUNT */
	{ ACP_KIND_TEXT, 0, ACP_ADMIN_URL_MAX },			/* ADMIN_URL */
	{ ACP_KIND_U32, 0, 1 },						/* FORGET */
	{ ACP_KIND_U64, 0, 0 }						/* CREATED */
};

/*
 * The items of each operation the protocol knows.  It is constant.  The
 * answer to SECRET_LOAD shares its number with the answer to TOKEN and has
 * its own row below.
 */
static const struct acp_operation operations[] = {
	{ ACP_OP_LIST, 0, ACP_BIT(ACP_TAG_USES) },
	{ ACP_OP_TOKEN, ACP_BIT(ACP_TAG_ID) | ACP_BIT(ACP_TAG_USES), ACP_BIT(ACP_TAG_SERIAL) },
	{ ACP_OP_SIGN_IN, ACP_BIT(ACP_TAG_SERVICE) | ACP_BIT(ACP_TAG_USES),
	  ACP_BIT(ACP_TAG_ID) | ACP_BIT(ACP_TAG_PAGE) | ACP_BIT(ACP_TAG_ADDRESS) | ACP_BIT(ACP_TAG_SECRET) },
	{ ACP_OP_CANCEL, 0, 0 },
	{ ACP_OP_SET_USES, ACP_BIT(ACP_TAG_ID) | ACP_BIT(ACP_TAG_USES), 0 },
	{ ACP_OP_REMOVE, ACP_BIT(ACP_TAG_ID), 0 },
	{ ACP_OP_SECRET_SAVE, ACP_BIT(ACP_TAG_LABEL) | ACP_BIT(ACP_TAG_SECRET), 0 },
	{ ACP_OP_SECRET_LOAD, ACP_BIT(ACP_TAG_LABEL), 0 },
	{ ACP_OP_SECRET_ERASE, ACP_BIT(ACP_TAG_LABEL), 0 },
	{ ACP_OP_ACCOUNTS, ACP_BIT(ACP_TAG_RESULT) | ACP_BIT(ACP_TAG_SERVICES), ACP_BIT(ACP_TAG_ACCOUNT) },
	{ ACP_OP_SECRET,
	  ACP_BIT(ACP_TAG_RESULT) | ACP_BIT(ACP_TAG_SECRET) | ACP_BIT(ACP_TAG_PASSWORD) | ACP_BIT(ACP_TAG_SERIAL) | ACP_BIT(ACP_TAG_VALID),
	  ACP_BIT(ACP_TAG_USER) },
	{ ACP_OP_OPEN, ACP_BIT(ACP_TAG_URL), ACP_BIT(ACP_TAG_ADMIN_URL) },
	{ ACP_OP_END, ACP_BIT(ACP_TAG_RESULT),
	  ACP_BIT(ACP_TAG_ERRNO) | ACP_BIT(ACP_TAG_ID) | ACP_BIT(ACP_TAG_DETAIL) | ACP_BIT(ACP_TAG_RETRY_AFTER) | ACP_BIT(ACP_TAG_ADMIN_URL) },
	{ ACP_OP_CHANGED, 0, 0 },
	{ ACP_OP_JOB_REFRESH, ACP_BIT(ACP_TAG_SERVICE) | ACP_BIT(ACP_TAG_REFRESH) | ACP_BIT(ACP_TAG_SCOPES), 0 },
	{ ACP_OP_JOB_SIGN_IN, ACP_BIT(ACP_TAG_SERVICE) | ACP_BIT(ACP_TAG_USES),
	  ACP_BIT(ACP_TAG_PAGE) | ACP_BIT(ACP_TAG_SUBJECT) | ACP_BIT(ACP_TAG_ADDRESS) | ACP_BIT(ACP_TAG_CLAIMS) },
	{ ACP_OP_JOB_PASSWORD, ACP_BIT(ACP_TAG_ADDRESS) | ACP_BIT(ACP_TAG_SECRET), 0 },
	{ ACP_OP_JOB_OPEN, ACP_BIT(ACP_TAG_URL), ACP_BIT(ACP_TAG_ADMIN_URL) },
	{ ACP_OP_JOB_RESULT, ACP_BIT(ACP_TAG_RESULT),
	  ACP_BIT(ACP_TAG_SECRET) | ACP_BIT(ACP_TAG_VALID) | ACP_BIT(ACP_TAG_REFRESH) | ACP_BIT(ACP_TAG_SCOPES) |
	  ACP_BIT(ACP_TAG_USES) | ACP_BIT(ACP_TAG_SUBJECT) | ACP_BIT(ACP_TAG_ADDRESS) | ACP_BIT(ACP_TAG_NAME) |
	  ACP_BIT(ACP_TAG_USER) | ACP_BIT(ACP_TAG_CLAIMS) | ACP_BIT(ACP_TAG_DETAIL) | ACP_BIT(ACP_TAG_RETRY_AFTER) |
	  ACP_BIT(ACP_TAG_ADMIN_URL) | ACP_BIT(ACP_TAG_FORGET) }
};

/*
 * The items of the answer to SECRET_LOAD, told from the answer to TOKEN by
 * the ERRNO it carries.
 */
static const struct acp_operation loaded_secret = {
	ACP_OP_SECRET, ACP_BIT(ACP_TAG_ERRNO) | ACP_BIT(ACP_TAG_SECRET), 0
};

/*
 * The items of one account inside ACCOUNTS: all of them are there.  The op
 * number is not used.
 */
static const struct acp_operation account_items = {
	0,
	ACP_BIT(ACP_TAG_ID) | ACP_BIT(ACP_TAG_SERVICE) | ACP_BIT(ACP_TAG_USES) | ACP_BIT(ACP_TAG_OFFERED) |
	ACP_BIT(ACP_TAG_STATE) | ACP_BIT(ACP_TAG_ADDRESS) | ACP_BIT(ACP_TAG_NAME) | ACP_BIT(ACP_TAG_USED),
	0
};

static void put16(unsigned char *bytes, uint16_t value);
static void put32(unsigned char *bytes, uint32_t value);
static uint16_t get16(const unsigned char *bytes);
static uint32_t get32(const unsigned char *bytes);
static void write_item(struct acp_writer *writer, uint16_t tag, const void *data, size_t size);
static int check_utf8(const unsigned char *data, size_t length);
static int check_id(const unsigned char *data, size_t length);
static int check_value(const struct acp_item *item, const struct acp_rule *rule, struct acp_seen *seen);
static int check_account(const void *body, size_t length);
static int check_items(const void *body, size_t length, int inside, struct acp_seen *seen);
static int check_set(const struct acp_operation *operation, const struct acp_seen *seen);
static int check_values(uint16_t op, const struct acp_seen *seen);

/*
 * Starts a frame in the caller's buffer.
 *
 * The length in the header is filled by acp_end.  A buffer too small for the
 * header, or for what is put after it, makes acp_end report 0; nothing is
 * written past the buffer or past the largest frame.
 */
void
acp_begin(
	struct acp_writer *writer,
	void *buffer,
	size_t size,
	uint16_t op,
	uint32_t request)
{
	/* Takes the buffer, no further than one frame may reach. */
	writer->bytes = buffer;
	writer->size = size;
	writer->length = 0;
	writer->failed = 0;
	writer->nested = 0;
	if (writer->size > ACP_FRAME_MAX)
		writer->size = ACP_FRAME_MAX;

	/* Refuses a buffer that cannot hold even the header. */
	if (writer->size < ACP_HEADER_SIZE) {
		writer->failed = 1;
		return;
	}

	/* Writes the header, with the length left for acp_end. */
	put32(writer->bytes, 0);
	put16(writer->bytes + 4, op);
	put16(writer->bytes + 6, ACP_VERSION);
	put32(writer->bytes + 8, request);
	writer->length = ACP_HEADER_SIZE;
}

/*
 * Appends a 32-bit number as an item.
 */
void
acp_put_u32(
	struct acp_writer *writer,
	uint16_t tag,
	uint32_t value)
{
	unsigned char bytes[4];

	/* Encodes the number little endian and appends it. */
	put32(bytes, value);
	write_item(writer, tag, bytes, sizeof(bytes));
}

/*
 * Appends a 64-bit number as an item.
 */
void
acp_put_u64(
	struct acp_writer *writer,
	uint16_t tag,
	uint64_t value)
{
	unsigned char bytes[8];

	/* Encodes the low half first, as little endian does. */
	put32(bytes, (uint32_t)value);
	put32(bytes + 4, (uint32_t)(value >> 32));
	write_item(writer, tag, bytes, sizeof(bytes));
}

/*
 * Appends a string as an item, without its terminating zero.
 */
void
acp_put_text(
	struct acp_writer *writer,
	uint16_t tag,
	const char *text)
{
	size_t length;

	/* Refuses a missing string. */
	if (text == NULL) {
		writer->failed = 1;
		return;
	}

	/* Appends the string's bytes. */
	length = strlen(text);
	write_item(writer, tag, text, length);
}

/*
 * Appends a run of bytes as an item.
 */
void
acp_put_bytes(
	struct acp_writer *writer,
	uint16_t tag,
	const void *data,
	size_t size)
{
	/* Refuses bytes that are promised but not given. */
	if (data == NULL && size != 0) {
		writer->failed = 1;
		return;
	}

	/* Appends the bytes as they are. */
	write_item(writer, tag, data, size);
}

/*
 * Opens an item whose content is the items put after it, until acp_nest_end.
 *
 * Items nest one level only.
 */
void
acp_nest(
	struct acp_writer *writer,
	uint16_t tag)
{
	size_t offset;

	/* Refuses a second level. */
	if (writer->nested != 0) {
		writer->failed = 1;
		return;
	}

	/* Writes an empty item header and remembers where its length is. */
	offset = writer->length;
	write_item(writer, tag, NULL, 0);
	if (writer->failed == 0)
		writer->nested = offset;
}

/*
 * Closes the item acp_nest opened.
 */
void
acp_nest_end(
	struct acp_writer *writer)
{
	size_t length;

	/* Leaves a failed frame as it is. */
	if (writer->failed != 0)
		return;

	/* Refuses an end without a start. */
	if (writer->nested == 0) {
		writer->failed = 1;
		return;
	}

	/* Fills in the length of what was put inside. */
	length = writer->length - writer->nested - ACP_ITEM_HEADER_SIZE;
	put32(writer->bytes + writer->nested + 4, (uint32_t)length);
	writer->nested = 0;
}

/*
 * Finishes the frame and reports its length.
 *
 * Returns 0 when something did not fit or an item was left open.
 */
size_t
acp_end(
	struct acp_writer *writer)
{
	/* Refuses a frame that is not whole. */
	if (writer->failed != 0 || writer->nested != 0)
		return 0;

	/* Puts the length of the whole frame into the header. */
	put32(writer->bytes, (uint32_t)writer->length);

	/* Succeeded: the frame is ready to send. */
	return writer->length;
}

/*
 * Reads the 12 bytes of a frame header.
 *
 * Returns 0, or EPROTO for another version or a length no frame has.
 */
int
acp_header_read(
	const void *bytes,
	struct acp_header *header)
{
	const unsigned char *source;
	uint16_t version;

	/* Decodes the header's four fields. */
	source = bytes;
	header->length = get32(source);
	header->op = get16(source + 4);
	version = get16(source + 6);
	header->request = get32(source + 8);

	/* Refuses another version of the protocol. */
	if (version != ACP_VERSION)
		return EPROTO;

	/* Refuses a length shorter than the header or longer than a frame. */
	if (header->length < ACP_HEADER_SIZE || header->length > ACP_FRAME_MAX)
		return EPROTO;

	/* Succeeded. */
	return 0;
}

/*
 * Starts reading the items of a frame body or of a nested item.
 */
void
acp_read(
	struct acp_reader *reader,
	const void *bytes,
	size_t length)
{
	/* Sets the cursor at the first item. */
	reader->bytes = bytes;
	reader->length = length;
	reader->offset = 0;
}

/*
 * Takes the next item.
 *
 * Returns 1 with the item, 0 at the end, or -1 when the bytes that remain are
 * not an item.
 */
int
acp_next(
	struct acp_reader *reader,
	struct acp_item *item)
{
	const unsigned char *source;
	size_t remaining;
	uint16_t reserved;
	uint32_t length;

	/* Reports the end of the items. */
	remaining = reader->length - reader->offset;
	if (remaining == 0)
		return 0;

	/* Refuses bytes too few for an item header. */
	if (remaining < ACP_ITEM_HEADER_SIZE)
		return -1;

	/* Decodes the item header. */
	source = reader->bytes + reader->offset;
	reserved = get16(source + 2);
	length = get32(source + 4);
	if (reserved != 0)
		return -1;

	/* Refuses a content longer than what remains. */
	if (length > remaining - ACP_ITEM_HEADER_SIZE)
		return -1;

	/* Points the item at its content and steps over it. */
	item->tag = get16(source);
	item->data = source + ACP_ITEM_HEADER_SIZE;
	item->length = length;
	reader->offset += ACP_ITEM_HEADER_SIZE + (size_t)length;

	/* Succeeded: one item was taken. */
	return 1;
}

/*
 * Reads an item that holds a 32-bit number.
 */
int
acp_u32(
	const struct acp_item *item,
	uint32_t *value)
{
	/* Refuses an item of another size. */
	if (item->length != 4)
		return EPROTO;

	/* Decodes the number. */
	*value = get32(item->data);

	/* Succeeded. */
	return 0;
}

/*
 * Reads an item that holds a 64-bit number.
 */
int
acp_u64(
	const struct acp_item *item,
	uint64_t *value)
{
	uint32_t low;
	uint32_t high;

	/* Refuses an item of another size. */
	if (item->length != 8)
		return EPROTO;

	/* Joins the two halves, the low one first. */
	low = get32(item->data);
	high = get32(item->data + 4);
	*value = ((uint64_t)high << 32) | (uint64_t)low;

	/* Succeeded. */
	return 0;
}

/*
 * Copies an item that holds text into a string.
 *
 * Returns EPROTO unless the text is UTF-8 without a zero or a control
 * character and fits in out with its terminating zero.
 */
int
acp_text(
	const struct acp_item *item,
	char *out,
	size_t size)
{
	int error;

	/* Refuses a text the buffer cannot hold with its zero. */
	if (item->length >= size)
		return EPROTO;

	/* Refuses bytes that are not plain text. */
	error = check_utf8(item->data, item->length);
	if (error != 0)
		return error;

	/* Copies the text and ends it. */
	if (item->length != 0)
		memcpy(out, item->data, item->length);
	out[item->length] = '\0';

	/* Succeeded. */
	return 0;
}

/*
 * Checks the body of a frame against the protocol.
 *
 * Every known tag must have the content and limit of its row and appear once
 * (an ACCOUNT up to 16 times).  For an operation the protocol knows, the tags
 * must also be those the operation takes.  Returns 0 or EPROTO.
 */
int
acp_check(
	uint16_t op,
	const void *body,
	size_t length)
{
	struct acp_seen seen;
	const struct acp_operation *operation;
	size_t count;
	size_t i;
	int error;

	/* Refuses a body longer than a frame can carry. */
	if (length > ACP_BODY_MAX)
		return EPROTO;

	/* Checks every item and notes what is there. */
	error = check_items(body, length, 0, &seen);
	if (error != 0)
		return error;

	/* Finds the set of items of the operation. */
	operation = NULL;
	count = sizeof(operations) / sizeof(operations[0]);
	for (i = 0; i < count; i++) {
		if (operations[i].op == op) {
			operation = &operations[i];
			break;
		}
	}

	/* Passes an operation the protocol does not know. */
	if (operation == NULL)
		return 0;

	/* Takes the answer to SECRET_LOAD by its ERRNO. */
	if (op == ACP_OP_SECRET && (seen.present & ACP_BIT(ACP_TAG_ERRNO)) != 0)
		operation = &loaded_secret;

	/* Refuses a missing or an unwanted item. */
	error = check_set(operation, &seen);
	if (error != 0)
		return error;

	/* Refuses a value the operation does not take. */
	error = check_values(op, &seen);
	if (error != 0)
		return error;

	/* Succeeded: the frame is well formed. */
	return 0;
}

/* Writes a 16-bit number little endian. */
static void
put16(
	unsigned char *bytes,
	uint16_t value)
{
	/* Stores the low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
}

/* Writes a 32-bit number little endian. */
static void
put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Stores the low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

/* Reads a 16-bit little endian number. */
static uint16_t
get16(
	const unsigned char *bytes)
{
	uint16_t value;

	/* Joins the two bytes. */
	value = (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));

	/* Reports the number. */
	return value;
}

/* Reads a 32-bit little endian number. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Joins the four bytes. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the number. */
	return value;
}

/* Appends one item, or marks the frame failed when it does not fit. */
static void
write_item(
	struct acp_writer *writer,
	uint16_t tag,
	const void *data,
	size_t size)
{
	unsigned char *target;
	size_t room;

	/* Writes nothing more into a failed frame. */
	if (writer->failed != 0)
		return;

	/* Refuses an item that does not fit, without adding sizes that could wrap. */
	room = writer->size - writer->length;
	if (room < ACP_ITEM_HEADER_SIZE || size > room - ACP_ITEM_HEADER_SIZE) {
		writer->failed = 1;
		return;
	}

	/* Writes the item header and the content. */
	target = writer->bytes + writer->length;
	put16(target, tag);
	put16(target + 2, 0);
	put32(target + 4, (uint32_t)size);
	if (size != 0)
		memcpy(target + ACP_ITEM_HEADER_SIZE, data, size);
	writer->length += ACP_ITEM_HEADER_SIZE + size;
}

/*
 * Checks that bytes are UTF-8 (no overlong forms, no surrogates, nothing past
 * U+10FFFF) with no zero and no control character (U+0000 to U+001F, U+007F to
 * U+009F).
 */
static int
check_utf8(
	const unsigned char *data,
	size_t length)
{
	size_t i;
	size_t k;
	size_t need;
	uint32_t code;
	uint32_t smallest;
	unsigned char byte;

	/* Walks the text one character at a time. */
	i = 0;
	while (i < length) {
		byte = data[i];

		/* Takes an ASCII character that is not a control. */
		if (byte < 0x80U) {
			if (byte < 0x20U || byte == 0x7fU)
				return EPROTO;
			i++;
			continue;
		}

		/* Tells the length of a multi-byte character by its lead byte. */
		if (byte >= 0xc2U && byte <= 0xdfU) {
			need = 1;
			code = byte & 0x1fU;
			smallest = 0x80U;
		} else if (byte >= 0xe0U && byte <= 0xefU) {
			need = 2;
			code = byte & 0x0fU;
			smallest = 0x800U;
		} else if (byte >= 0xf0U && byte <= 0xf4U) {
			need = 3;
			code = byte & 0x07U;
			smallest = 0x10000U;
		} else {
			return EPROTO;
		}

		/* Refuses a character cut off by the end. */
		if (need > length - i - 1)
			return EPROTO;

		/* Gathers the continuation bytes. */
		for (k = 1; k <= need; k++) {
			byte = data[i + k];
			if ((byte & 0xc0U) != 0x80U)
				return EPROTO;
			code = (code << 6) | (byte & 0x3fU);
		}

		/* Refuses an overlong form or a number past the last character. */
		if (code < smallest || code > 0x10ffffU)
			return EPROTO;

		/* Refuses a surrogate and a control of the second range. */
		if ((code >= 0xd800U && code <= 0xdfffU) || code <= 0x9fU)
			return EPROTO;

		i += need + 1;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that an account id is made of lower-case hexadecimal digits. */
static int
check_id(
	const unsigned char *data,
	size_t length)
{
	size_t i;

	/* Refuses any other character. */
	for (i = 0; i < length; i++) {
		if (data[i] >= '0' && data[i] <= '9')
			continue;
		if (data[i] >= 'a' && data[i] <= 'f')
			continue;
		return EPROTO;
	}

	/* Succeeded. */
	return 0;
}

/* Checks one known item against its row and notes the values the rules need. */
static int
check_value(
	const struct acp_item *item,
	const struct acp_rule *rule,
	struct acp_seen *seen)
{
	uint32_t number;
	uint64_t wide;
	int error;

	/* Checks the content by its kind. */
	number = 0;
	switch (rule->kind) {
	case ACP_KIND_U32:
		error = acp_u32(item, &number);
		if (error != 0)
			return error;
		if (number < rule->minimum || number > rule->maximum)
			return EPROTO;
		break;
	case ACP_KIND_U64:
		error = acp_u64(item, &wide);
		if (error != 0)
			return error;
		break;
	case ACP_KIND_ID:
		if (item->length < rule->minimum || item->length > rule->maximum)
			return EPROTO;
		error = check_id(item->data, item->length);
		if (error != 0)
			return error;
		break;
	case ACP_KIND_TEXT:
		if (item->length < rule->minimum || item->length > rule->maximum)
			return EPROTO;
		error = check_utf8(item->data, item->length);
		if (error != 0)
			return error;
		break;
	case ACP_KIND_BYTES:
		if (item->length < rule->minimum || item->length > rule->maximum)
			return EPROTO;
		break;
	case ACP_KIND_NESTED:
		error = check_account(item->data, item->length);
		if (error != 0)
			return error;
		break;
	case ACP_KIND_NONE:
	default:
		return EPROTO;
	}

	/* Keeps what the operation's own rules look at. */
	switch (item->tag) {
	case ACP_TAG_RESULT:
		seen->result = number;
		break;
	case ACP_TAG_ERRNO:
		seen->error = number;
		break;
	case ACP_TAG_USES:
		seen->uses = number;
		break;
	case ACP_TAG_PASSWORD:
		seen->password = number;
		break;
	case ACP_TAG_SECRET:
		seen->secret_length = item->length;
		break;
	default:
		break;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the items of one account nested in ACCOUNTS. */
static int
check_account(
	const void *body,
	size_t length)
{
	struct acp_seen seen;
	int error;

	/* Checks every item of the account; none of them nests again. */
	error = check_items(body, length, 1, &seen);
	if (error != 0)
		return error;

	/* Refuses an account with an item missing or one too many. */
	error = check_set(&account_items, &seen);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Checks each item of a body: its form, its limit, and that a known tag comes
 * once.  inside is 1 within an account, where nothing nests.
 */
static int
check_items(
	const void *body,
	size_t length,
	int inside,
	struct acp_seen *seen)
{
	struct acp_reader reader;
	struct acp_item item;
	const struct acp_rule *rule;
	uint32_t bit;
	int found;
	int error;

	/* Starts with nothing seen. */
	memset(seen, 0, sizeof(*seen));

	/* Takes the items one by one until the body ends. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found < 0)
			return EPROTO;
		if (found == 0)
			break;

		/* Leaves a tag the protocol does not know to the receiver. */
		if (item.tag == 0 || item.tag > ACP_TAG_LAST)
			continue;

		/* Looks up what the tag may hold. */
		rule = &tag_rules[item.tag];
		bit = ACP_BIT(item.tag);

		/* Counts accounts, and refuses one inside another. */
		if (item.tag == ACP_TAG_ACCOUNT) {
			if (inside != 0)
				return EPROTO;
			if (seen->accounts >= ACP_ACCOUNTS_MAX)
				return EPROTO;
			seen->accounts++;
		} else if ((seen->present & bit) != 0) {
			/* Refuses any other known tag that comes twice. */
			return EPROTO;
		}

		/* Checks the content and marks the tag present. */
		error = check_value(&item, rule, seen);
		if (error != 0)
			return error;
		seen->present |= bit;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that the known tags present are those an operation takes. */
static int
check_set(
	const struct acp_operation *operation,
	const struct acp_seen *seen)
{
	uint32_t allowed;

	/* Refuses a known tag the operation has no place for. */
	allowed = operation->required | operation->optional;
	if ((seen->present & ~allowed) != 0)
		return EPROTO;

	/* Refuses a missing tag. */
	if ((seen->present & operation->required) != operation->required)
		return EPROTO;

	/* Succeeded. */
	return 0;
}

/* Checks the values an operation restricts beyond its tags' own limits. */
static int
check_values(
	uint16_t op,
	const struct acp_seen *seen)
{
	int has_secret;

	/* Notes whether a secret came. */
	has_secret = 0;
	if ((seen->present & ACP_BIT(ACP_TAG_SECRET)) != 0)
		has_secret = 1;

	/* Applies the rules of each operation that has any. */
	switch (op) {
	case ACP_OP_TOKEN:
		/* A token is asked for one use exactly. */
		if (seen->uses != 1U && seen->uses != 2U && seen->uses != 4U)
			return EPROTO;
		break;
	case ACP_OP_ACCOUNTS:
		/* A failed list is answered by END, not by ACCOUNTS. */
		if (seen->result != 0)
			return EPROTO;
		break;
	case ACP_OP_SECRET:
		/* The answer to SECRET_LOAD succeeded and holds a named secret. */
		if ((seen->present & ACP_BIT(ACP_TAG_ERRNO)) != 0) {
			if (seen->error != ACP_ERR_OK)
				return EPROTO;
			if (seen->secret_length == 0 || seen->secret_length > ACP_NAMED_SECRET_MAX)
				return EPROTO;
			break;
		}

		/* The answer to TOKEN succeeded, and a password names its user. */
		if (seen->result != 0)
			return EPROTO;
		if (seen->password == 1U && (seen->present & ACP_BIT(ACP_TAG_USER)) == 0)
			return EPROTO;
		break;
	case ACP_OP_SIGN_IN:
	case ACP_OP_SECRET_SAVE:
	case ACP_OP_JOB_PASSWORD:
		/* A secret sent to be kept or tried is one a user can hold. */
		if (has_secret != 0 && (seen->secret_length == 0 || seen->secret_length > ACP_NAMED_SECRET_MAX))
			return EPROTO;
		break;
	default:
		break;
	}

	/* Succeeded. */
	return 0;
}
