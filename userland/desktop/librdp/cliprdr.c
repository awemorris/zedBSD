/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text clipboard of MS-RDPECLIP, carried on the static channel "cliprdr":
 * its messages, what each side holds, and the change between UTF-16LE with
 * CR LF and UTF-8 with LF.
 *
 * Only CF_UNICODETEXT is taken.  A message that is short or does not add up is
 * dropped; it is never a reason to end the connection.  The text may be a
 * password, so it is never logged and the buffers that held it are erased.
 */

#include "cliprdr.h"

#include <string.h>

/* Message types of the CLIPRDR_HEADER. */
#define CLIP_MSG_MONITOR_READY		0x0001U
#define CLIP_MSG_FORMAT_LIST		0x0002U
#define CLIP_MSG_FORMAT_LIST_RESPONSE	0x0003U
#define CLIP_MSG_DATA_REQUEST		0x0004U
#define CLIP_MSG_DATA_RESPONSE		0x0005U
#define CLIP_MSG_CAPS			0x0007U

/* Message flags of a response. */
#define CLIP_RESPONSE_OK		0x0001U
#define CLIP_RESPONSE_FAIL		0x0002U

/* The CLIPRDR_HEADER, and the data that fits one message. */
#define CLIP_HEADER_SIZE		8U
#define CLIP_DATA_MAX			(RDP_CLIP_MESSAGE_MAX - CLIP_HEADER_SIZE)

/* The General Capability Set. */
#define CLIP_CAPSTYPE_GENERAL		0x0001U
#define CLIP_CAPS_GENERAL_SIZE		12U
#define CLIP_CAPS_VERSION_2		0x00000002U
#define CLIP_USE_LONG_NAMES		0x00000002U

/* The one format taken, and a short format name entry's size. */
#define CLIP_FORMAT_UNICODETEXT		13U
#define CLIP_SHORT_ENTRY_SIZE		36U

/* The most requests of the other side that are answered later. */
#define CLIP_WANTED_MAX			8U

/* The character that stands for bytes that are no character. */
#define CLIP_REPLACEMENT		0xFFFDU

static int send_message(struct rdp_clip *clip, uint16_t type, uint16_t flags, const uint8_t *data, size_t len);
static int send_caps(struct rdp_clip *clip);
static int send_format_list(struct rdp_clip *clip);
static int send_data_request(struct rdp_clip *clip);
static int take_monitor_ready(struct rdp_clip *clip);
static void take_caps(struct rdp_clip *clip, const uint8_t *body, size_t len);
static int take_format_list(struct rdp_clip *clip, const uint8_t *body, size_t len, int bad);
static int read_format_list(const struct rdp_clip *clip, const uint8_t *body, size_t len, int *has_text);
static int take_data_request(struct rdp_clip *clip, const uint8_t *body, size_t len);
static int take_data_response(struct rdp_clip *clip, uint16_t flags, const uint8_t *body, size_t len, int bad);
static void deliver_text(struct rdp_clip *clip, const uint8_t *body, size_t len);
static int build_text_response(struct rdp_buf *out, const char *text, size_t len);
static size_t text_to_utf8(const uint8_t *data, size_t len, uint8_t *out);
static size_t text_to_utf16(const uint8_t *text, size_t len, uint8_t *out);
static size_t decode_utf8(const uint8_t *text, size_t len, uint32_t *code);
static uint32_t get_u16(const uint8_t *data);
static uint32_t get_u32(const uint8_t *data);
static void put_u16(uint8_t *out, uint32_t value);
static void put_u32(uint8_t *out, uint32_t value);

/*
 * Sets up one side's clipboard with the operations of its owner.
 */
void
rdp_clip_init(
	struct rdp_clip *clip,
	const struct rdp_clip_ops *ops,
	void *ctx)
{
	/* Starts with nothing offered, asked or wanted. */
	memset(clip, 0, sizeof(*clip));
	clip->ops = ops;
	clip->ctx = ctx;
}

/*
 * Starts the server's side: sends its capabilities and the monitor ready
 * message.  The clipboard is ready once the client's first format list comes.
 */
int
rdp_clip_start(
	struct rdp_clip *clip)
{
	int error;

	/* From here on this state is the server's. */
	clip->server = 1;
	error = send_caps(clip);
	if (error != RDP_OK)
		return error;

	/* Asks the client to answer with its formats. */
	error = send_message(clip, CLIP_MSG_MONITOR_READY, 0U, NULL, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the start is out. */
	return RDP_OK;
}

/*
 * Takes one whole message of the channel.
 *
 * A message that does not add up is dropped, except that a format list is
 * refused and an awaited text is reported missing.  Only a failure to send
 * is returned.
 */
int
rdp_clip_feed(
	struct rdp_clip *clip,
	const uint8_t *msg,
	size_t len,
	int cut)
{
	const uint8_t *body;
	uint32_t type;
	uint32_t flags;
	uint32_t data_len;
	size_t room;
	size_t body_len;
	int bad;
	int error;

	/* A message without a whole header says nothing. */
	if (len < CLIP_HEADER_SIZE)
		return RDP_OK;

	/* Reads the header. */
	type = get_u16(msg);
	flags = get_u16(msg + 2U);
	data_len = get_u32(msg + 4U);
	body = msg + CLIP_HEADER_SIZE;
	room = len - CLIP_HEADER_SIZE;

	/* A message that was cut, or that claims more than came, is wrong; bytes past its data are not looked at. */
	bad = 0;
	body_len = room;
	if (cut != 0) {
		bad = 1;
	} else if (data_len > room) {
		bad = 1;
	} else {
		body_len = data_len;
	}

	/* Takes the message by its type; a type of no concern is ignored. */
	error = RDP_OK;
	switch (type) {
	case CLIP_MSG_MONITOR_READY:
		/* Only a server sends it, so the server's side does not take it. */
		if (bad == 0 && clip->server == 0)
			error = take_monitor_ready(clip);

		break;
	case CLIP_MSG_CAPS:
		/* Reads what the other side can do. */
		if (bad == 0)
			take_caps(clip, body, body_len);

		break;
	case CLIP_MSG_FORMAT_LIST:
		/* A list is answered even when it is wrong. */
		error = take_format_list(clip, body, body_len, bad);
		break;
	case CLIP_MSG_FORMAT_LIST_RESPONSE:
		/* A refused list leaves the other side with nothing of ours. */
		if (bad == 0 && (flags & CLIP_RESPONSE_FAIL) != 0U)
			clip->local_text = 0;

		break;
	case CLIP_MSG_DATA_REQUEST:
		/* Takes a request for the text held. */
		if (bad == 0)
			error = take_data_request(clip, body, body_len);

		break;
	case CLIP_MSG_DATA_RESPONSE:
		/* Takes the answer to our request, even a wrong one. */
		error = take_data_response(clip, (uint16_t)flags, body, body_len, bad);
		break;
	default:
		break;
	}

	/* Reports a send that failed. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message was taken or dropped. */
	return RDP_OK;
}

/*
 * Records whether this side holds text, and tells the other side once ready.
 */
int
rdp_clip_offer(
	struct rdp_clip *clip,
	int has_text)
{
	int error;

	/* Remembers what is offered, also before the channel is ready. */
	clip->local_text = 0;
	if (has_text != 0)
		clip->local_text = 1;

	/* Says nothing before the channel is ready. */
	if (clip->ready == 0)
		return RDP_OK;

	/* Lists the formats now held. */
	error = send_format_list(clip);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the other side knows what is offered. */
	return RDP_OK;
}

/*
 * Asks the other side for its text; the answer comes to the text operation.
 */
int
rdp_clip_request(
	struct rdp_clip *clip)
{
	int error;

	/* Nothing can be asked before the channel is ready. */
	if (clip->ready == 0)
		return RDP_OK;

	/* An answer still on its way is for an older request: drop it and ask again when it comes. */
	if (clip->asked != 0) {
		clip->again = 1;
		return RDP_OK;
	}

	/* Asks for the text and waits for it. */
	clip->asked = 1;
	error = send_data_request(clip);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the request is out. */
	return RDP_OK;
}

/*
 * Answers every request of the other side with text, or refuses them when text
 * is NULL, too long, or cannot be prepared.
 */
int
rdp_clip_send(
	struct rdp_clip *clip,
	const char *text,
	size_t len)
{
	struct rdp_buf response;
	unsigned count;
	unsigned i;
	int built;
	int error;

	/* Nothing is sent when the other side did not ask. */
	count = clip->wanted;
	clip->wanted = 0U;
	if (count == 0U)
		return RDP_OK;

	/* Builds the one response that answers them all. */
	rdp_buf_init(&response);
	built = build_text_response(&response, text, len);

	/* Sends it once for each request, or a refusal when there is no text to give. */
	error = RDP_OK;
	for (i = 0U; i < count && error == RDP_OK; i++) {
		if (built == RDP_OK) {
			error = clip->ops->send(clip->ctx, response.data, response.len);
		} else {
			error = send_message(clip, CLIP_MSG_DATA_RESPONSE, CLIP_RESPONSE_FAIL, NULL, 0U);
		}
	}

	/* Erases the response: the text may be a password. */
	rdp_buf_wipe(&response);

	/* Reports a send that failed. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: every request has its answer. */
	return RDP_OK;
}

/* Sends one message made of a header and a short body. */
static int
send_message(
	struct rdp_clip *clip,
	uint16_t type,
	uint16_t flags,
	const uint8_t *data,
	size_t len)
{
	struct rdp_buf msg;
	uint8_t header[CLIP_HEADER_SIZE];
	int error;

	/* Writes the header. */
	put_u16(header, type);
	put_u16(header + 2U, flags);
	put_u32(header + 4U, (uint32_t)len);
	rdp_buf_init(&msg);
	error = rdp_buf_append(&msg, header, sizeof(header));

	/* Appends the body, when there is one. */
	if (error == RDP_OK && len > 0U)
		error = rdp_buf_append(&msg, data, len);

	/* Hands the message to the channel. */
	if (error == RDP_OK)
		error = clip->ops->send(clip->ctx, msg.data, msg.len);

	/* Frees the message and reports a send that failed. */
	rdp_buf_free(&msg);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is out. */
	return RDP_OK;
}

/* Sends this side's capabilities: long format names, and nothing about files. */
static int
send_caps(
	struct rdp_clip *clip)
{
	uint8_t body[4U + CLIP_CAPS_GENERAL_SIZE];
	int error;

	/* One general capability set. */
	put_u16(body, 1U);
	put_u16(body + 2U, 0U);
	put_u16(body + 4U, CLIP_CAPSTYPE_GENERAL);
	put_u16(body + 6U, CLIP_CAPS_GENERAL_SIZE);
	put_u32(body + 8U, CLIP_CAPS_VERSION_2);
	put_u32(body + 12U, CLIP_USE_LONG_NAMES);
	error = send_message(clip, CLIP_MSG_CAPS, 0U, body, sizeof(body));
	if (error != RDP_OK)
		return error;

	/* Succeeded: the capabilities are out. */
	return RDP_OK;
}

/* Sends the list of formats held: Unicode text or nothing. */
static int
send_format_list(
	struct rdp_clip *clip)
{
	uint8_t entry[CLIP_SHORT_ENTRY_SIZE];
	size_t len;
	int error;

	/* One entry with an empty name: two bytes when names are long, 32 when short. */
	memset(entry, 0, sizeof(entry));
	put_u32(entry, CLIP_FORMAT_UNICODETEXT);
	len = 0U;
	if (clip->local_text != 0) {
		len = CLIP_SHORT_ENTRY_SIZE;
		if (clip->long_names != 0)
			len = 6U;
	}

	/* Sends the list. */
	error = send_message(clip, CLIP_MSG_FORMAT_LIST, 0U, entry, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the list is out. */
	return RDP_OK;
}

/* Sends a request for the other side's Unicode text. */
static int
send_data_request(
	struct rdp_clip *clip)
{
	uint8_t body[4];
	int error;

	/* Names the one format taken. */
	put_u32(body, CLIP_FORMAT_UNICODETEXT);
	error = send_message(clip, CLIP_MSG_DATA_REQUEST, 0U, body, sizeof(body));
	if (error != RDP_OK)
		return error;

	/* Succeeded: the request is out. */
	return RDP_OK;
}

/*
 * Takes the Monitor Ready of the server: answers with the capabilities, when
 * the server sent its own, and with the formats held, then reports ready.  A
 * second one starts the clipboard over, so what either side waited for is gone.
 */
static int
take_monitor_ready(
	struct rdp_clip *clip)
{
	int waited;
	int error;

	/* Forgets the requests from before: neither side answers them any more. */
	waited = clip->asked;
	clip->asked = 0;
	clip->again = 0;
	clip->wanted = 0U;
	if (waited != 0)
		clip->ops->text(clip->ctx, NULL, 0U);

	/* A server that sent no capabilities is sent none. */
	if (clip->peer_caps != 0) {
		error = send_caps(clip);
		if (error != RDP_OK)
			return error;
	}

	/* The formats held now may be asked for from here on. */
	clip->ready = 1;
	error = send_format_list(clip);
	if (error != RDP_OK)
		return error;

	/* Tells the owner that the clipboard is ready. */
	clip->ops->ready(clip->ctx);

	/* Succeeded: the clipboard is in use. */
	return RDP_OK;
}

/* Reads the other side's capabilities: only whether names are long matters. */
static void
take_caps(
	struct rdp_clip *clip,
	const uint8_t *body,
	size_t len)
{
	uint32_t sets;
	uint32_t type;
	uint32_t set_len;
	uint32_t flags;
	uint32_t i;
	size_t at;

	/* Without a general set, no flag is set. */
	clip->peer_caps = 1;
	clip->long_names = 0;
	if (len < 4U)
		return;

	/* Walks the sets; a count larger than the data ends at the data. */
	sets = get_u16(body);
	at = 4U;
	for (i = 0U; i < sets; i++) {
		if (len - at < 4U)
			break;

		/* Reads the set's type and length. */
		type = get_u16(body + at);
		set_len = get_u16(body + at + 2U);

		/* A set shorter than its own header, or longer than what is left, ends the walk. */
		if (set_len < 4U || set_len > len - at)
			break;

		/* Looks for the long-name flag in the general set. */
		if (type == CLIP_CAPSTYPE_GENERAL && set_len >= CLIP_CAPS_GENERAL_SIZE) {
			flags = get_u32(body + at + 8U);
			if ((flags & CLIP_USE_LONG_NAMES) != 0U)
				clip->long_names = 1;
		}

		/* Goes on to the next set. */
		at += set_len;
	}
}

/* Answers a format list and reports whether the other side holds text. */
static int
take_format_list(
	struct rdp_clip *clip,
	const uint8_t *body,
	size_t len,
	int bad)
{
	uint16_t response;
	int has_text;
	int readable;
	int error;

	/* Reads the list; a list that cannot be read holds no text. */
	has_text = 0;
	readable = 0;
	if (bad == 0)
		readable = read_format_list(clip, body, len, &has_text);

	/* Refuses a list that could not be read. */
	response = CLIP_RESPONSE_OK;
	if (readable == 0) {
		response = CLIP_RESPONSE_FAIL;
		has_text = 0;
	}

	/* Answers before the owner hears of it, so that its request comes after the answer. */
	error = send_message(clip, CLIP_MSG_FORMAT_LIST_RESPONSE, response, NULL, 0U);
	if (error != RDP_OK)
		return error;

	/* The client's first list ends the server's initialization: what the server holds is listed now. */
	if (clip->server != 0 && clip->ready == 0) {
		clip->ready = 1;
		if (clip->local_text != 0) {
			error = send_format_list(clip);
			if (error != RDP_OK)
				return error;
		}

		/* Tells the owner that the clipboard is ready. */
		clip->ops->ready(clip->ctx);
	}

	/* Tells the owner whether the other side holds text. */
	clip->ops->offer(clip->ctx, has_text);

	/* Succeeded: the offer is taken. */
	return RDP_OK;
}

/*
 * Reads a format list in the form both sides agreed on.  Returns 0 when it
 * does not add up.
 */
static int
read_format_list(
	const struct rdp_clip *clip,
	const uint8_t *body,
	size_t len,
	int *has_text)
{
	uint32_t format;
	uint32_t unit;
	size_t at;

	/* Short names are entries of one size: the ID and 32 bytes of name. */
	if (clip->long_names == 0) {
		if (len % CLIP_SHORT_ENTRY_SIZE != 0U)
			return 0;

		/* Looks for the Unicode text format among the entries. */
		for (at = 0U; at < len; at += CLIP_SHORT_ENTRY_SIZE) {
			format = get_u32(body + at);
			if (format == CLIP_FORMAT_UNICODETEXT)
				*has_text = 1;
		}

		/* Succeeded: the entries are whole. */
		return 1;
	}

	/* Long names follow their ID and end with a zero code unit. */
	at = 0U;
	while (at < len) {
		if (len - at < 4U)
			return 0;

		/* Reads the format ID, then skips its name. */
		format = get_u32(body + at);
		at += 4U;
		do {
			if (len - at < 2U)
				return 0;

			/* Takes one code unit of the name. */
			unit = get_u16(body + at);
			at += 2U;
		} while (unit != 0U);
		if (format == CLIP_FORMAT_UNICODETEXT)
			*has_text = 1;
	}

	/* Succeeded: every entry is whole. */
	return 1;
}

/* Takes the other side's request: the owner answers it, or it is refused at once. */
static int
take_data_request(
	struct rdp_clip *clip,
	const uint8_t *body,
	size_t len)
{
	uint32_t format;
	int error;

	/* A request without a format says nothing. */
	if (len < 4U)
		return RDP_OK;

	/* Reads the format asked for. */
	format = get_u32(body);

	/* Only the text held is given, and only a few requests may wait for it. */
	if (format == CLIP_FORMAT_UNICODETEXT && clip->local_text != 0 && clip->wanted < CLIP_WANTED_MAX) {
		clip->wanted++;
		clip->ops->request(clip->ctx);

		/* Succeeded: the owner answers the request. */
		return RDP_OK;
	}

	/* Refuses the rest. */
	error = send_message(clip, CLIP_MSG_DATA_RESPONSE, CLIP_RESPONSE_FAIL, NULL, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the request is refused. */
	return RDP_OK;
}

/* Takes the answer to our request, or drops it when it is old or was not asked for. */
static int
take_data_response(
	struct rdp_clip *clip,
	uint16_t flags,
	const uint8_t *body,
	size_t len,
	int bad)
{
	int failed;
	int error;

	/* An answer no request waits for is ignored. */
	if (clip->asked == 0)
		return RDP_OK;

	/* An old answer is not looked at: the request goes out again. */
	if (clip->again != 0) {
		clip->again = 0;
		error = send_data_request(clip);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the request went out again. */
		return RDP_OK;
	}

	/* The request is answered now, so the owner may ask again from its callback. */
	clip->asked = 0;
	failed = 0;
	if (bad != 0) {
		failed = 1;
	} else if ((flags & CLIP_RESPONSE_OK) == 0U) {
		failed = 1;
	} else if ((flags & CLIP_RESPONSE_FAIL) != 0U) {
		failed = 1;
	}

	/* Hands over the text, or says that there is none. */
	if (failed != 0) {
		clip->ops->text(clip->ctx, NULL, 0U);
	} else {
		deliver_text(clip, body, len);
	}

	/* Succeeded: the answer is taken. */
	return RDP_OK;
}

/* Converts a received text and hands it to the owner, or NULL when it cannot. */
static void
deliver_text(
	struct rdp_clip *clip,
	const uint8_t *body,
	size_t len)
{
	struct rdp_buf text;
	size_t size;
	int error;

	/* Measures the UTF-8 first, so that one allocation holds it and none is copied aside. */
	size = text_to_utf8(body, len, NULL);
	rdp_buf_init(&text);
	error = RDP_ERR_NOMEM;
	if (size <= CLIP_DATA_MAX)
		error = rdp_buf_reserve(&text, size + 1U);

	/* Reports no text when none can be held. */
	if (error != RDP_OK) {
		clip->ops->text(clip->ctx, NULL, 0U);
		return;
	}

	/* Converts, hands over and erases. */
	text_to_utf8(body, len, text.data);
	text.data[size] = 0U;
	clip->ops->text(clip->ctx, (const char *)text.data, size);
	rdp_buf_wipe(&text);
}

/*
 * Builds the response that carries text: the header, UTF-16LE with CR LF line
 * ends, and a zero code unit.  Anything but RDP_OK means a refusal is sent.
 */
static int
build_text_response(
	struct rdp_buf *out,
	const char *text,
	size_t len)
{
	uint8_t *data;
	size_t size;
	int error;

	/* No text, or more than is ever offered, is refused. */
	if (text == NULL || len > RDP_CLIP_TEXT_MAX)
		return RDP_ERR_INVAL;

	/* Measures the text; with its terminator it must fit one message. */
	size = text_to_utf16((const uint8_t *)text, len, NULL);
	if (size > CLIP_DATA_MAX - 2U)
		return RDP_ERR_INVAL;

	/* Takes the whole message at once, so that no copy of the text is left behind by growth. */
	error = rdp_buf_reserve(out, CLIP_HEADER_SIZE + size + 2U);
	if (error != RDP_OK)
		return error;

	/* Writes the header, the converted text and its terminator. */
	data = out->data;
	put_u16(data, CLIP_MSG_DATA_RESPONSE);
	put_u16(data + 2U, CLIP_RESPONSE_OK);
	put_u32(data + 4U, (uint32_t)(size + 2U));
	text_to_utf16((const uint8_t *)text, len, data + CLIP_HEADER_SIZE);
	put_u16(data + CLIP_HEADER_SIZE + size, 0U);
	out->len = CLIP_HEADER_SIZE + size + 2U;

	/* Succeeded: the response is ready. */
	return RDP_OK;
}

/*
 * Writes len bytes of UTF-16LE as UTF-8 up to the first zero code unit, with
 * every CR LF and lone CR made LF and every unpaired surrogate U+FFFD; an odd
 * last byte is dropped.  Returns the size; a NULL out only measures.
 */
static size_t
text_to_utf8(
	const uint8_t *data,
	size_t len,
	uint8_t *out)
{
	uint32_t code;
	uint32_t next;
	size_t units;
	size_t at;
	size_t used;
	size_t count;
	uint8_t encoded[4];

	/* Counts the whole code units. */
	units = len / 2U;
	used = 0U;

	/* Takes one character at a time. */
	for (at = 0U; at < units; at++) {
		code = get_u16(data + at * 2U);
		if (code == 0U)
			break;

		/* The unit after this one, or 0 at the end. */
		next = 0U;
		if (at + 1U < units)
			next = get_u16(data + at * 2U + 2U);

		/* A CR before LF goes away; a lone one ends the line. */
		if (code == '\r') {
			if (next == '\n')
				continue;

			/* A lone CR becomes the line end itself. */
			code = '\n';
		}

		/* A surrogate pair is one character; a surrogate alone is none. */
		if (code >= 0xD800U && code <= 0xDBFFU && next >= 0xDC00U && next <= 0xDFFFU) {
			code = 0x10000U + ((code - 0xD800U) << 10) + (next - 0xDC00U);
			at++;
		} else if (code >= 0xD800U && code <= 0xDFFFU) {
			code = CLIP_REPLACEMENT;
		}

		/* The character as UTF-8. */
		if (code < 0x80U) {
			encoded[0] = (uint8_t)code;
			count = 1U;
		} else if (code < 0x800U) {
			encoded[0] = (uint8_t)(0xC0U | (code >> 6));
			encoded[1] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 2U;
		} else if (code < 0x10000U) {
			encoded[0] = (uint8_t)(0xE0U | (code >> 12));
			encoded[1] = (uint8_t)(0x80U | ((code >> 6) & 0x3FU));
			encoded[2] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 3U;
		} else {
			encoded[0] = (uint8_t)(0xF0U | (code >> 18));
			encoded[1] = (uint8_t)(0x80U | ((code >> 12) & 0x3FU));
			encoded[2] = (uint8_t)(0x80U | ((code >> 6) & 0x3FU));
			encoded[3] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 4U;
		}

		/* Writes the bytes, unless only measuring. */
		if (out != NULL)
			memcpy(out + used, encoded, count);

		/* Counts the bytes. */
		used += count;
	}

	/* Succeeded: the size of the UTF-8. */
	return used;
}

/*
 * Writes len bytes of UTF-8 as UTF-16LE with every LF not after CR made CR LF
 * and every ill-formed sequence U+FFFD.  Returns the size in bytes; a NULL out
 * only measures.
 */
static size_t
text_to_utf16(
	const uint8_t *text,
	size_t len,
	uint8_t *out)
{
	uint32_t code;
	uint32_t units[2];
	size_t at;
	size_t used;
	size_t count;
	size_t i;
	int after_cr;

	/* Starts at the first byte, with no CR before it. */
	at = 0U;
	used = 0U;
	after_cr = 0;

	/* Takes one character at a time. */
	while (at < len) {
		at += decode_utf8(text + at, len - at, &code);

		/* The other side's line ends are CR LF. */
		count = 1U;
		units[0] = code;
		if (code == '\n' && after_cr == 0) {
			units[0] = '\r';
			units[1] = '\n';
			count = 2U;
		} else if (code >= 0x10000U) {
			units[0] = 0xD800U | ((code - 0x10000U) >> 10);
			units[1] = 0xDC00U | ((code - 0x10000U) & 0x3FFU);
			count = 2U;
		}

		/* Remembers a CR, so that the LF after it is not given another. */
		after_cr = 0;
		if (code == '\r')
			after_cr = 1;

		/* Writes the units. */
		for (i = 0U; i < count; i++) {
			if (out != NULL)
				put_u16(out + used, units[i]);

			/* Counts the unit's two bytes. */
			used += 2U;
		}
	}

	/* Succeeded: the size of the UTF-16. */
	return used;
}

/*
 * Reads one character of UTF-8, len being at least 1.  Returns the bytes taken:
 * an ill-formed sequence is U+FFFD and takes its good bytes, at least one.
 */
static size_t
decode_utf8(
	const uint8_t *text,
	size_t len,
	uint32_t *code)
{
	uint32_t value;
	uint32_t least;
	size_t count;
	size_t at;

	/* The first byte says how long the character is and how small it may be. */
	if (text[0] < 0x80U) {
		*code = text[0];
		return 1U;
	} else if ((text[0] & 0xE0U) == 0xC0U) {
		value = text[0] & 0x1FU;
		count = 2U;
		least = 0x80U;
	} else if ((text[0] & 0xF0U) == 0xE0U) {
		value = text[0] & 0x0FU;
		count = 3U;
		least = 0x800U;
	} else if ((text[0] & 0xF8U) == 0xF0U) {
		value = text[0] & 0x07U;
		count = 4U;
		least = 0x10000U;
	} else {
		*code = CLIP_REPLACEMENT;
		return 1U;
	}

	/* A missing or wrong continuation byte ends the sequence before it. */
	for (at = 1U; at < count; at++) {
		if (at >= len || (text[at] & 0xC0U) != 0x80U) {
			*code = CLIP_REPLACEMENT;
			return at;
		}

		/* Takes the six bits of the continuation byte. */
		value = (value << 6) | (text[at] & 0x3FU);
	}

	/* No longer form than needed, no surrogate, nothing past U+10FFFF. */
	if (value < least || value > 0x10FFFFU || (value >= 0xD800U && value <= 0xDFFFU)) {
		*code = CLIP_REPLACEMENT;
		return 1U;
	}

	/* Gives the character. */
	*code = value;

	/* Succeeded: one character. */
	return count;
}

/* Reads two bytes, the low one first. */
static uint32_t
get_u16(
	const uint8_t *data)
{
	/* The two bytes as one number. */
	return (uint32_t)data[0] | ((uint32_t)data[1] << 8);
}

/* Reads four bytes, the low one first. */
static uint32_t
get_u32(
	const uint8_t *data)
{
	/* The four bytes as one number. */
	return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

/* Writes two bytes, the low one first. */
static void
put_u16(
	uint8_t *out,
	uint32_t value)
{
	/* The low byte first. */
	out[0] = (uint8_t)value;
	out[1] = (uint8_t)(value >> 8);
}

/* Writes four bytes, the low one first. */
static void
put_u32(
	uint8_t *out,
	uint32_t value)
{
	/* The low byte first. */
	out[0] = (uint8_t)value;
	out[1] = (uint8_t)(value >> 8);
	out[2] = (uint8_t)(value >> 16);
	out[3] = (uint8_t)(value >> 24);
}
