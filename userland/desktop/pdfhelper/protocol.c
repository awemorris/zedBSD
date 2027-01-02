/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages between the PDF helper and the program that starts it
 * (protocol.h): their headers written and read, and what each side checks
 * of what the other sent.  Both the helper and the program build this file.
 */

#include "userland/desktop/pdfhelper/protocol.h"

#include <string.h>

/* The first bytes of every header. */
static const unsigned char protocol_magic[4] = { 'K', 'P', 'D', 'F' };

/* Forward declarations. */
static void protocol_put32(unsigned char *bytes, uint32_t value);
static uint32_t protocol_get32(const unsigned char *bytes);
static void protocol_put_float(unsigned char *bytes, float value);
static float protocol_get_float(const unsigned char *bytes);
static int protocol_decode(const unsigned char *header, struct pdfp_message *message);
static int protocol_check_header(const unsigned char *header, const struct pdfp_message *message);
static int protocol_check_opened(const struct pdfp_message *message);
static int protocol_check_tile_reply(const struct pdfp_message *message);
static int protocol_check_links_reply(const struct pdfp_message *message);
static int protocol_check_text_reply(const struct pdfp_message *message);
static int protocol_check_outline_reply(const struct pdfp_message *message);
static int protocol_check_image_reply(const struct pdfp_message *message);
static int protocol_check_image(const struct pdfp_message *message);
static int protocol_check_page(const struct pdfp_message *message);
static int protocol_box_valid(float left, float top, float right, float bottom);
static int protocol_check_open(const struct pdfp_message *message);
static int protocol_check_range(const struct pdfp_message *message);
static int protocol_check_tile(const struct pdfp_message *message);

/*
 * Writes a message's header.
 */
void
pdfp_encode(
	const struct pdfp_message *message,
	unsigned char header[PDFP_HEADER_SIZE])
{
	/* Starts with a header of zeros, which leaves the unused fields zero. */
	memset(header, 0, PDFP_HEADER_SIZE);

	/* The part every message has. */
	memcpy(header, protocol_magic, sizeof(protocol_magic));
	protocol_put32(header + 4, PDFP_VERSION);
	protocol_put32(header + 8, message->kind);
	protocol_put32(header + 12, message->sequence);
	protocol_put32(header + 16, pdfp_payload_length(message));

	/* The fields of the kind. */
	switch (message->kind) {
	case PDFP_OPEN:
		protocol_put32(header + 20, (uint32_t)message->file_length);
		protocol_put32(header + 24, (uint32_t)(message->file_length >> 32));
		protocol_put32(header + 28, message->password_length);
		break;
	case PDFP_OPENED:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->page_count);
		break;
	case PDFP_SIZES:
	case PDFP_SIZES_REPLY:
		protocol_put32(header + 20, message->first);
		protocol_put32(header + 24, message->count);
		break;
	case PDFP_TILE:
		protocol_put32(header + 20, message->page);
		protocol_put_float(header + 24, message->scale);
		protocol_put32(header + 28, (uint32_t)message->x);
		protocol_put32(header + 32, (uint32_t)message->y);
		protocol_put32(header + 36, message->width);
		protocol_put32(header + 40, message->height);
		protocol_put32(header + 44, message->slot);
		break;
	case PDFP_TILE_REPLY:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->flags);
		protocol_put32(header + 28, message->blank);
		protocol_put32(header + 32, message->slot);
		protocol_put32(header + 36, message->page);
		break;
	case PDFP_LINKS:
	case PDFP_TEXT:
		protocol_put32(header + 20, message->page);
		break;
	case PDFP_LINKS_REPLY:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->page);
		protocol_put32(header + 28, message->count);
		protocol_put32(header + 32, message->uris_length);
		break;
	case PDFP_TEXT_REPLY:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->page);
		protocol_put32(header + 28, message->count);
		break;
	case PDFP_OUTLINE:
		/* It has no fields: the question is about the whole document. */
		break;
	case PDFP_OUTLINE_REPLY:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->mode);
		protocol_put32(header + 28, message->count);
		protocol_put32(header + 32, message->titles_length);
		break;
	case PDFP_IMAGE:
		protocol_put32(header + 20, message->page);
		protocol_put_float(header + 24, message->place_x);
		protocol_put_float(header + 28, message->place_y);
		break;
	case PDFP_IMAGE_REPLY:
		protocol_put32(header + 20, message->status);
		protocol_put32(header + 24, message->page);
		protocol_put32(header + 28, message->found);
		break;
	default:
		break;
	}
}

/*
 * The length of the payload a message has.
 */
uint32_t
pdfp_payload_length(
	const struct pdfp_message *message)
{
	/*
	 * An OPEN carries the password, SIZES, LINKS, TEXT and OUTLINE answers
	 * their entries (LINKS and OUTLINE their strings too), an IMAGE answer
	 * that found one its corners, the rest nothing.
	 */
	if (message->kind == PDFP_OPEN)
		return message->password_length;
	if (message->kind == PDFP_SIZES_REPLY)
		return message->count * PDFP_SIZES_ENTRY;
	if (message->kind == PDFP_LINKS_REPLY)
		return message->count * PDFP_LINK_ENTRY + message->uris_length;
	if (message->kind == PDFP_TEXT_REPLY)
		return message->count * PDFP_CHARACTER_ENTRY;
	if (message->kind == PDFP_OUTLINE_REPLY)
		return message->count * PDFP_ROW_ENTRY + message->titles_length;
	if (message->kind == PDFP_IMAGE_REPLY && message->found == 1U)
		return PDFP_QUAD_BYTES;
	return 0;
}

/*
 * Reads a request's header, as the helper does.
 */
int
pdfp_decode_request(
	const unsigned char header[PDFP_HEADER_SIZE],
	struct pdfp_message *message)
{
	int error;

	/* The part every message has, and the fields. */
	error = protocol_decode(header, message);
	if (error != 0)
		return -1;

	/* Only the requests of this version, each with its fields in range. */
	switch (message->kind) {
	case PDFP_OPEN:
		error = protocol_check_open(message);
		break;
	case PDFP_SIZES:
		error = protocol_check_range(message);
		break;
	case PDFP_TILE:
		error = protocol_check_tile(message);
		break;
	case PDFP_LINKS:
	case PDFP_TEXT:
		error = protocol_check_page(message);
		break;
	case PDFP_OUTLINE:
		/* Nothing of it can be out of range. */
		error = 0;
		break;
	case PDFP_IMAGE:
		error = protocol_check_image(message);
		break;
	default:
		error = -1;
		break;
	}

	/* Refuses a request out of range. */
	if (error != 0)
		return -1;

	/* The payload is what the kind carries, and the unused bytes are zero. */
	error = protocol_check_header(header, message);
	if (error != 0)
		return -1;

	/* Succeeded: the request may be carried out. */
	return 0;
}

/*
 * Reads an answer's header, as the program that started the helper does.
 */
int
pdfp_decode_reply(
	const unsigned char header[PDFP_HEADER_SIZE],
	struct pdfp_message *message)
{
	int error;

	/* The part every message has, and the fields. */
	error = protocol_decode(header, message);
	if (error != 0)
		return -1;

	/* Only the answers of this version, each with its fields in range. */
	switch (message->kind) {
	case PDFP_OPENED:
		error = protocol_check_opened(message);
		break;
	case PDFP_SIZES_REPLY:
		error = protocol_check_range(message);
		break;
	case PDFP_TILE_REPLY:
		error = protocol_check_tile_reply(message);
		break;
	case PDFP_LINKS_REPLY:
		error = protocol_check_links_reply(message);
		break;
	case PDFP_TEXT_REPLY:
		error = protocol_check_text_reply(message);
		break;
	case PDFP_OUTLINE_REPLY:
		error = protocol_check_outline_reply(message);
		break;
	case PDFP_IMAGE_REPLY:
		error = protocol_check_image_reply(message);
		break;
	default:
		error = -1;
		break;
	}

	/* Refuses an answer out of range. */
	if (error != 0)
		return -1;

	/* The payload is what the kind carries, and the unused bytes are zero. */
	error = protocol_check_header(header, message);
	if (error != 0)
		return -1;

	/* Succeeded: the answer is well formed (pdfp_reply_matches says whether it is the one asked for). */
	return 0;
}

/*
 * Reports whether a document of length bytes may be sent.
 */
int
pdfp_file_fits(
	uint64_t length)
{
	/* The helper reads no more. */
	if (length > PDFP_FILE_MAX)
		return 0;
	return 1;
}

/*
 * Reports whether an answer answers a request.
 */
int
pdfp_reply_matches(
	const struct pdfp_message *request,
	const struct pdfp_message *reply,
	uint32_t page_count)
{
	uint64_t end;

	/* The same question. */
	if (reply->sequence != request->sequence)
		return 0;

	/* The answer of the request's kind, about what it asked for. */
	switch (request->kind) {
	case PDFP_OPEN:
		if (reply->kind != PDFP_OPENED)
			return 0;
		return 1;
	case PDFP_SIZES:
		if (reply->kind != PDFP_SIZES_REPLY)
			return 0;
		if (reply->first != request->first || reply->count != request->count)
			return 0;

		/* The pages are the document's; the sum is made in 64 bits. */
		end = (uint64_t)reply->first + (uint64_t)reply->count;
		if (end > (uint64_t)page_count)
			return 0;
		return 1;
	case PDFP_TILE:
		if (reply->kind != PDFP_TILE_REPLY)
			return 0;
		if (reply->page != request->page || reply->slot != request->slot)
			return 0;
		return 1;
	case PDFP_LINKS:
		if (reply->kind != PDFP_LINKS_REPLY || reply->page != request->page)
			return 0;
		return 1;
	case PDFP_TEXT:
		if (reply->kind != PDFP_TEXT_REPLY || reply->page != request->page)
			return 0;
		return 1;
	case PDFP_OUTLINE:
		if (reply->kind != PDFP_OUTLINE_REPLY)
			return 0;
		return 1;
	case PDFP_IMAGE:
		if (reply->kind != PDFP_IMAGE_REPLY || reply->page != request->page)
			return 0;
		return 1;
	default:
		return 0;
	}
}

/*
 * Reports whether a page's size is usable.
 */
int
pdfp_page_size_valid(
	float width,
	float height)
{
	/* Written so that a value that is not a number fails too. */
	if (!(width >= PDFP_SIDE_MIN && width <= PDFP_SIDE_MAX))
		return 0;
	if (!(height >= PDFP_SIDE_MIN && height <= PDFP_SIDE_MAX))
		return 0;
	return 1;
}

/*
 * Writes one entry of a SIZES answer.
 */
void
pdfp_size_encode(
	unsigned char entry[PDFP_SIZES_ENTRY],
	float width,
	float height)
{
	/* The width, then the height. */
	protocol_put_float(entry, width);
	protocol_put_float(entry + 4, height);
}

/*
 * Reads one entry of a SIZES answer.
 */
void
pdfp_size_decode(
	const unsigned char entry[PDFP_SIZES_ENTRY],
	float *width,
	float *height)
{
	/* The width, then the height. */
	*width = protocol_get_float(entry);
	*height = protocol_get_float(entry + 4);
}

/*
 * Writes one entry of a LINKS answer.
 */
void
pdfp_link_encode(
	unsigned char entry[PDFP_LINK_ENTRY],
	const struct pdfp_link *link)
{
	/* The place, then what it goes to. */
	protocol_put_float(entry, link->left);
	protocol_put_float(entry + 4, link->top);
	protocol_put_float(entry + 8, link->right);
	protocol_put_float(entry + 12, link->bottom);
	protocol_put32(entry + 16, link->kind);
	protocol_put32(entry + 20, link->value);
	protocol_put32(entry + 24, link->length);
	protocol_put_float(entry + 28, link->page_top);
}

/*
 * Reads one entry of a LINKS answer.
 */
void
pdfp_link_decode(
	const unsigned char entry[PDFP_LINK_ENTRY],
	struct pdfp_link *link)
{
	/* The place, then what it goes to. */
	link->left = protocol_get_float(entry);
	link->top = protocol_get_float(entry + 4);
	link->right = protocol_get_float(entry + 8);
	link->bottom = protocol_get_float(entry + 12);
	link->kind = protocol_get32(entry + 16);
	link->value = protocol_get32(entry + 20);
	link->length = protocol_get32(entry + 24);
	link->page_top = protocol_get_float(entry + 28);
}

/*
 * Reports whether a link as read is usable.
 */
int
pdfp_link_valid(
	const struct pdfp_link *link,
	uint32_t uris_length,
	uint32_t page_count)
{
	uint64_t end;
	int valid;

	/* A box with room inside it, on a page of a size a page can have. */
	valid = protocol_box_valid(link->left, link->top, link->right, link->bottom);
	if (!valid)
		return 0;
	if (!(link->left < link->right && link->top < link->bottom))
		return 0;

	/* A URI is within the URIs; the sum is made in 64 bits. */
	if (link->kind == PDFP_LINK_URI) {
		end = (uint64_t)link->value + (uint64_t)link->length;
		if (link->length == 0U || link->length > PDFP_URI_MAX || end > (uint64_t)uris_length)
			return 0;
		if (!(link->page_top == 0.0f))
			return 0;
		return 1;
	}

	/* A page of the document, and a place on it or none. */
	if (link->kind != PDFP_LINK_PAGE)
		return 0;
	if (link->value >= page_count || link->length != 0U)
		return 0;
	if (link->page_top == -1.0f)
		return 1;
	if (!(link->page_top >= 0.0f && link->page_top <= PDFP_SIDE_MAX))
		return 0;
	return 1;
}

/*
 * Writes one entry of a TEXT answer.
 */
void
pdfp_character_encode(
	unsigned char entry[PDFP_CHARACTER_ENTRY],
	const struct pdfp_character *character)
{
	uint32_t word;

	/* The code with the line's end in the top bit, then the box. */
	word = character->character & 0x7fffffffU;
	if (character->line_end != 0U)
		word |= 0x80000000U;
	protocol_put32(entry, word);
	protocol_put_float(entry + 4, character->left);
	protocol_put_float(entry + 8, character->top);
	protocol_put_float(entry + 12, character->right);
	protocol_put_float(entry + 16, character->bottom);
}

/*
 * Reads one entry of a TEXT answer.
 */
void
pdfp_character_decode(
	const unsigned char entry[PDFP_CHARACTER_ENTRY],
	struct pdfp_character *character)
{
	uint32_t word;

	/* A bit the code cannot have stays in it, so that the check refuses it. */
	word = protocol_get32(entry);
	character->character = word & 0x7fffffffU;
	character->line_end = word >> 31;
	character->left = protocol_get_float(entry + 4);
	character->top = protocol_get_float(entry + 8);
	character->right = protocol_get_float(entry + 12);
	character->bottom = protocol_get_float(entry + 16);
}

/*
 * Reports whether a character as read is usable.
 */
int
pdfp_character_valid(
	const struct pdfp_character *character)
{
	int valid;

	/* A code point, not half of a surrogate pair. */
	if (character->character == 0U || character->character > 0x10ffffU)
		return 0;
	if (character->character >= 0xd800U && character->character <= 0xdfffU)
		return 0;

	/* A box on a page, which may be empty. */
	valid = protocol_box_valid(character->left, character->top, character->right, character->bottom);
	if (!valid)
		return 0;
	if (!(character->left <= character->right && character->top <= character->bottom))
		return 0;
	return 1;
}

/*
 * Writes one entry of an OUTLINE answer.
 */
void
pdfp_row_encode(
	unsigned char entry[PDFP_ROW_ENTRY],
	const struct pdfp_row *row)
{
	/* Where the title is, where the row goes, then how it sits in the tree. */
	protocol_put32(entry, row->title);
	protocol_put32(entry + 4, row->title_length);
	protocol_put32(entry + 8, row->page);
	protocol_put_float(entry + 12, row->top);
	protocol_put32(entry + 16, row->depth);
	protocol_put32(entry + 20, row->flags);
}

/*
 * Reads one entry of an OUTLINE answer.
 */
void
pdfp_row_decode(
	const unsigned char entry[PDFP_ROW_ENTRY],
	struct pdfp_row *row)
{
	/* Where the title is, where the row goes, then how it sits in the tree. */
	row->title = protocol_get32(entry);
	row->title_length = protocol_get32(entry + 4);
	row->page = protocol_get32(entry + 8);
	row->top = protocol_get_float(entry + 12);
	row->depth = protocol_get32(entry + 16);
	row->flags = protocol_get32(entry + 20);
}

/*
 * Reports whether a row as read is usable.
 */
int
pdfp_row_valid(
	const struct pdfp_row *row,
	uint32_t titles_length,
	uint32_t page_count)
{
	uint64_t end;

	/* A title within the titles; the sum is made in 64 bits. */
	end = (uint64_t)row->title + (uint64_t)row->title_length;
	if (row->title_length > PDFP_TITLE_MAX || end > (uint64_t)titles_length)
		return 0;

	/* A depth and flags there can be. */
	if (row->depth >= PDFP_DEPTH_MAX)
		return 0;
	if ((row->flags & ~PDFP_ROW_CLOSED) != 0U)
		return 0;

	/* A row that goes to no page says no place on it. */
	if (row->page == PDFP_NO_PAGE) {
		if (row->top == -1.0f)
			return 1;
		return 0;
	}

	/* A page of the document, and a place on it or none. */
	if (row->page >= page_count)
		return 0;
	if (row->top == -1.0f)
		return 1;
	if (!(row->top >= 0.0f && row->top <= PDFP_SIDE_MAX))
		return 0;
	return 1;
}

/*
 * Writes the corners of an IMAGE answer.
 */
void
pdfp_quad_encode(
	unsigned char bytes[PDFP_QUAD_BYTES],
	const float quad[8])
{
	size_t at;

	/* The four corners, each across then down. */
	for (at = 0U; at < 8U; at++)
		protocol_put_float(bytes + 4U * at, quad[at]);
}

/*
 * Reads the corners of an IMAGE answer.
 */
void
pdfp_quad_decode(
	const unsigned char bytes[PDFP_QUAD_BYTES],
	float quad[8])
{
	size_t at;

	/* The four corners, each across then down. */
	for (at = 0U; at < 8U; at++)
		quad[at] = protocol_get_float(bytes + 4U * at);
}

/*
 * Reports whether corners as read are usable.
 */
int
pdfp_quad_valid(
	const float quad[8])
{
	size_t at;

	/* Each number within the protocol's places; written so that a value that is not a number fails. */
	for (at = 0U; at < 8U; at++) {
		if (!(quad[at] >= -PDFP_PLACE_MAX && quad[at] <= PDFP_PLACE_MAX))
			return 0;
	}

	/* Succeeded: the corners may be used. */
	return 1;
}

/* Writes 32 bits, the low byte first. */
static void
protocol_put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* One byte at a time, so the machine's order does not matter. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

/* Reads 32 bits, the low byte first. */
static uint32_t
protocol_get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* One byte at a time. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;
	return value;
}

/* Writes a float as its 32 bits. */
static void
protocol_put_float(
	unsigned char *bytes,
	float value)
{
	uint32_t bits;

	/* The bits, read through memory so that no rule of types is broken. */
	memcpy(&bits, &value, sizeof(bits));
	protocol_put32(bytes, bits);
}

/* Reads a float from its 32 bits. */
static float
protocol_get_float(
	const unsigned char *bytes)
{
	uint32_t bits;
	float value;

	/* The bits, moved into the float through memory. */
	bits = protocol_get32(bytes);
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Reads the part every header has and the fields of its kind; 0, or -1 for another magic or version. */
static int
protocol_decode(
	const unsigned char *header,
	struct pdfp_message *message)
{
	uint32_t version;
	uint32_t low;
	uint32_t high;
	int difference;

	/* Nothing yet. */
	memset(message, 0, sizeof(*message));

	/* Refuses bytes that are not a header of this protocol. */
	difference = memcmp(header, protocol_magic, sizeof(protocol_magic));
	if (difference != 0)
		return -1;
	version = protocol_get32(header + 4);
	if (version != PDFP_VERSION)
		return -1;

	/* The part every message has. */
	message->kind = protocol_get32(header + 8);
	message->sequence = protocol_get32(header + 12);
	message->payload_length = protocol_get32(header + 16);

	/* The fields of the kind. */
	switch (message->kind) {
	case PDFP_OPEN:
		low = protocol_get32(header + 20);
		high = protocol_get32(header + 24);
		message->file_length = (uint64_t)low | ((uint64_t)high << 32);
		message->password_length = protocol_get32(header + 28);
		break;
	case PDFP_OPENED:
		message->status = protocol_get32(header + 20);
		message->page_count = protocol_get32(header + 24);
		break;
	case PDFP_SIZES:
	case PDFP_SIZES_REPLY:
		message->first = protocol_get32(header + 20);
		message->count = protocol_get32(header + 24);
		break;
	case PDFP_TILE:
		message->page = protocol_get32(header + 20);
		message->scale = protocol_get_float(header + 24);
		message->x = (int32_t)protocol_get32(header + 28);
		message->y = (int32_t)protocol_get32(header + 32);
		message->width = protocol_get32(header + 36);
		message->height = protocol_get32(header + 40);
		message->slot = protocol_get32(header + 44);
		break;
	case PDFP_TILE_REPLY:
		message->status = protocol_get32(header + 20);
		message->flags = protocol_get32(header + 24);
		message->blank = protocol_get32(header + 28);
		message->slot = protocol_get32(header + 32);
		message->page = protocol_get32(header + 36);
		break;
	case PDFP_LINKS:
	case PDFP_TEXT:
		message->page = protocol_get32(header + 20);
		break;
	case PDFP_LINKS_REPLY:
		message->status = protocol_get32(header + 20);
		message->page = protocol_get32(header + 24);
		message->count = protocol_get32(header + 28);
		message->uris_length = protocol_get32(header + 32);
		break;
	case PDFP_TEXT_REPLY:
		message->status = protocol_get32(header + 20);
		message->page = protocol_get32(header + 24);
		message->count = protocol_get32(header + 28);
		break;
	case PDFP_OUTLINE:
		/* It has no fields. */
		break;
	case PDFP_OUTLINE_REPLY:
		message->status = protocol_get32(header + 20);
		message->mode = protocol_get32(header + 24);
		message->count = protocol_get32(header + 28);
		message->titles_length = protocol_get32(header + 32);
		break;
	case PDFP_IMAGE:
		message->page = protocol_get32(header + 20);
		message->place_x = protocol_get_float(header + 24);
		message->place_y = protocol_get_float(header + 28);
		break;
	case PDFP_IMAGE_REPLY:
		message->status = protocol_get32(header + 20);
		message->page = protocol_get32(header + 24);
		message->found = protocol_get32(header + 28);
		break;
	default:
		break;
	}

	/* Succeeded: the caller checks the kind and its fields. */
	return 0;
}

/*
 * Checks that a header is the one its message encodes to, which holds when
 * the unused bytes are zero and the payload length is the kind's; 0, or -1.
 */
static int
protocol_check_header(
	const unsigned char *header,
	const struct pdfp_message *message)
{
	unsigned char expected[PDFP_HEADER_SIZE];
	int difference;

	/* The header this message is written as. */
	pdfp_encode(message, expected);
	difference = memcmp(header, expected, PDFP_HEADER_SIZE);
	if (difference != 0)
		return -1;

	/* Succeeded: nothing is in the header that the message does not say. */
	return 0;
}

/* Checks an OPENED's status and pages. */
static int
protocol_check_opened(
	const struct pdfp_message *message)
{
	/* A status of this version, and pages a document can have. */
	if (message->status > PDFP_UNSUPPORTED || message->page_count > PDFP_PAGES_MAX)
		return -1;

	/* A document that did not open has no pages. */
	if (message->status != PDFP_OK && message->page_count != 0U)
		return -1;
	return 0;
}

/* Checks a TILE_REPLY's status, flags, blank, slot and page. */
static int
protocol_check_tile_reply(
	const struct pdfp_message *message)
{
	/* A status of this version and flags it knows. */
	if (message->status > PDFP_UNSUPPORTED || (message->flags & ~PDFP_TILE_FLAGS_KNOWN) != 0U)
		return -1;

	/* A tile that was not drawn says nothing of its pixels. */
	if (message->blank > 1U)
		return -1;
	if (message->status != PDFP_OK && (message->blank != 0U || message->flags != 0U))
		return -1;

	/* A slot and a page there can be. */
	if (message->slot >= PDFP_SLOTS || message->page >= PDFP_PAGES_MAX)
		return -1;
	return 0;
}

/* Checks an OPEN's password length (a file too large is answered, not refused). */
static int
protocol_check_open(
	const struct pdfp_message *message)
{
	/* A password that fits. */
	if (message->password_length > PDFP_PASSWORD_MAX)
		return -1;
	return 0;
}

/* Checks the pages a SIZES or its answer names. */
static int
protocol_check_range(
	const struct pdfp_message *message)
{
	/* A count within one message, starting at a page a document can have. */
	if (message->count == 0U || message->count > PDFP_SIZES_MAX)
		return -1;
	if (message->first >= PDFP_PAGES_MAX)
		return -1;
	return 0;
}

/* Checks a TILE's page, size, slot and scale. */
static int
protocol_check_tile(
	const struct pdfp_message *message)
{
	/* A page a document can have. */
	if (message->page >= PDFP_PAGES_MAX)
		return -1;

	/* A tile no larger than a slot. */
	if (message->width == 0U || message->width > PDFP_TILE_WIDTH_MAX)
		return -1;
	if (message->height == 0U || message->height > PDFP_TILE_HEIGHT_MAX)
		return -1;
	if (message->slot >= PDFP_SLOTS)
		return -1;

	/* A scale in range, written so that a value that is not a number fails too. */
	if (!(message->scale >= PDFP_SCALE_MIN && message->scale <= PDFP_SCALE_MAX))
		return -1;
	return 0;
}

/* Checks the page a LINKS or a TEXT names. */
static int
protocol_check_page(
	const struct pdfp_message *message)
{
	/* A page a document can have. */
	if (message->page >= PDFP_PAGES_MAX)
		return -1;
	return 0;
}

/* Checks a LINKS_REPLY's status, page, count and URIs; the counts are checked before any length is made of them. */
static int
protocol_check_links_reply(
	const struct pdfp_message *message)
{
	/* A status of this version that an open document can give, and a page there can be. */
	if (message->status > PDFP_UNSUPPORTED || message->status == PDFP_PASSWORD)
		return -1;
	if (message->page >= PDFP_PAGES_MAX)
		return -1;

	/* A page that was not read says nothing. */
	if (message->status != PDFP_OK && (message->count != 0U || message->uris_length != 0U))
		return -1;

	/* No more links or URIs than one answer has, and no URI without a link. */
	if (message->count > PDFP_LINKS_MAX || message->uris_length > PDFP_URIS_MAX)
		return -1;
	if (message->count == 0U && message->uris_length != 0U)
		return -1;
	return 0;
}

/* Checks a TEXT_REPLY's status, page and count. */
static int
protocol_check_text_reply(
	const struct pdfp_message *message)
{
	/* A status of this version that an open document can give, and a page there can be. */
	if (message->status > PDFP_UNSUPPORTED || message->status == PDFP_PASSWORD)
		return -1;
	if (message->page >= PDFP_PAGES_MAX)
		return -1;

	/* A page that was not read says nothing. */
	if (message->status != PDFP_OK && message->count != 0U)
		return -1;

	/* No more characters than one answer has. */
	if (message->count > PDFP_CHARACTERS_MAX)
		return -1;
	return 0;
}

/* Checks an OUTLINE_REPLY's status, mode, count and titles; the counts are checked before any length is made of them. */
static int
protocol_check_outline_reply(
	const struct pdfp_message *message)
{
	/* A status of this version that an open document can give, and a way of showing the reader has. */
	if (message->status > PDFP_UNSUPPORTED || message->status == PDFP_PASSWORD)
		return -1;
	if (message->mode > PDFP_PAGE_MODE_MAX)
		return -1;

	/* An outline that was not read says nothing. */
	if (message->status != PDFP_OK && (message->count != 0U || message->titles_length != 0U))
		return -1;

	/* No more rows or titles than one answer has, and no title without a row. */
	if (message->count > PDFP_ROWS_MAX || message->titles_length > PDFP_TITLES_MAX)
		return -1;
	if (message->count == 0U && message->titles_length != 0U)
		return -1;
	return 0;
}

/* Checks an IMAGE_REPLY's status, page and whether it found one. */
static int
protocol_check_image_reply(
	const struct pdfp_message *message)
{
	/* A status of this version that an open document can give, and a page there can be. */
	if (message->status > PDFP_UNSUPPORTED || message->status == PDFP_PASSWORD)
		return -1;
	if (message->page >= PDFP_PAGES_MAX)
		return -1;

	/* Found or not, and a page that was not read finds nothing. */
	if (message->found > 1U)
		return -1;
	if (message->status != PDFP_OK && message->found != 0U)
		return -1;
	return 0;
}

/* Checks the page and the point an IMAGE names. */
static int
protocol_check_image(
	const struct pdfp_message *message)
{
	/* A page a document can have. */
	if (message->page >= PDFP_PAGES_MAX)
		return -1;

	/* A point within the protocol's places, written so that a value that is not a number fails too. */
	if (!(message->place_x >= -PDFP_PLACE_MAX && message->place_x <= PDFP_PLACE_MAX))
		return -1;
	if (!(message->place_y >= -PDFP_PLACE_MAX && message->place_y <= PDFP_PLACE_MAX))
		return -1;
	return 0;
}

/* Whether a box's four numbers are places a page can have; written so that a value that is not a number fails. */
static int
protocol_box_valid(
	float left,
	float top,
	float right,
	float bottom)
{
	/* Each side within a page's largest size. */
	if (!(left >= 0.0f && left <= PDFP_SIDE_MAX))
		return 0;
	if (!(top >= 0.0f && top <= PDFP_SIDE_MAX))
		return 0;
	if (!(right >= 0.0f && right <= PDFP_SIDE_MAX))
		return 0;
	if (!(bottom >= 0.0f && bottom <= PDFP_SIDE_MAX))
		return 0;
	return 1;
}
