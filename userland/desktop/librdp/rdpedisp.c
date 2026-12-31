/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEDISP Display Control dynamic channel PDU codecs.
 */

#include "rdp-internal.h"

/* Display Control PDU type identifiers. */
#define DISP_PDU_TYPE_MONITOR_LAYOUT	0x00000002U
#define DISP_PDU_TYPE_CAPS		0x00000005U

/*
 * Encodes a DISPLAYCONTROL_CAPS_PDU advertising single-monitor resize support.
 */
int
rdp_disp_encode_caps(
	struct rdp_buf *out)
{
	int error;

	/* Writes the 8-byte DISPLAYCONTROL_HEADER (total 20 bytes). */
	error = rdp_buf_append_u32_le(out, DISP_PDU_TYPE_CAPS);
	if (error != RDP_OK)
		return error;

	/* Writes the PDU length, twenty bytes in all. */
	error = rdp_buf_append_u32_le(out, 20U);
	if (error != RDP_OK)
		return error;

	/* Advertises 1 monitor up to 3840x2160 area factor. */
	error = rdp_buf_append_u32_le(out, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the maximum area factor, width first. */
	error = rdp_buf_append_u32_le(out, 3840U);
	if (error != RDP_OK)
		return error;

	/* Writes the maximum area factor, height last. */
	error = rdp_buf_append_u32_le(out, 2160U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the caps PDU is appended. */
	return RDP_OK;
}

/*
 * Encodes a DISPLAYCONTROL_MONITOR_LAYOUT_PDU requesting width x height.
 */
int
rdp_disp_encode_monitor_layout(
	struct rdp_buf *out,
	uint32_t width,
	uint32_t height)
{
	int error;

	/* Writes the 8-byte header + 8-byte count + 40-byte layout = 56 bytes. */
	error = rdp_buf_append_u32_le(out, DISP_PDU_TYPE_MONITOR_LAYOUT);
	if (error != RDP_OK)
		return error;

	/* Writes the PDU length, fifty-six bytes in all. */
	error = rdp_buf_append_u32_le(out, 56U);
	if (error != RDP_OK)
		return error;

	/* Writes the size of one monitor layout entry. */
	error = rdp_buf_append_u32_le(out, 40U);
	if (error != RDP_OK)
		return error;

	/* Writes the number of monitors. */
	error = rdp_buf_append_u32_le(out, 1U);
	if (error != RDP_OK)
		return error;

	/* Primary monitor at (0, 0) with 100% scale. */
	error = rdp_buf_append_u32_le(out, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the monitor's left edge. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the monitor's top edge. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the monitor's width. */
	error = rdp_buf_append_u32_le(out, width);
	if (error != RDP_OK)
		return error;

	/* Writes the monitor's height. */
	error = rdp_buf_append_u32_le(out, height);
	if (error != RDP_OK)
		return error;

	/* Writes a physical width of zero, meaning unknown. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes a physical height of zero, meaning unknown. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the orientation, landscape. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the desktop scale factor, 100 percent. */
	error = rdp_buf_append_u32_le(out, 100U);
	if (error != RDP_OK)
		return error;

	/* Writes the device scale factor, 100 percent. */
	error = rdp_buf_append_u32_le(out, 100U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the monitor layout PDU is appended. */
	return RDP_OK;
}

/*
 * Decodes a DISPLAYCONTROL_MONITOR_LAYOUT_PDU and extracts primary dimensions.
 */
int
rdp_disp_decode_monitor_layout(
	const uint8_t *data,
	size_t len,
	uint32_t *width,
	uint32_t *height)
{
	struct rdp_reader r;
	uint32_t pdu_type;
	uint32_t pdu_len;
	uint32_t layout_sz;
	uint32_t num_mon;
	int valid;
	int error;

	/* Initializes the cursor and validates the Display Control header. */
	rdp_reader_init(&r, data, len);
	error = rdp_read_u32_le(&r, &pdu_type);
	if (error != RDP_OK)
		return error;

	/* Reads the length the header states; the fields below are read one by one instead. */
	error = rdp_read_u32_le(&r, &pdu_len);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(pdu_len);

	/* Refuses a PDU of another type. */
	if (pdu_type != DISP_PDU_TYPE_MONITOR_LAYOUT)
		return RDP_ERR_PROTO;

	/* Reads the size of a layout entry. */
	error = rdp_read_u32_le(&r, &layout_sz);
	if (error != RDP_OK)
		return error;

	/* Reads the number of monitors. */
	error = rdp_read_u32_le(&r, &num_mon);
	if (error != RDP_OK)
		return error;

	/* Refuses a layout entry too short to hold the size, or an empty list. */
	if (layout_sz < 40U || num_mon == 0U)
		return RDP_ERR_PROTO;

	/* Skips Flags, Left, Top (12 bytes) to read Width and Height. */
	error = rdp_skip_bytes(&r, 12U);
	if (error != RDP_OK)
		return error;

	/* Reads the width the primary monitor asks for. */
	error = rdp_read_u32_le(&r, width);
	if (error != RDP_OK)
		return error;

	/* Reads the height the primary monitor asks for. */
	error = rdp_read_u32_le(&r, height);
	if (error != RDP_OK)
		return error;

	/* Refuses a size outside the desktop limits. */
	valid = rdp_dimensions_valid(*width, *height);
	if (valid == 0)
		return RDP_ERR_PROTO;

	/* Succeeded: primary monitor dimensions decoded. */
	return RDP_OK;
}
