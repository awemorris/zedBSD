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
 * Reads a frame's header from its first nine octets.
 */
void
h2_frame_read_header(
	const uint8_t bytes[H2_FRAME_HEADER],
	struct h2_frame_header *header)
{
	UNUSED_PARAMETER(bytes);

	/* Not implemented yet: an empty header. */
	memset(header, 0, sizeof(*header));
}

/*
 * Writes a frame's header into nine octets.
 */
void
h2_frame_put_header(
	uint8_t bytes[H2_FRAME_HEADER],
	const struct h2_frame_header *header)
{
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(header);
}

/*
 * Reads a 32-bit big-endian value.
 */
uint32_t
h2_frame_read_u32(
	const uint8_t bytes[4])
{
	UNUSED_PARAMETER(bytes);

	/* Not implemented yet. */
	return 0;
}

/*
 * Reads a 31-bit big-endian value without its reserved bit.
 */
uint32_t
h2_frame_read_u31(
	const uint8_t bytes[4])
{
	UNUSED_PARAMETER(bytes);

	/* Not implemented yet. */
	return 0;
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
	UNUSED_PARAMETER(header);
	UNUSED_PARAMETER(payload);

	/* Not implemented yet: no content. */
	*content = NULL;
	*size = 0;
	return H2_INTERNAL_ERROR;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(ids);
	UNUSED_PARAMETER(values);
	UNUSED_PARAMETER(count);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Appends a SETTINGS acknowledgement.
 */
int
h2_frame_write_settings_ack(
	struct wb_buffer *out)
{
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(ack);
	UNUSED_PARAMETER(opaque);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(last_stream);
	UNUSED_PARAMETER(code);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(code);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(increment);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(end_stream);
	UNUSED_PARAMETER(priority);
	UNUSED_PARAMETER(block);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(max_frame);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(end_stream);
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}
