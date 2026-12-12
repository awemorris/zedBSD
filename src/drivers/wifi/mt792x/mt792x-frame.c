/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x 802.11 header and CCMP header helpers.
 *
 * Declared in mt792x-frame.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-frame.h"

/*
 * The Frame Control bits the header length depends on.
 *
 * The first byte holds the protocol version (bits 1:0), the frame type
 * (bits 3:2) and the subtype (bits 7:4); a data subtype with bit 3 set is a
 * QoS data frame.  The second byte holds the flags: To DS (bit 0), From DS
 * (bit 1), Protected Frame (bit 6) and Order (bit 7).
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.4.1 (Frame Control field).
 */
#define FRAME_TYPE_SHIFT 2U
#define FRAME_TYPE_MASK 0x03U
#define FRAME_SUBTYPE_SHIFT 4U
#define FRAME_TYPE_MANAGEMENT 0U
#define FRAME_TYPE_DATA 2U
#define FRAME_SUBTYPE_QOS_BIT 0x08U
#define FRAME_FLAG_TO_DS 0x01U
#define FRAME_FLAG_FROM_DS 0x02U
#define FRAME_FLAG_PROTECTED 0x40U
#define FRAME_FLAG_ORDER 0x80U

/*
 * The 802.11 MAC header sizes: the three-address header, the extra fourth
 * address, the QoS Control field and the HT Control field.
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.3 (general frame format),
 * 9.3.2.1 (data frame format).
 */
#define HEADER_BASE_BYTES 24U
#define HEADER_ADDRESS4_BYTES 6U
#define HEADER_QOS_BYTES 2U
#define HEADER_HT_CONTROL_BYTES 4U

/*
 * The CCMP header: PN0, PN1, a reserved byte, a byte with the Ext IV bit
 * (0x20) and the key identifier in bits 7:6, then PN2 to PN5.  The packet
 * number is 48 bits.
 *
 * Values referenced: IEEE Std 802.11-2020 12.5.3.2 (CCMP MPDU format).
 */
#define CCMP_EXT_IV 0x20U
#define CCMP_KEY_ID_SHIFT 6U
#define CCMP_KEY_ID_MAX 3U
#define CCMP_PACKET_NUMBER_BITS 48U

/*
 * Reports the header length of a frame.
 *
 * *header_length is written only on success.
 */
int
drv_mt792x_frame_header_length(
	const uint8_t *frame,
	size_t length,
	size_t *header_length)
{
	unsigned int type;
	unsigned int subtype;
	unsigned int flags;
	size_t size;

	/* Refuses a missing argument. */
	if (frame == NULL || header_length == NULL)
		return EINVAL;

	/* Refuses a frame too short to hold its Frame Control field. */
	if (length < 2U)
		return EINVAL;

	/* Reads the type, the subtype and the flags. */
	type = (frame[0] >> FRAME_TYPE_SHIFT) & FRAME_TYPE_MASK;
	subtype = frame[0] >> FRAME_SUBTYPE_SHIFT;
	flags = frame[1];

	/* Starts from the three-address header. */
	size = HEADER_BASE_BYTES;

	/* Adds the fields a data frame may carry; refuses the other types. */
	if (type == FRAME_TYPE_DATA) {
		/* A frame that goes from one distribution system to another has 4 addresses. */
		if ((flags & FRAME_FLAG_TO_DS) != 0 && (flags & FRAME_FLAG_FROM_DS) != 0)
			size += HEADER_ADDRESS4_BYTES;

		/* A QoS data frame has the QoS Control field and, with Order set, HT Control. */
		if ((subtype & FRAME_SUBTYPE_QOS_BIT) != 0) {
			size += HEADER_QOS_BYTES;
			if ((flags & FRAME_FLAG_ORDER) != 0)
				size += HEADER_HT_CONTROL_BYTES;
		}
	} else if (type != FRAME_TYPE_MANAGEMENT) {
		/* A control frame (and the reserved type) has no header this driver handles. */
		return EINVAL;
	}

	/* Refuses a frame shorter than its own header. */
	if (length < size)
		return EINVAL;

	/* Publishes the header length. */
	*header_length = size;

	/* Succeeded: the header length is known. */
	return 0;
}

/*
 * Copies a protected frame without its CCMP header.
 *
 * The destination may be the frame itself (the bytes only move down).  The
 * Protected Frame bit stays set.  Nothing is written on an error.
 */
int
drv_mt792x_frame_ccmp_strip(
	const uint8_t *frame,
	size_t length,
	uint8_t *out,
	size_t capacity,
	size_t *out_length)
{
	size_t header_size;
	size_t index;
	size_t rest;
	int error;

	/* Refuses a missing argument. */
	if (frame == NULL || out == NULL || out_length == NULL)
		return EINVAL;

	/* Finds the header; this also refuses a frame without a whole header. */
	error = drv_mt792x_frame_header_length(frame, length, &header_size);
	if (error != 0)
		return error;

	/* Refuses a frame whose payload is not protected. */
	if ((frame[1] & FRAME_FLAG_PROTECTED) == 0)
		return EINVAL;

	/* Refuses a frame too short to hold the CCMP header after its header. */
	if (length < header_size + MT792X_CCMP_HEADER_SIZE)
		return EINVAL;

	/* Refuses a destination that cannot hold the shorter frame. */
	if (capacity < length - MT792X_CCMP_HEADER_SIZE)
		return ENOBUFS;

	/* Copies the 802.11 header. */
	for (index = 0; index < header_size; index++)
		out[index] = frame[index];

	/* Copies the payload that follows the CCMP header. */
	rest = length - header_size - MT792X_CCMP_HEADER_SIZE;
	for (index = 0; index < rest; index++)
		out[header_size + index] = frame[header_size + MT792X_CCMP_HEADER_SIZE + index];

	/* Publishes the new length. */
	*out_length = length - MT792X_CCMP_HEADER_SIZE;

	/* Succeeded: the frame is written without its CCMP header. */
	return 0;
}

/*
 * Rebuilds a decrypted frame with its CCMP header and an empty MIC.
 *
 * The destination must not overlap the frame.  Nothing is written on an
 * error.
 */
int
drv_mt792x_frame_ccmp_restore(
	const uint8_t *frame,
	size_t length,
	uint64_t packet_number,
	uint8_t key_index,
	uint8_t *out,
	size_t capacity,
	size_t *out_length)
{
	size_t header_size;
	size_t index;
	size_t rest;
	size_t position;
	int error;

	/* Refuses a missing argument. */
	if (frame == NULL || out == NULL || out_length == NULL)
		return EINVAL;

	/* Refuses a key index that does not fit the 2-bit field. */
	if (key_index > CCMP_KEY_ID_MAX)
		return EINVAL;

	/* Refuses a packet number that does not fit 48 bits. */
	if ((packet_number >> CCMP_PACKET_NUMBER_BITS) != 0)
		return EINVAL;

	/* Finds the header; this also refuses a frame without a whole header. */
	error = drv_mt792x_frame_header_length(frame, length, &header_size);
	if (error != 0)
		return error;

	/* Refuses a frame the chip did not leave marked as protected. */
	if ((frame[1] & FRAME_FLAG_PROTECTED) == 0)
		return EINVAL;

	/* Refuses a destination that cannot hold the frame with both additions. */
	if (capacity < length + MT792X_CCMP_HEADER_SIZE + MT792X_CCMP_MIC_SIZE)
		return ENOBUFS;

	/* Copies the 802.11 header. */
	for (index = 0; index < header_size; index++)
		out[index] = frame[index];

	/* Writes the CCMP header: PN0, PN1, reserved, key and Ext IV, PN2..PN5. */
	position = header_size;
	out[position + 0] = (uint8_t)(packet_number & 0xffU);
	out[position + 1] = (uint8_t)((packet_number >> 8) & 0xffU);
	out[position + 2] = 0;
	out[position + 3] = (uint8_t)(CCMP_EXT_IV | ((unsigned int)key_index << CCMP_KEY_ID_SHIFT));
	out[position + 4] = (uint8_t)((packet_number >> 16) & 0xffU);
	out[position + 5] = (uint8_t)((packet_number >> 24) & 0xffU);
	out[position + 6] = (uint8_t)((packet_number >> 32) & 0xffU);
	out[position + 7] = (uint8_t)((packet_number >> 40) & 0xffU);

	/* Copies the payload after the CCMP header. */
	rest = length - header_size;
	position = header_size + MT792X_CCMP_HEADER_SIZE;
	for (index = 0; index < rest; index++)
		out[position + index] = frame[header_size + index];

	/* Appends the MIC the chip stripped, as zeros. */
	position += rest;
	for (index = 0; index < MT792X_CCMP_MIC_SIZE; index++)
		out[position + index] = 0;

	/* Publishes the new length. */
	*out_length = length + MT792X_CCMP_HEADER_SIZE + MT792X_CCMP_MIC_SIZE;

	/* Succeeded: the frame is written with its CCMP header and an empty MIC. */
	return 0;
}
