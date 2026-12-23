/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the client data of a security key request (key-client-data.h): a
 * JSON reader (RFC 8259) of one object, strict about what it takes, since
 * the bytes come from a client.  The whole must be UTF-8 (no byte order
 * mark), a member the dialog uses may be given once only (its name compared
 * with its escapes undone), and the other members are read through and left
 * alone.  Nothing is allocated; the reading nests at most
 * KWL_KEY_JSON_DEPTH deep.
 */

#include "userland/desktop/wayland/key-client-data.h"

#include <errno.h>
#include <string.h>

/* The room that tells one of the member names, or a type's value, from every other text. */
#define CLIENT_WORD_SIZE		24U

/* The members the dialog uses, a bit each in the set of those read. */
#define CLIENT_TYPE			0x01U
#define CLIENT_CHALLENGE		0x02U
#define CLIENT_ORIGIN			0x04U
#define CLIENT_CROSS_ORIGIN		0x08U
#define CLIENT_TOP_ORIGIN		0x10U

/* The members every client data has. */
#define CLIENT_REQUIRED			(CLIENT_TYPE | CLIENT_CHALLENGE | CLIENT_ORIGIN)

/* One reading of a client data: its bytes and the place reached in them. */
struct client_reader {
	const unsigned char *data;
	size_t length;
	size_t position;
};

/*
 * Where a string's decoded bytes go: at most size - 1 of them and a NUL
 * (bytes may be NULL with size 0, for a string only read through).  length
 * counts all of them, those that did not fit too, so that a text that did
 * not fit is known by length >= size; nul is set when one of them was NUL,
 * which would end a C string early.
 */
struct client_text {
	char *bytes;
	size_t size;
	size_t length;
	unsigned nul;
};

static int client_read(struct client_reader *reader, unsigned operation, struct kwl_key_client_data *client_data);
static int client_members(struct client_reader *reader, unsigned operation, struct kwl_key_client_data *client_data, unsigned *seen);
static int client_member(struct client_reader *reader, unsigned operation, struct kwl_key_client_data *client_data, unsigned *seen);
static unsigned client_name(const struct client_text *name);
static int client_type(struct client_reader *reader, unsigned operation);
static int client_origin(struct client_reader *reader, char *origin);
static int client_boolean(struct client_reader *reader, unsigned *value);
static int client_skip(struct client_reader *reader, unsigned depth);
static int client_skip_object(struct client_reader *reader, unsigned depth);
static int client_skip_array(struct client_reader *reader, unsigned depth);
static int client_number(struct client_reader *reader);
static size_t client_digits(struct client_reader *reader);
static int client_literal(struct client_reader *reader, const char *literal);
static int client_string(struct client_reader *reader, struct client_text *text);
static int client_escape(struct client_reader *reader, unsigned long *code);
static int client_hex(struct client_reader *reader, unsigned long *unit);
static void client_put(struct client_text *text, unsigned char byte);
static void client_put_code(struct client_text *text, unsigned long code);
static int client_equals(const struct client_text *text, const char *word);
static int client_peek(struct client_reader *reader);
static int client_expect(struct client_reader *reader, int byte);
static int client_utf8_valid(const unsigned char *data, size_t length);

/* Reads the client data of an operation. */
int
kwl_key_client_data_parse(
	const unsigned char *data,
	size_t length,
	unsigned operation,
	struct kwl_key_client_data *client_data)
{
	struct client_reader reader;
	int valid;
	int error;

	/* Nothing read yet. */
	memset(client_data, 0, sizeof(*client_data));

	/* An operation the dialog serves, and bytes within the limit. */
	if (operation != KWL_KEY_GET && operation != KWL_KEY_CREATE)
		return EINVAL;
	if (data == NULL)
		return EINVAL;
	if (length == 0 || length > KWL_KEY_CLIENT_DATA_MAX)
		return EINVAL;

	/* The whole is UTF-8, so that every text taken from it is. */
	valid = client_utf8_valid(data, length);
	if (!valid)
		return EINVAL;

	/* Reads the object; a refused one leaves nothing behind. */
	reader.data = data;
	reader.length = length;
	reader.position = 0;
	error = client_read(&reader, operation, client_data);
	if (error != 0) {
		memset(client_data, 0, sizeof(*client_data));
		return error;
	}

	/* Succeeded: *client_data says what the dialog shows. */
	return 0;
}

/* Reads the one object the bytes hold, with every member the dialog needs. */
static int
client_read(
	struct client_reader *reader,
	unsigned operation,
	struct kwl_key_client_data *client_data)
{
	unsigned seen;
	int error;

	/* The object opens. */
	error = client_expect(reader, '{');
	if (error != 0)
		return error;

	/* Its members, up to its end. */
	seen = 0;
	error = client_members(reader, operation, client_data, &seen);
	if (error != 0)
		return error;

	/* Nothing but space follows it. */
	(void)client_peek(reader);
	if (reader->position != reader->length)
		return EINVAL;

	/* The type, the challenge and the origin are there. */
	if ((seen & CLIENT_REQUIRED) != CLIENT_REQUIRED)
		return EINVAL;

	/* Succeeded: a whole client data. */
	return 0;
}

/* Reads the members of the client data's object, after its brace, up to and with the closing one. */
static int
client_members(
	struct client_reader *reader,
	unsigned operation,
	struct kwl_key_client_data *client_data,
	unsigned *seen)
{
	int next;
	int error;

	/* An empty object. */
	next = client_peek(reader);
	if (next == '}') {
		reader->position++;
		return 0;
	}

	/* A member, then a comma and the next one, until the brace. */
	for (;;) {
		error = client_member(reader, operation, client_data, seen);
		if (error != 0)
			return error;
		next = client_peek(reader);
		if (next != ',')
			break;
		reader->position++;
	}

	/* Anything else than the brace is no object. */
	error = client_expect(reader, '}');
	if (error != 0)
		return error;

	/* Succeeded: the object is read. */
	return 0;
}

/* Reads one member of the client data: its name, the colon and its value. */
static int
client_member(
	struct client_reader *reader,
	unsigned operation,
	struct kwl_key_client_data *client_data,
	unsigned *seen)
{
	struct client_text name;
	char bytes[CLIENT_WORD_SIZE];
	unsigned member;
	int next;
	int error;

	/* The name is a string. */
	next = client_peek(reader);
	if (next != '"')
		return EINVAL;
	name.bytes = bytes;
	name.size = sizeof(bytes);
	name.length = 0;
	name.nul = 0;
	error = client_string(reader, &name);
	if (error != 0)
		return error;
	error = client_expect(reader, ':');
	if (error != 0)
		return error;

	/* Another member than the dialog's is read through, inside the object (depth 1). */
	member = client_name(&name);
	if (member == 0) {
		error = client_skip(reader, 2U);
		if (error != 0)
			return error;
		return 0;
	}

	/* The dialog's members are given once. */
	if ((*seen & member) != 0)
		return EINVAL;
	*seen |= member;

	/* Each one's value, of its type. */
	switch (member) {
	case CLIENT_TYPE:
		error = client_type(reader, operation);
		break;
	case CLIENT_CHALLENGE:
		/* A string, which the dialog does not use. */
		next = client_peek(reader);
		if (next != '"')
			return EINVAL;
		error = client_skip(reader, 2U);
		break;
	case CLIENT_ORIGIN:
		error = client_origin(reader, client_data->origin);
		break;
	case CLIENT_CROSS_ORIGIN:
		error = client_boolean(reader, &client_data->cross_origin);
		break;
	default:
		client_data->has_top_origin = 1U;
		error = client_origin(reader, client_data->top_origin);
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the member is taken. */
	return 0;
}

/* Tells which of the dialog's members a name is, 0 for another. */
static unsigned
client_name(
	const struct client_text *name)
{
	int equals;

	/* The names WebAuthn serializes. */
	equals = client_equals(name, "type");
	if (equals)
		return CLIENT_TYPE;
	equals = client_equals(name, "challenge");
	if (equals)
		return CLIENT_CHALLENGE;
	equals = client_equals(name, "origin");
	if (equals)
		return CLIENT_ORIGIN;
	equals = client_equals(name, "crossOrigin");
	if (equals)
		return CLIENT_CROSS_ORIGIN;
	equals = client_equals(name, "topOrigin");
	if (equals)
		return CLIENT_TOP_ORIGIN;

	/* Another member. */
	return 0;
}

/* Reads the type member, which must name the operation. */
static int
client_type(
	struct client_reader *reader,
	unsigned operation)
{
	struct client_text text;
	char bytes[CLIENT_WORD_SIZE];
	const char *expected;
	int equals;
	int next;
	int error;

	/* A string. */
	next = client_peek(reader);
	if (next != '"')
		return EINVAL;
	text.bytes = bytes;
	text.size = sizeof(bytes);
	text.length = 0;
	text.nul = 0;
	error = client_string(reader, &text);
	if (error != 0)
		return error;

	/* The ceremony of the operation. */
	expected = "webauthn.get";
	if (operation == KWL_KEY_CREATE)
		expected = "webauthn.create";
	equals = client_equals(&text, expected);
	if (!equals)
		return EINVAL;

	/* Succeeded: the type agrees with the operation. */
	return 0;
}

/* Reads an origin member into the room of KWL_KEY_ORIGIN_SIZE: a string that fits, with no NUL in it. */
static int
client_origin(
	struct client_reader *reader,
	char *origin)
{
	struct client_text text;
	int next;
	int error;

	/* A string. */
	next = client_peek(reader);
	if (next != '"')
		return EINVAL;
	text.bytes = origin;
	text.size = KWL_KEY_ORIGIN_SIZE;
	text.length = 0;
	text.nul = 0;
	error = client_string(reader, &text);
	if (error != 0)
		return error;

	/* One that did not fit, or that a NUL would cut, is refused whole. */
	if (text.length >= text.size)
		return EINVAL;
	if (text.nul != 0)
		return EINVAL;

	/* Succeeded: the text is in the room. */
	return 0;
}

/* Reads true or false. */
static int
client_boolean(
	struct client_reader *reader,
	unsigned *value)
{
	int next;
	int error;

	/* The literal its first letter announces. */
	next = client_peek(reader);
	if (next == 't') {
		error = client_literal(reader, "true");
		if (error != 0)
			return error;
		*value = 1U;
		return 0;
	}
	error = client_literal(reader, "false");
	if (error != 0)
		return error;

	/* Succeeded: false. */
	*value = 0U;
	return 0;
}

/* Reads through a value of any type; an object or an array there is at the given depth. */
static int
client_skip(
	struct client_reader *reader,
	unsigned depth)
{
	struct client_text text;
	int next;
	int error;

	/* What kind of value begins. */
	next = client_peek(reader);
	switch (next) {
	case '"':
		text.bytes = NULL;
		text.size = 0;
		text.length = 0;
		text.nul = 0;
		error = client_string(reader, &text);
		break;
	case '{':
		error = client_skip_object(reader, depth);
		break;
	case '[':
		error = client_skip_array(reader, depth);
		break;
	case 't':
		error = client_literal(reader, "true");
		break;
	case 'f':
		error = client_literal(reader, "false");
		break;
	case 'n':
		error = client_literal(reader, "null");
		break;
	default:
		error = client_number(reader);
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the value is behind. */
	return 0;
}

/* Reads through an object at a depth, from its brace. */
static int
client_skip_object(
	struct client_reader *reader,
	unsigned depth)
{
	struct client_text text;
	int next;
	int error;

	/* No deeper than the limit. */
	if (depth > KWL_KEY_JSON_DEPTH)
		return EINVAL;
	reader->position++;

	/* An empty object. */
	next = client_peek(reader);
	if (next == '}') {
		reader->position++;
		return 0;
	}

	/* Each member's name and value, a comma between. */
	for (;;) {
		next = client_peek(reader);
		if (next != '"')
			return EINVAL;
		text.bytes = NULL;
		text.size = 0;
		text.length = 0;
		text.nul = 0;
		error = client_string(reader, &text);
		if (error != 0)
			return error;
		error = client_expect(reader, ':');
		if (error != 0)
			return error;
		error = client_skip(reader, depth + 1U);
		if (error != 0)
			return error;
		next = client_peek(reader);
		if (next != ',')
			break;
		reader->position++;
	}

	/* The closing brace. */
	error = client_expect(reader, '}');
	if (error != 0)
		return error;

	/* Succeeded: the object is behind. */
	return 0;
}

/* Reads through an array at a depth, from its bracket. */
static int
client_skip_array(
	struct client_reader *reader,
	unsigned depth)
{
	int next;
	int error;

	/* No deeper than the limit. */
	if (depth > KWL_KEY_JSON_DEPTH)
		return EINVAL;
	reader->position++;

	/* An empty array. */
	next = client_peek(reader);
	if (next == ']') {
		reader->position++;
		return 0;
	}

	/* Each value, a comma between. */
	for (;;) {
		error = client_skip(reader, depth + 1U);
		if (error != 0)
			return error;
		next = client_peek(reader);
		if (next != ',')
			break;
		reader->position++;
	}

	/* The closing bracket. */
	error = client_expect(reader, ']');
	if (error != 0)
		return error;

	/* Succeeded: the array is behind. */
	return 0;
}

/* Reads through a number: a minus, digits without a leading zero, a fraction and an exponent. */
static int
client_number(
	struct client_reader *reader)
{
	size_t digits;
	unsigned char byte;

	/* A minus sign. */
	if (reader->position < reader->length && reader->data[reader->position] == '-')
		reader->position++;

	/* The integer: a zero alone, or digits that do not start with one. */
	if (reader->position < reader->length && reader->data[reader->position] == '0') {
		reader->position++;
	} else {
		digits = client_digits(reader);
		if (digits == 0)
			return EINVAL;
	}

	/* A fraction has a digit at least. */
	if (reader->position < reader->length && reader->data[reader->position] == '.') {
		reader->position++;
		digits = client_digits(reader);
		if (digits == 0)
			return EINVAL;
	}

	/* So has an exponent, after its sign. */
	if (reader->position >= reader->length)
		return 0;
	byte = reader->data[reader->position];
	if (byte != 'e' && byte != 'E')
		return 0;
	reader->position++;
	if (reader->position < reader->length) {
		byte = reader->data[reader->position];
		if (byte == '+' || byte == '-')
			reader->position++;
	}
	digits = client_digits(reader);
	if (digits == 0)
		return EINVAL;

	/* Succeeded: the number is behind. */
	return 0;
}

/* Reads digits and returns how many there were. */
static size_t
client_digits(
	struct client_reader *reader)
{
	size_t count;
	unsigned char byte;

	/* Each digit in turn. */
	count = 0;
	while (reader->position < reader->length) {
		byte = reader->data[reader->position];
		if (byte < '0' || byte > '9')
			break;
		reader->position++;
		count++;
	}

	/* How many were read. */
	return count;
}

/* Reads one of true, false and null, letter for letter. */
static int
client_literal(
	struct client_reader *reader,
	const char *literal)
{
	size_t length;
	int differs;

	/* The letters are there. */
	length = strlen(literal);
	if (reader->length - reader->position < length)
		return EINVAL;
	differs = memcmp(reader->data + reader->position, literal, length);
	if (differs != 0)
		return EINVAL;
	reader->position += length;

	/* Succeeded: the literal is behind. */
	return 0;
}

/* Reads a string from its quote, decoding it into text: no raw control characters, and only JSON's escapes. */
static int
client_string(
	struct client_reader *reader,
	struct client_text *text)
{
	unsigned long code;
	unsigned char byte;
	int error;

	/* The opening quote. */
	reader->position++;

	/* Each byte up to the closing quote; an end of the bytes before it is no string. */
	for (;;) {
		if (reader->position >= reader->length)
			return EINVAL;
		byte = reader->data[reader->position];
		reader->position++;
		if (byte == '"')
			break;
		if (byte < 0x20U)
			return EINVAL;
		if (byte != '\\') {
			client_put(text, byte);
			continue;
		}
		error = client_escape(reader, &code);
		if (error != 0)
			return error;
		client_put_code(text, code);
	}

	/* The NUL after what fitted. */
	if (text->bytes != NULL) {
		if (text->length < text->size)
			text->bytes[text->length] = '\0';
		else
			text->bytes[text->size - 1U] = '\0';
	}

	/* Succeeded: the string is behind. */
	return 0;
}

/* Reads an escape after its backslash into a code point; a surrogate comes only in a pair. */
static int
client_escape(
	struct client_reader *reader,
	unsigned long *code)
{
	unsigned long high;
	unsigned long low;
	unsigned char byte;
	int error;

	/* The letter of the escape. */
	if (reader->position >= reader->length)
		return EINVAL;
	byte = reader->data[reader->position];
	reader->position++;

	/* The short escapes, and then the four hex digits of \u. */
	switch (byte) {
	case '"':
		*code = '"';
		return 0;
	case '\\':
		*code = '\\';
		return 0;
	case '/':
		*code = '/';
		return 0;
	case 'b':
		*code = 0x08UL;
		return 0;
	case 'f':
		*code = 0x0cUL;
		return 0;
	case 'n':
		*code = 0x0aUL;
		return 0;
	case 'r':
		*code = 0x0dUL;
		return 0;
	case 't':
		*code = 0x09UL;
		return 0;
	case 'u':
		break;
	default:
		return EINVAL;
	}
	error = client_hex(reader, &high);
	if (error != 0)
		return error;

	/* A code point outside the surrogates stands for itself. */
	if (high < 0xd800UL || high > 0xdfffUL) {
		*code = high;
		return 0;
	}

	/* A low surrogate alone is no character. */
	if (high >= 0xdc00UL)
		return EINVAL;

	/* A high surrogate takes the low one that must follow. */
	if (reader->length - reader->position < 2U)
		return EINVAL;
	if (reader->data[reader->position] != '\\' || reader->data[reader->position + 1U] != 'u')
		return EINVAL;
	reader->position += 2U;
	error = client_hex(reader, &low);
	if (error != 0)
		return error;
	if (low < 0xdc00UL || low > 0xdfffUL)
		return EINVAL;

	/* Succeeded: the pair's code point. */
	*code = 0x10000UL + ((high - 0xd800UL) << 10) + (low - 0xdc00UL);
	return 0;
}

/* Reads the four hex digits of a \u escape. */
static int
client_hex(
	struct client_reader *reader,
	unsigned long *unit)
{
	unsigned long value;
	unsigned digit;
	unsigned index;
	unsigned char byte;

	/* Four digits are there. */
	if (reader->length - reader->position < 4U)
		return EINVAL;

	/* Each digit, in either case. */
	value = 0;
	for (index = 0; index < 4U; index++) {
		byte = reader->data[reader->position];
		reader->position++;
		if (byte >= '0' && byte <= '9')
			digit = (unsigned)(byte - '0');
		else if (byte >= 'a' && byte <= 'f')
			digit = (unsigned)(byte - 'a') + 10U;
		else if (byte >= 'A' && byte <= 'F')
			digit = (unsigned)(byte - 'A') + 10U;
		else
			return EINVAL;
		value = value * 16U + digit;
	}

	/* Succeeded: the UTF-16 unit. */
	*unit = value;
	return 0;
}

/* Adds a decoded byte to a text, keeping count of those that do not fit. */
static void
client_put(
	struct client_text *text,
	unsigned char byte)
{
	/* Kept while there is room for it and the NUL. */
	if (text->bytes != NULL && text->length + 1U < text->size)
		text->bytes[text->length] = (char)byte;
	text->length++;

	/* A NUL would end the C string before its end. */
	if (byte == 0)
		text->nul = 1U;
}

/* Adds a code point to a text in UTF-8. */
static void
client_put_code(
	struct client_text *text,
	unsigned long code)
{
	/* One byte for ASCII, two to four for the rest. */
	if (code < 0x80UL) {
		client_put(text, (unsigned char)code);
	} else if (code < 0x800UL) {
		client_put(text, (unsigned char)(0xc0UL | (code >> 6)));
		client_put(text, (unsigned char)(0x80UL | (code & 0x3fUL)));
	} else if (code < 0x10000UL) {
		client_put(text, (unsigned char)(0xe0UL | (code >> 12)));
		client_put(text, (unsigned char)(0x80UL | ((code >> 6) & 0x3fUL)));
		client_put(text, (unsigned char)(0x80UL | (code & 0x3fUL)));
	} else {
		client_put(text, (unsigned char)(0xf0UL | (code >> 18)));
		client_put(text, (unsigned char)(0x80UL | ((code >> 12) & 0x3fUL)));
		client_put(text, (unsigned char)(0x80UL | ((code >> 6) & 0x3fUL)));
		client_put(text, (unsigned char)(0x80UL | (code & 0x3fUL)));
	}
}

/* Tells whether a decoded text is a word, whole and nothing more. */
static int
client_equals(
	const struct client_text *text,
	const char *word)
{
	size_t length;
	int differs;

	/* A text that did not fit, or of another length, is another one. */
	length = strlen(word);
	if (text->length != length || text->length >= text->size)
		return 0;

	/* The same bytes (a NUL among them matches none of the word's). */
	differs = memcmp(text->bytes, word, length);
	if (differs != 0)
		return 0;

	/* The word itself. */
	return 1;
}

/* Skips JSON's white space and returns the next byte, -1 at the end. */
static int
client_peek(
	struct client_reader *reader)
{
	unsigned char byte;

	/* Space, tab, line feed and carriage return. */
	while (reader->position < reader->length) {
		byte = reader->data[reader->position];
		if (byte != ' ' &&
		    byte != '\t' &&
		    byte != '\n' &&
		    byte != '\r')
			return byte;
		reader->position++;
	}

	/* Nothing left. */
	return -1;
}

/* Takes the next byte after any space, which must be the one given. */
static int
client_expect(
	struct client_reader *reader,
	int byte)
{
	int next;

	/* It is there. */
	next = client_peek(reader);
	if (next != byte)
		return EINVAL;
	reader->position++;

	/* Succeeded: taken. */
	return 0;
}

/* Tells whether bytes are UTF-8: no overlong form, no surrogate, nothing past U+10FFFF, no sequence cut short. */
static int
client_utf8_valid(
	const unsigned char *data,
	size_t length)
{
	size_t position;
	size_t tail;
	size_t index;
	unsigned char lead;
	unsigned char low;
	unsigned char high;

	/* Each sequence, by its lead byte and the range its second byte may have. */
	position = 0;
	while (position < length) {
		lead = data[position];
		if (lead < 0x80U) {
			position++;
			continue;
		}
		low = 0x80U;
		high = 0xbfU;
		if (lead >= 0xc2U && lead <= 0xdfU) {
			tail = 1;
		} else if (lead == 0xe0U) {
			tail = 2;
			low = 0xa0U;
		} else if (lead == 0xedU) {
			tail = 2;
			high = 0x9fU;
		} else if (lead >= 0xe1U && lead <= 0xefU) {
			tail = 2;
		} else if (lead == 0xf0U) {
			tail = 3;
			low = 0x90U;
		} else if (lead >= 0xf1U && lead <= 0xf3U) {
			tail = 3;
		} else if (lead == 0xf4U) {
			tail = 3;
			high = 0x8fU;
		} else {
			return 0;
		}
		if (length - position <= tail)
			return 0;
		if (data[position + 1U] < low || data[position + 1U] > high)
			return 0;
		for (index = 2; index <= tail; index++) {
			if ((data[position + index] & 0xc0U) != 0x80U)
				return 0;
		}
		position += tail + 1U;
	}

	/* The whole is UTF-8. */
	return 1;
}
