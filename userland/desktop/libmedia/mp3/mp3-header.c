/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The header of an MPEG audio Layer III frame: four bytes of sync, version,
 * layer, bit rate, sampling rate, padding and channel mode (ISO/IEC 11172-3
 * 2.4.1.3 and 2.4.2.3; the low sampling rates of ISO/IEC 13818-3 2.4.2.3).
 */

#include "mp3-header.h"
#include <errno.h>
#include <string.h>

/* The bit rates of MPEG-1 Layer III by the header's index, in kbit/s (index 0 is the free format). */
static const uint32_t mp3_bitrates_high[15] = {
	0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
};

/* The bit rates of the low sampling rates (MPEG-2 and 2.5) Layer III, in kbit/s. */
static const uint32_t mp3_bitrates_low[15] = {
	0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
};

/* The sampling rates by row: MPEG-1, then MPEG-2, then MPEG-2.5, three each. */
static const uint32_t mp3_rates[9] = {
	44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
};

/*
 * Reads a Layer III frame's header from its four bytes.  Returns 0 with the
 * header filled, ENOTSUP for a frame of Layer I or II or of the free format,
 * or EINVAL for bytes that are no frame header.
 */
int
mp3_header_read(
	const unsigned char *bytes,
	struct mp3_header *header)
{
	unsigned version;
	unsigned layer;
	unsigned bitrate_index;
	unsigned rate_index;
	unsigned padding;
	unsigned mode;
	unsigned extension;
	uint32_t kbits;
	uint32_t slot_factor;

	/* The sync: eleven set bits. */
	if (bytes[0] != 0xffU || (bytes[1] & 0xe0U) != 0xe0U)
		return EINVAL;

	/* The fields that tell whether this is a header at all: version 01, layer 00 and the reserved rates are not. */
	version = (bytes[1] >> 3) & 3U;
	layer = (bytes[1] >> 1) & 3U;
	bitrate_index = bytes[2] >> 4;
	rate_index = (bytes[2] >> 2) & 3U;
	if (version == 1U ||
	    layer == 0U ||
	    bitrate_index == 15U ||
	    rate_index == 3U)
		return EINVAL;

	/* Only Layer III (coded 01) is read, and not its free format. */
	if (layer != 1U || bitrate_index == 0U)
		return ENOTSUP;

	/* The version: 3 is MPEG-1, 2 is MPEG-2 and 0 is MPEG-2.5. */
	memset(header, 0, sizeof(*header));
	header->word = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
	header->low_rate = 0;
	header->row = rate_index;
	if (version == 2U) {
		header->low_rate = 1;
		header->row = 3U + rate_index;
	} else if (version == 0U) {
		header->low_rate = 1;
		header->row = 6U + rate_index;
	}

	/* The sampling rate of that row. */
	header->rate = mp3_rates[header->row];

	/* The bit rate, the samples of a frame and the size of its side information by the version. */
	padding = (bytes[2] >> 1) & 1U;
	mode = bytes[3] >> 6;
	header->channels = 2U;
	if (mode == 3U)
		header->channels = 1U;

	/* The sizes and the bit rate differ between the low rates and MPEG-1. */
	if (header->low_rate) {
		kbits = mp3_bitrates_low[bitrate_index];
		slot_factor = 72000U;
		header->samples = 576U;
		header->side_size = 17U;
		if (header->channels == 1U)
			header->side_size = 9U;
	} else {
		kbits = mp3_bitrates_high[bitrate_index];
		slot_factor = 144000U;
		header->samples = 1152U;
		header->side_size = 32U;
		if (header->channels == 1U)
			header->side_size = 17U;
	}

	/* The bit rate in bits per second, and the frame's whole size with its padding slot. */
	header->bitrate = kbits * 1000U;
	header->size = (size_t)(slot_factor * kbits / header->rate + padding);

	/* The joint stereo's two tools, which only the joint mode's extension turns on. */
	extension = (bytes[3] >> 4) & 3U;
	if (mode == 1U && (extension & 2U) != 0U)
		header->mid_side = 1;

	/* Intensity stereo for the upper bands. */
	if (mode == 1U && (extension & 1U) != 0U)
		header->intensity = 1;

	/* A clear protection bit puts a two-byte checksum after the header. */
	if ((bytes[1] & 1U) == 0U)
		header->crc = 1;

	/* Succeeded: the header is read. */
	return 0;
}
