/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * FLAC's STREAMINFO, frame headers and frame checksum, read as RFC 9639
 * sections 8.2 and 9.1 and 9.3 give them.  A header is taken only when its
 * reserved codes are clear, it fits the stream's description and its CRC-8
 * matches, so that a sync pattern found inside a frame is seldom taken for one.
 */

#include "flac-header.h"
#include <errno.h>
#include <string.h>

/* The smallest largest-block size a stream may state (RFC 9639 8.2). */
#define FLAC_BLOCK_MIN		16U

/* The fewest bits a sample has (RFC 9639 8.2). */
#define FLAC_BITS_MIN		4U

/* The CRC-16 of each byte, by the polynomial x^16 + x^15 + x^2 + 1 taken from the high bit (RFC 9639 9.3). */
static const uint16_t flac_crc16_table[256] = {
	0x0000U, 0x8005U, 0x800fU, 0x000aU, 0x801bU, 0x001eU, 0x0014U, 0x8011U,
	0x8033U, 0x0036U, 0x003cU, 0x8039U, 0x0028U, 0x802dU, 0x8027U, 0x0022U,
	0x8063U, 0x0066U, 0x006cU, 0x8069U, 0x0078U, 0x807dU, 0x8077U, 0x0072U,
	0x0050U, 0x8055U, 0x805fU, 0x005aU, 0x804bU, 0x004eU, 0x0044U, 0x8041U,
	0x80c3U, 0x00c6U, 0x00ccU, 0x80c9U, 0x00d8U, 0x80ddU, 0x80d7U, 0x00d2U,
	0x00f0U, 0x80f5U, 0x80ffU, 0x00faU, 0x80ebU, 0x00eeU, 0x00e4U, 0x80e1U,
	0x00a0U, 0x80a5U, 0x80afU, 0x00aaU, 0x80bbU, 0x00beU, 0x00b4U, 0x80b1U,
	0x8093U, 0x0096U, 0x009cU, 0x8099U, 0x0088U, 0x808dU, 0x8087U, 0x0082U,
	0x8183U, 0x0186U, 0x018cU, 0x8189U, 0x0198U, 0x819dU, 0x8197U, 0x0192U,
	0x01b0U, 0x81b5U, 0x81bfU, 0x01baU, 0x81abU, 0x01aeU, 0x01a4U, 0x81a1U,
	0x01e0U, 0x81e5U, 0x81efU, 0x01eaU, 0x81fbU, 0x01feU, 0x01f4U, 0x81f1U,
	0x81d3U, 0x01d6U, 0x01dcU, 0x81d9U, 0x01c8U, 0x81cdU, 0x81c7U, 0x01c2U,
	0x0140U, 0x8145U, 0x814fU, 0x014aU, 0x815bU, 0x015eU, 0x0154U, 0x8151U,
	0x8173U, 0x0176U, 0x017cU, 0x8179U, 0x0168U, 0x816dU, 0x8167U, 0x0162U,
	0x8123U, 0x0126U, 0x012cU, 0x8129U, 0x0138U, 0x813dU, 0x8137U, 0x0132U,
	0x0110U, 0x8115U, 0x811fU, 0x011aU, 0x810bU, 0x010eU, 0x0104U, 0x8101U,
	0x8303U, 0x0306U, 0x030cU, 0x8309U, 0x0318U, 0x831dU, 0x8317U, 0x0312U,
	0x0330U, 0x8335U, 0x833fU, 0x033aU, 0x832bU, 0x032eU, 0x0324U, 0x8321U,
	0x0360U, 0x8365U, 0x836fU, 0x036aU, 0x837bU, 0x037eU, 0x0374U, 0x8371U,
	0x8353U, 0x0356U, 0x035cU, 0x8359U, 0x0348U, 0x834dU, 0x8347U, 0x0342U,
	0x03c0U, 0x83c5U, 0x83cfU, 0x03caU, 0x83dbU, 0x03deU, 0x03d4U, 0x83d1U,
	0x83f3U, 0x03f6U, 0x03fcU, 0x83f9U, 0x03e8U, 0x83edU, 0x83e7U, 0x03e2U,
	0x83a3U, 0x03a6U, 0x03acU, 0x83a9U, 0x03b8U, 0x83bdU, 0x83b7U, 0x03b2U,
	0x0390U, 0x8395U, 0x839fU, 0x039aU, 0x838bU, 0x038eU, 0x0384U, 0x8381U,
	0x0280U, 0x8285U, 0x828fU, 0x028aU, 0x829bU, 0x029eU, 0x0294U, 0x8291U,
	0x82b3U, 0x02b6U, 0x02bcU, 0x82b9U, 0x02a8U, 0x82adU, 0x82a7U, 0x02a2U,
	0x82e3U, 0x02e6U, 0x02ecU, 0x82e9U, 0x02f8U, 0x82fdU, 0x82f7U, 0x02f2U,
	0x02d0U, 0x82d5U, 0x82dfU, 0x02daU, 0x82cbU, 0x02ceU, 0x02c4U, 0x82c1U,
	0x8243U, 0x0246U, 0x024cU, 0x8249U, 0x0258U, 0x825dU, 0x8257U, 0x0252U,
	0x0270U, 0x8275U, 0x827fU, 0x027aU, 0x826bU, 0x026eU, 0x0264U, 0x8261U,
	0x0220U, 0x8225U, 0x822fU, 0x022aU, 0x823bU, 0x023eU, 0x0234U, 0x8231U,
	0x8213U, 0x0216U, 0x021cU, 0x8219U, 0x0208U, 0x820dU, 0x8207U, 0x0202U,
};

/* The samples of the block sizes that are coded by themselves (RFC 9639 9.1.1); 0 for the codes read after the number. */
static const uint32_t flac_block_sizes[16] = {
	0U, 192U, 576U, 1152U, 2304U, 4608U, 0U, 0U,
	256U, 512U, 1024U, 2048U, 4096U, 8192U, 16384U, 32768U,
};

/* The rates of the codes that name one (RFC 9639 9.1.2); 0 for the stream's and for those read after the number. */
static const uint32_t flac_rates[16] = {
	0U, 88200U, 176400U, 192000U, 8000U, 16000U, 22050U, 24000U,
	32000U, 44100U, 48000U, 96000U, 0U, 0U, 0U, 0U,
};

/* The bits of each sample size code (RFC 9639 9.1.4); 0 for the stream's (code 0) and for the reserved code 3. */
static const unsigned flac_sample_bits[8] = {
	0U, 8U, 12U, 0U, 16U, 20U, 24U, 32U,
};

static uint8_t flac_crc8(const unsigned char *bytes, size_t size);

/*
 * Reads the 34 bytes of STREAMINFO.  Returns 0, or EINVAL for a description
 * no stream has: a largest block under 16, no rate, or fewer than 4 bits.
 */
int
flac_stream_read(
	const unsigned char *bytes,
	struct flac_stream *stream)
{
	uint64_t packed;
	unsigned index;

	/* The block sizes and the frame sizes, the latter in three bytes each. */
	memset(stream, 0, sizeof(*stream));
	stream->block_min = ((unsigned)bytes[0] << 8) | bytes[1];
	stream->block_max = ((unsigned)bytes[2] << 8) | bytes[3];
	stream->frame_max = ((uint32_t)bytes[7] << 16) | ((uint32_t)bytes[8] << 8) | bytes[9];

	/* The rate, the channels, the bits and the total samples, packed into eight bytes. */
	packed = 0U;
	for (index = 10U; index < 18U; index++)
		packed = (packed << 8) | bytes[index];

	/* The fields from the top of the eight bytes. */
	stream->rate = (uint32_t)(packed >> 44);
	stream->channels = (unsigned)((packed >> 41) & 7U) + 1U;
	stream->bits = (unsigned)((packed >> 36) & 31U) + 1U;
	stream->total = packed & 0xfffffffffULL;

	/* The checksum of the sound. */
	memcpy(stream->md5, bytes + 18, sizeof(stream->md5));

	/* What no stream has. */
	if (stream->block_max < FLAC_BLOCK_MIN ||
	    stream->rate == 0U ||
	    stream->bits < FLAC_BITS_MIN)
		return EINVAL;

	/* Succeeded: the stream's description. */
	return 0;
}

/*
 * Reads a frame's header at bytes and checks it against the stream.  Returns
 * 0; EAGAIN when size is too little to hold it; EINVAL for bytes that are no
 * header, one with a reserved code or a wrong CRC-8, or one whose rate,
 * channels, sample size or block size the stream does not have.
 */
int
flac_header_read(
	const unsigned char *bytes,
	size_t size,
	const struct flac_stream *stream,
	struct flac_header *header)
{
	unsigned block_code;
	unsigned rate_code;
	unsigned channel_code;
	unsigned depth_code;
	unsigned length;
	unsigned extra;
	unsigned index;
	uint64_t number;
	uint32_t samples;
	uint32_t rate;
	size_t total;
	size_t at;
	uint8_t crc;

	/* The sync pattern: fourteen ones, a zero, and the blocking strategy's bit. */
	if (size < 2U)
		return EAGAIN;

	/* The fourteen ones and the zero of the sync. */
	if (bytes[0] != 0xffU || (bytes[1] & 0xfeU) != 0xf8U)
		return EINVAL;

	/* The header's first five bytes must be there. */
	if (size < 5U)
		return EAGAIN;

	/* The codes, none of them reserved. */
	block_code = bytes[2] >> 4;
	rate_code = bytes[2] & 15U;
	channel_code = bytes[3] >> 4;
	depth_code = (bytes[3] >> 1) & 7U;
	if (block_code == 0U ||
	    rate_code == 15U ||
	    channel_code > 10U ||
	    depth_code == 3U ||
	    (bytes[3] & 1U) != 0U)
		return EINVAL;

	/* The number's length, told by the leading ones of its first byte as in UTF-8. */
	length = 0U;
	while (length < 8U && (bytes[4] & (0x80U >> length)) != 0U)
		length++;

	/* A first byte of one leading one is a continuation byte, and eight ones are none. */
	if (length == 1U || length == 8U)
		return EINVAL;

	/* No leading one means a single byte. */
	if (length == 0U)
		length = 1U;

	/* A frame number has 31 bits at most, which take six bytes. */
	header->variable = bytes[1] & 1U;
	if (!header->variable && length > 6U)
		return EINVAL;

	/* The bytes the header takes, with the block size and rate coded after the number and the CRC-8. */
	extra = 0U;
	if (block_code == 6U)
		extra += 1U;

	/* A 16-bit block size. */
	if (block_code == 7U)
		extra += 2U;

	/* An 8-bit rate in kHz. */
	if (rate_code == 12U)
		extra += 1U;

	/* A 16-bit rate. */
	if (rate_code == 13U || rate_code == 14U)
		extra += 2U;

	/* With the four fixed bytes and the CRC-8. */
	total = 4U + length + extra + 1U;
	if (size < total)
		return EAGAIN;

	/* The number: the first byte's bits after its ones, then six bits of each continuation byte. */
	if (length == 1U) {
		number = bytes[4];
	} else {
		number = bytes[4] & (0x7fU >> length);
		for (index = 1U; index < length; index++) {
			if ((bytes[4U + index] & 0xc0U) != 0x80U)
				return EINVAL;

			/* Six more bits of the number. */
			number = (number << 6) | (bytes[4U + index] & 0x3fU);
		}
	}

	/* The bytes after the number. */
	at = 4U + length;

	/* The block size, by its code or in one or two bytes after the number. */
	samples = flac_block_sizes[block_code];
	if (block_code == 6U) {
		samples = (uint32_t)bytes[at] + 1U;
		at += 1U;
	} else if (block_code == 7U) {
		samples = (((uint32_t)bytes[at] << 8) | bytes[at + 1U]) + 1U;
		at += 2U;
	}

	/* The rate, by its code, the stream's, or in one or two bytes after the number. */
	rate = flac_rates[rate_code];
	if (rate_code == 0U) {
		rate = stream->rate;
	} else if (rate_code == 12U) {
		rate = (uint32_t)bytes[at] * 1000U;
		at += 1U;
	} else if (rate_code == 13U || rate_code == 14U) {
		rate = ((uint32_t)bytes[at] << 8) | bytes[at + 1U];
		if (rate_code == 14U)
			rate *= 10U;

		/* Two bytes were read. */
		at += 2U;
	}

	/* The header's checksum covers all of it before the CRC-8. */
	crc = flac_crc8(bytes, at);
	if (crc != bytes[at])
		return EINVAL;

	/* The channels: up to eight independent ones, or two with one side coded. */
	header->assignment = channel_code;
	header->channels = channel_code + 1U;
	if (channel_code >= 8U)
		header->channels = 2U;

	/* The sample size. */
	header->bits = flac_sample_bits[depth_code];
	if (depth_code == 0U)
		header->bits = stream->bits;

	/* A frame must be of the stream: a change in the middle is not handled. */
	if (rate != stream->rate ||
	    header->channels != stream->channels ||
	    header->bits != stream->bits ||
	    samples > stream->block_max)
		return EINVAL;

	/* A frame number counts blocks of the one size a fixed stream has. */
	if (!header->variable) {
		if (stream->block_min != stream->block_max)
			return EINVAL;

		/* The frame number becomes a sample number. */
		number *= stream->block_max;
	}

	/* The rest of the header. */
	header->number = number;
	header->samples = samples;
	header->rate = rate;
	header->size = at + 1U;

	/* Succeeded: the header. */
	return 0;
}

/*
 * Carries the frames' CRC-16 on over size bytes.
 */
uint16_t
flac_crc16(
	uint16_t crc,
	const unsigned char *bytes,
	size_t size)
{
	size_t index;

	/* A byte at a time through the table. */
	for (index = 0; index < size; index++)
		crc = (uint16_t)((uint16_t)(crc << 8) ^ flac_crc16_table[(crc >> 8) ^ bytes[index]]);

	/* The checksum so far. */
	return crc;
}

/* Gives the CRC-8 of a header, by the polynomial x^8 + x^2 + x + 1 from 0 (RFC 9639 9.1.8). */
static uint8_t
flac_crc8(
	const unsigned char *bytes,
	size_t size)
{
	size_t index;
	unsigned crc;
	unsigned bit;

	/* A bit at a time: a header is only a few bytes. */
	crc = 0U;
	for (index = 0; index < size; index++) {
		crc ^= bytes[index];
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 0x80U) != 0U)
				crc = ((crc << 1) ^ 0x07U) & 0xffU;
			else
				crc = (crc << 1) & 0xffU;
		}
	}

	/* The checksum. */
	return (uint8_t)crc;
}
