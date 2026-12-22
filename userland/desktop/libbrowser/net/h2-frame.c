/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frame codec of HTTP/2 (net/h2-frame.h): reading a frame's header
 * and its padded content, and writing whole frames.
 */

#include "net/h2-frame.h"

#include <errno.h>
#include <string.h>

/*
 * The bits of the 24-bit length field of a frame (RFC 9113 4.1).
 * Value referenced: RFC 9113 section 4.1 (the frame layout).
 */
#define FRAME_LENGTH_MASK	0x00ffffffU

/*
 * The bits of a stream identifier: the bit above them is reserved and is
 * 0 when sent (RFC 9113 4.1).
 * Value referenced: RFC 9113 section 4.1 (the frame layout).
 */
#define FRAME_STREAM_MASK	0x7fffffffU

/*
 * The exclusive bit of the priority fields of HEADERS, the top bit of the
 * dependency's octets (RFC 9113 6.2).
 * Value referenced: RFC 9113 section 6.2 (the HEADERS frame format).
 */
#define FRAME_EXCLUSIVE_BIT	0x80000000U

/*
 * The most SETTINGS entries one frame holds so that it fits H2_FRAME_SIZE_MIN
 * octets, which every peer accepts.
 * Value referenced: RFC 9113 sections 4.2 and 6.5.1.
 */
#define FRAME_SETTINGS_MAX	(H2_FRAME_SIZE_MIN / H2_SETTING_SIZE)

static int frame_append(struct wb_buffer *out, unsigned type, unsigned flags, uint32_t stream, const uint8_t *prefix, size_t prefix_size, const uint8_t *payload, size_t payload_size);
static void frame_store_u32(uint8_t *bytes, uint32_t value);

/*
 * Reads a frame's header from its first nine octets.
 */
void
h2_frame_read_header(
	const uint8_t bytes[H2_FRAME_HEADER],
	struct h2_frame_header *header)
{
	/* The 24-bit length, most significant octet first. */
	header->length = ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | (uint32_t)bytes[2];

	/* The type and the flags are one octet each. */
	header->type = bytes[3];
	header->flags = bytes[4];

	/* The stream identifier, without the reserved bit. */
	header->stream = h2_frame_read_u31(bytes + 5);
}

/*
 * Writes a frame's header into nine octets.
 */
void
h2_frame_put_header(
	uint8_t bytes[H2_FRAME_HEADER],
	const struct h2_frame_header *header)
{
	uint32_t length;

	/* The length, cut to 24 bits, most significant octet first. */
	length = header->length & FRAME_LENGTH_MASK;
	bytes[0] = (uint8_t)(length >> 16);
	bytes[1] = (uint8_t)(length >> 8);
	bytes[2] = (uint8_t)length;

	/* The type and the flags. */
	bytes[3] = header->type;
	bytes[4] = header->flags;

	/* The stream identifier, cut to 31 bits so that the reserved bit is 0. */
	frame_store_u32(bytes + 5, header->stream & FRAME_STREAM_MASK);
}

/*
 * Reads a 32-bit big-endian value.
 */
uint32_t
h2_frame_read_u32(
	const uint8_t bytes[4])
{
	/* Four octets, most significant first. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/*
 * Reads a 31-bit big-endian value without its reserved bit.
 */
uint32_t
h2_frame_read_u31(
	const uint8_t bytes[4])
{
	/* Four octets, the reserved bit cleared. */
	return h2_frame_read_u32(bytes) & FRAME_STREAM_MASK;
}

/*
 * Finds the content of a DATA or HEADERS frame's payload.
 */
uint32_t
h2_frame_content(
	const struct h2_frame_header *header,
	const uint8_t *payload,
	const uint8_t **content,
	size_t *size)
{
	size_t length;
	size_t skip;
	size_t padding;

	/* An error leaves nothing: no content. */
	*content = NULL;
	*size = 0;

	/* Other frame types, and DATA and HEADERS without padding or priority, have the whole payload as content. */
	length = (size_t)header->length;
	skip = 0;
	padding = 0;

	/* The Pad Length octet of a padded DATA or HEADERS frame, which must be there. */
	if ((header->type == H2_DATA || header->type == H2_HEADERS) && (header->flags & H2_FLAG_PADDED) != 0U) {
		if (length < 1U || payload == NULL)
			return H2_FRAME_SIZE_ERROR;
		padding = (size_t)payload[0];
		skip = 1U;
	}

	/* The priority fields of HEADERS, which are skipped but must be there. */
	if (header->type == H2_HEADERS && (header->flags & H2_FLAG_PRIORITY) != 0U)
		skip += H2_PRIORITY_SIZE;

	/* A payload too short for the fields before the content. */
	if (length < skip)
		return H2_FRAME_SIZE_ERROR;

	/* Padding that is longer than what is left after those fields. */
	if (padding > length - skip)
		return H2_PROTOCOL_ERROR;

	/* The content is what lies between those fields and the padding. */
	*size = length - skip - padding;
	if (payload != NULL)
		*content = payload + skip;
	return 0;
}

/*
 * Appends a SETTINGS frame.
 */
int
h2_frame_write_settings(
	struct wb_buffer *out,
	const uint16_t *ids,
	const uint32_t *values,
	size_t count)
{
	uint8_t entries[FRAME_SETTINGS_MAX * H2_SETTING_SIZE];
	size_t index;
	size_t offset;

	/* Refuses a frame that does not fit every peer, and entries that are not there. */
	if (out == NULL || count > FRAME_SETTINGS_MAX || (count > 0U && (ids == NULL || values == NULL)))
		return EINVAL;

	/* Lays the entries out in order: a 16-bit identifier and a 32-bit value each. */
	offset = 0;
	for (index = 0; index < count; index++) {
		entries[offset] = (uint8_t)(ids[index] >> 8);
		entries[offset + 1U] = (uint8_t)ids[index];
		frame_store_u32(entries + offset + 2U, values[index]);
		offset += H2_SETTING_SIZE;
	}

	/* Appends the frame on stream 0. */
	return frame_append(out, H2_SETTINGS, 0U, 0U, NULL, 0, entries, offset);
}

/*
 * Appends a SETTINGS acknowledgement.
 */
int
h2_frame_write_settings_ack(
	struct wb_buffer *out)
{
	/* Refuses a missing buffer. */
	if (out == NULL)
		return EINVAL;

	/* An empty SETTINGS with the ACK flag on stream 0. */
	return frame_append(out, H2_SETTINGS, H2_FLAG_ACK, 0U, NULL, 0, NULL, 0);
}

/*
 * Appends a PING frame or its answer.
 */
int
h2_frame_write_ping(
	struct wb_buffer *out,
	int ack,
	const uint8_t opaque[H2_PING_SIZE])
{
	/* Refuses an ACK that is neither 0 nor 1, and opaque data that is not there. */
	if (out == NULL || opaque == NULL || (ack != 0 && ack != 1))
		return EINVAL;

	/* The eight octets on stream 0, with the ACK flag for an answer. */
	return frame_append(out, H2_PING, ack == 1 ? H2_FLAG_ACK : 0U, 0U, NULL, 0, opaque, H2_PING_SIZE);
}

/*
 * Appends a GOAWAY frame.
 */
int
h2_frame_write_goaway(
	struct wb_buffer *out,
	uint32_t last_stream,
	uint32_t code)
{
	uint8_t payload[8];

	/* Refuses a last stream that is not a stream identifier. */
	if (out == NULL || last_stream > H2_STREAM_MAX)
		return EINVAL;

	/* The last stream (reserved bit 0) and the error code. */
	frame_store_u32(payload, last_stream);
	frame_store_u32(payload + 4, code);

	/* Appends the frame on stream 0, with no debug data. */
	return frame_append(out, H2_GOAWAY, 0U, 0U, NULL, 0, payload, sizeof(payload));
}

/*
 * Appends a RST_STREAM frame.
 */
int
h2_frame_write_rst_stream(
	struct wb_buffer *out,
	uint32_t stream,
	uint32_t code)
{
	uint8_t payload[4];

	/* Refuses stream 0 and a value that is not a stream identifier. */
	if (out == NULL || stream == 0U || stream > H2_STREAM_MAX)
		return EINVAL;

	/* The error code. */
	frame_store_u32(payload, code);

	/* Appends the frame. */
	return frame_append(out, H2_RST_STREAM, 0U, stream, NULL, 0, payload, sizeof(payload));
}

/*
 * Appends a PRIORITY_UPDATE frame.
 */
int
h2_frame_write_priority_update(
	struct wb_buffer *out,
	uint32_t prioritized,
	const uint8_t *value,
	size_t length)
{
	uint8_t prefix[4];

	/* Refuses stream 0 as the one prioritized, and a value empty or too long. */
	if (out == NULL || prioritized == 0U || prioritized > H2_STREAM_MAX)
		return EINVAL;
	if (value == NULL || length == 0U || length > H2_PRIORITY_VALUE_MAX)
		return EINVAL;

	/* The Prioritized Stream ID (the reserved bit 0), then the value, on stream 0. */
	frame_store_u32(prefix, prioritized);
	return frame_append(out, H2_PRIORITY_UPDATE, 0U, 0U, prefix, sizeof(prefix), value, length);
}

/*
 * Appends a WINDOW_UPDATE frame.
 */
int
h2_frame_write_window_update(
	struct wb_buffer *out,
	uint32_t stream,
	uint32_t increment)
{
	uint8_t payload[4];

	/* Refuses a stream that is not an identifier and an increment outside 1 to 2^31 - 1. */
	if (out == NULL || stream > H2_STREAM_MAX || increment == 0U || increment > H2_WINDOW_MAX)
		return EINVAL;

	/* The increment, with the reserved bit 0. */
	frame_store_u32(payload, increment);

	/* Appends the frame; stream 0 is the connection. */
	return frame_append(out, H2_WINDOW_UPDATE, 0U, stream, NULL, 0, payload, sizeof(payload));
}

/*
 * Appends a field block as a HEADERS frame and its CONTINUATION frames.
 */
int
h2_frame_write_headers(
	struct wb_buffer *out,
	uint32_t stream,
	int end_stream,
	const struct h2_priority_fields *priority,
	const uint8_t *block,
	size_t size,
	size_t max_frame)
{
	uint8_t fields[H2_PRIORITY_SIZE];
	size_t start;
	size_t prefix_size;
	size_t first;
	size_t rest;
	size_t frames;
	size_t chunk;
	size_t done;
	unsigned flags;
	int error;

	/* Refuses what is outside the ranges: the stream, the flag, the block, the frame size and the priority. */
	if (out == NULL || stream == 0U || stream > H2_STREAM_MAX || (end_stream != 0 && end_stream != 1))
		return EINVAL;
	if (block == NULL && size > 0U)
		return EINVAL;
	if (max_frame < H2_FRAME_SIZE_MIN || max_frame > H2_FRAME_SIZE_MAX)
		return EINVAL;
	if (priority != NULL && ((priority->exclusive != 0 && priority->exclusive != 1) || priority->dependency > H2_STREAM_MAX))
		return EINVAL;

	/* A block too large to count the frames of is not stored. */
	if (size > ((size_t)-1) / 4U)
		return ENOMEM;

	/* The priority fields: the exclusive bit and the dependency, then the weight less one. */
	prefix_size = 0;
	if (priority != NULL) {
		frame_store_u32(fields, priority->dependency | (priority->exclusive == 1 ? FRAME_EXCLUSIVE_BIT : 0U));
		fields[4] = priority->wire_weight;
		prefix_size = H2_PRIORITY_SIZE;
	}

	/* The first frame holds the priority fields and as much of the block as max_frame allows. */
	first = size;
	if (first > max_frame - prefix_size)
		first = max_frame - prefix_size;
	rest = size - first;
	frames = 1U + (rest + max_frame - 1U) / max_frame;

	/* Makes room for every frame first, so that a failure leaves out as it was. */
	start = out->length;
	error = wb_buffer_reserve(out, frames * H2_FRAME_HEADER + prefix_size + size);
	if (error != 0)
		return error;

	/* The HEADERS frame: END_STREAM when asked, END_HEADERS when the block ends in it. */
	flags = end_stream == 1 ? H2_FLAG_END_STREAM : 0U;
	if (rest == 0U)
		flags |= H2_FLAG_END_HEADERS;
	if (priority != NULL)
		flags |= H2_FLAG_PRIORITY;
	error = frame_append(out, H2_HEADERS, flags, stream, fields, prefix_size, block, first);
	if (error != 0)
		return error;

	/* The CONTINUATION frames, each of at most max_frame octets, END_HEADERS on the last. */
	done = first;
	while (done < size) {
		chunk = size - done;
		if (chunk > max_frame)
			chunk = max_frame;
		flags = done + chunk == size ? H2_FLAG_END_HEADERS : 0U;
		error = frame_append(out, H2_CONTINUATION, flags, stream, NULL, 0, block + done, chunk);
		if (error != 0) {
			/* Takes the HEADERS frame back too: no part of the sequence is left. */
			out->length = start;
			out->data[start] = '\0';
			return error;
		}
		done += chunk;
	}

	/* Succeeded: the whole sequence is appended. */
	return 0;
}

/*
 * Appends a DATA frame.
 */
int
h2_frame_write_data(
	struct wb_buffer *out,
	uint32_t stream,
	int end_stream,
	const uint8_t *bytes,
	size_t size)
{
	/* Refuses stream 0, a flag that is not 0 or 1, bytes that are not there and a frame that is too long. */
	if (out == NULL || stream == 0U || stream > H2_STREAM_MAX || (end_stream != 0 && end_stream != 1))
		return EINVAL;
	if ((bytes == NULL && size > 0U) || size > H2_FRAME_SIZE_MAX)
		return EINVAL;

	/* Appends the frame, with END_STREAM when it ends the body. */
	return frame_append(out, H2_DATA, end_stream == 1 ? H2_FLAG_END_STREAM : 0U, stream, NULL, 0, bytes, size);
}

/*
 * Appends one frame: the header, then the prefix octets and the payload octets.
 *
 * On failure out is cut back to its length at the call.
 */
static int
frame_append(
	struct wb_buffer *out,
	unsigned type,
	unsigned flags,
	uint32_t stream,
	const uint8_t *prefix,
	size_t prefix_size,
	const uint8_t *payload,
	size_t payload_size)
{
	struct h2_frame_header header;
	uint8_t bytes[H2_FRAME_HEADER];
	size_t start;
	int error;

	/* The frame's header: the length counts both parts. */
	header.length = (uint32_t)(prefix_size + payload_size);
	header.type = (uint8_t)type;
	header.flags = (uint8_t)flags;
	header.stream = stream;
	h2_frame_put_header(bytes, &header);

	/* Makes room for the whole frame first. */
	start = out->length;
	error = wb_buffer_reserve(out, H2_FRAME_HEADER + prefix_size + payload_size);
	if (error != 0)
		return error;

	/* Appends the header and the two parts; the reserved room cannot run out, but a failure is undone anyway. */
	error = wb_buffer_append(out, bytes, sizeof(bytes));
	if (error == 0 && prefix_size > 0U)
		error = wb_buffer_append(out, prefix, prefix_size);
	if (error == 0 && payload_size > 0U)
		error = wb_buffer_append(out, payload, payload_size);
	if (error != 0) {
		out->length = start;
		out->data[start] = '\0';
		return error;
	}

	/* Succeeded: one whole frame is appended. */
	return 0;
}

/*
 * Stores a 32-bit value, most significant octet first.
 */
static void
frame_store_u32(
	uint8_t *bytes,
	uint32_t value)
{
	/* Four octets. */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}
