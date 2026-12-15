/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi rate table command and the older rate word.
 *
 * The table carries the station, the colour, the step where two spatial
 * streams give way to one, the antennas of each, the aggregation limits and
 * the sixteen rate words.  The older rate word encodes a legacy rate by its
 * PLCP value and an HT or VHT rate by its MCS and streams, together with the
 * width, the guard interval, the antennas and the coding.  Encoding and
 * decoding are exact inverses for every rate the 8000 and 9000 families
 * send.
 */

#include "intel-wifi-ratetable.h"
#include <drivers/kapi/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * The layout of the rate table command (88 bytes).
 *
 * Byte 0 is the station, 1 the reduced transmit power (always 0), 2-3 an
 * unused control field (0), 4 the flags, 5 the first single-stream step,
 * 6 the antennas of single-stream steps, 7 the antennas of dual-stream
 * steps, 8-11 the first step per access category (0), 12-13 the aggregate
 * time limit, 14 the retry count above which a frame does not start an
 * aggregate, 15 the aggregate frame limit, 16-19 reserved (0), 20-83 the
 * sixteen rate words and 84-87 the single-stream parameters.  Every
 * multi-byte field is little endian.  The flags carry the RTS request in
 * bit 0 and the colour in bits 1-3.  The single-stream parameters carry
 * "the field is valid" in bit 31 and "two-antenna STBC may be used by one
 * stream" in bit 0.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (struct iwl_lq_cmd, LQ_FLAG_USE_RTS_MSK, LQ_FLAG_COLOR_POS,
 * LQ_FLAG_COLOR_MSK, LQ_SS_PARAMS_VALID, LQ_SS_STBC_1SS_ALLOWED).
 */
#define RATETABLE_STATION_OFFSET 0U
#define RATETABLE_FLAGS_OFFSET 4U
#define RATETABLE_SINGLE_START_OFFSET 5U
#define RATETABLE_SINGLE_ANTENNAS_OFFSET 6U
#define RATETABLE_DUAL_ANTENNAS_OFFSET 7U
#define RATETABLE_AGGREGATE_TIME_OFFSET 12U
#define RATETABLE_AGGREGATE_RETRY_OFFSET 14U
#define RATETABLE_AGGREGATE_FRAMES_OFFSET 15U
#define RATETABLE_RATES_OFFSET 20U
#define RATETABLE_SINGLE_PARAMETERS_OFFSET 84U
#define RATETABLE_FLAG_RTS 0x01U
#define RATETABLE_FLAG_COLOR_SHIFT 1U
#define RATETABLE_SINGLE_PARAMETERS_VALID 0x80000000UL
#define RATETABLE_SINGLE_STBC_ALLOWED 0x00000001UL

/*
 * The layout of the rate word of the older format.
 *
 * Bit 8 marks HT, bit 26 VHT, bit 9 CCK (when bit 8 and bit 26 are clear)
 * and bit 10 the HE format, which this module does not carry.  Bits 11-12
 * are the channel width (0: 20, 1: 40, 2: 80, 3: 160 MHz), bit 13 the short
 * guard interval, bits 14-15 the antennas (A, B), bit 17 STBC and bit 27
 * LDPC.  The low byte is, by format: HT, MCS in bits 0-2 and streams less
 * one in bits 3-4; VHT, MCS in bits 0-3 and streams less one in bits 4-5;
 * legacy, the PLCP value of the rate.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (RATE_MCS_HT_MSK_V1, RATE_MCS_CCK_MSK_V1, RATE_MCS_VHT_MSK_V1,
 * RATE_MCS_HE_MSK_V1, RATE_HT_MCS_RATE_CODE_MSK_V1, RATE_HT_MCS_NSS_POS_V1,
 * RATE_VHT_MCS_RATE_CODE_MSK, RATE_VHT_MCS_NSS_MSK,
 * RATE_MCS_CHAN_WIDTH_POS, RATE_MCS_SGI_MSK_V1, RATE_MCS_ANT_POS,
 * RATE_MCS_STBC_MSK, RATE_MCS_LDPC_MSK_V1).
 */
#define RATEWORD_HT 0x00000100UL
#define RATEWORD_CCK 0x00000200UL
#define RATEWORD_HE 0x00000400UL
#define RATEWORD_VHT 0x04000000UL
#define RATEWORD_WIDTH_SHIFT 11U
#define RATEWORD_WIDTH_MASK 0x00001800UL
#define RATEWORD_SHORT_GUARD 0x00002000UL
#define RATEWORD_ANTENNA_SHIFT 14U
#define RATEWORD_ANTENNA_MASK 0x0000c000UL
#define RATEWORD_STBC 0x00020000UL
#define RATEWORD_LDPC 0x08000000UL
#define RATEWORD_HT_MCS_MASK 0x07U
#define RATEWORD_HT_STREAMS_SHIFT 3U
#define RATEWORD_HT_STREAMS_MASK 0x18U
#define RATEWORD_VHT_MCS_MASK 0x0fU
#define RATEWORD_VHT_STREAMS_SHIFT 4U
#define RATEWORD_VHT_STREAMS_MASK 0x30U
#define RATEWORD_LOW_BYTE 0xffUL

/* The widest channel width code each older-format modulation carries. */
#define RATEWORD_HT_WIDTH_MAX 1U
#define RATEWORD_VHT_WIDTH_MAX 2U

/* The largest MCS and stream count of each modulation. */
#define RATEWORD_HT_MCS_MAX 7U
#define RATEWORD_VHT_MCS_MAX 9U
#define RATEWORD_STREAMS_MAX 2U

/*
 * The PLCP values of the twelve legacy rates, in the order of
 * struct intel_wifi_rate's legacy_index: 1, 2, 5.5 and 11 Mbit/s (CCK), then
 * 6, 9, 12, 18, 24, 36, 48 and 54 Mbit/s (OFDM).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/dvm/rs.h
 * (IWL_RATE_*_PLCP; the rate word of the older format is the same one the
 * fw/api/rs.h comment describes).
 */
static const uint8_t ratetable_plcp[INTEL_WIFI_RATE_LEGACY_COUNT] = {
	10U, 20U, 55U, 110U,
	13U, 15U, 5U, 7U, 9U, 11U, 1U, 3U
};

/* Encodes the HT or VHT fields of a rate; reports a result. */
static int ratetable_rate_encode_high(const struct intel_wifi_rate *rate, uint32_t *word);

/* Decodes the HT or VHT fields of a rate word; reports a result. */
static int ratetable_rate_decode_high(uint32_t word, struct intel_wifi_rate *rate);

/* Decodes the PLCP value of a legacy rate word; reports a result. */
static int ratetable_rate_decode_legacy(uint32_t word, struct intel_wifi_rate *rate);

/* Stores a 16-bit little endian value. */
static void ratetable_put_le16(uint8_t *bytes, uint16_t value);

/* Stores a 32-bit little endian value. */
static void ratetable_put_le32(uint8_t *bytes, uint32_t value);

/*
 * Checks that an image speaks the rate table command this module encodes.
 *
 * Reports UNSUPPORTED when the image chose firmware rate control or lists
 * another layout.
 */
int
drv_intel_wifi_ratetable_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing description. */
	if (api == NULL)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses an image that does not leave rate control to the host. */
	if (api->rate_control != INTEL_WIFI_RATE_CONTROL_HOST)
		return INTEL_WIFI_RATETABLE_UNSUPPORTED;

	/* Refuses another layout of the rate table command. */
	if (api->ratetable_layout != INTEL_WIFI_RATETABLE_LAYOUT)
		return INTEL_WIFI_RATETABLE_UNSUPPORTED;

	/* Succeeded: the image speaks the table layout this module encodes. */
	return INTEL_WIFI_RATETABLE_OK;
}

/*
 * Encodes one rate table into a command payload.
 *
 * Reports TRUNCATED when capacity is below INTEL_WIFI_RATETABLE_SIZE and
 * INVALID for a colour, antenna mask or limit out of range.
 */
int
drv_intel_wifi_ratetable_encode(
	const struct intel_wifi_ratetable *table,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint8_t flags;
	uint32_t single_parameters;
	unsigned step;

	/* Refuses missing arguments. */
	if (table == NULL || payload == NULL || length == NULL)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses a buffer too small, writing nothing. */
	if (capacity < INTEL_WIFI_RATETABLE_SIZE)
		return INTEL_WIFI_RATETABLE_TRUNCATED;

	/* Refuses a colour that does not fit the three bits of the flags. */
	if (table->color >= INTEL_WIFI_RATETABLE_COLORS)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses antenna masks that name no antenna or one that does not exist. */
	if (table->single_antennas == 0U || table->single_antennas > 3U)
		return INTEL_WIFI_RATETABLE_INVALID;
	if (table->dual_antennas == 0U || table->dual_antennas > 3U)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses aggregation limits the firmware does not accept. */
	if (table->aggregate_frame_limit == 0U ||
	    table->aggregate_frame_limit > INTEL_WIFI_RATETABLE_AGGREGATE_FRAMES_MAX) {
		return INTEL_WIFI_RATETABLE_INVALID;
	}
	if (table->aggregate_time_limit == 0U)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses a first single-stream step beyond the end of the table. */
	if (table->single_stream_start > INTEL_WIFI_RATETABLE_STEPS)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Clears the payload so every byte not named below is zero. */
	kern_memset(payload, 0, INTEL_WIFI_RATETABLE_SIZE);

	/* Writes the station, the flags and the stream and antenna fields. */
	flags = (uint8_t)(table->color << RATETABLE_FLAG_COLOR_SHIFT);
	if (table->use_rts != 0U)
		flags |= RATETABLE_FLAG_RTS;
	payload[RATETABLE_STATION_OFFSET] = table->station;
	payload[RATETABLE_FLAGS_OFFSET] = flags;
	payload[RATETABLE_SINGLE_START_OFFSET] = table->single_stream_start;
	payload[RATETABLE_SINGLE_ANTENNAS_OFFSET] = table->single_antennas;
	payload[RATETABLE_DUAL_ANTENNAS_OFFSET] = table->dual_antennas;

	/* Writes the aggregation limits. */
	ratetable_put_le16(payload + RATETABLE_AGGREGATE_TIME_OFFSET,
			   table->aggregate_time_limit);
	payload[RATETABLE_AGGREGATE_RETRY_OFFSET] = table->aggregate_retry_limit;
	payload[RATETABLE_AGGREGATE_FRAMES_OFFSET] = table->aggregate_frame_limit;

	/* Writes the sixteen rate words in step order. */
	for (step = 0U; step < INTEL_WIFI_RATETABLE_STEPS; step++) {
		ratetable_put_le32(payload + RATETABLE_RATES_OFFSET + 4U * step,
				   table->rate[step]);
	}

	/*
	 * Writes the single-stream parameters.  They are always marked valid,
	 * so a table that does not allow STBC says so instead of leaving the
	 * choice to the firmware's default.
	 */
	single_parameters = (uint32_t)RATETABLE_SINGLE_PARAMETERS_VALID;
	if (table->single_stbc != 0U)
		single_parameters |= (uint32_t)RATETABLE_SINGLE_STBC_ALLOWED;
	ratetable_put_le32(payload + RATETABLE_SINGLE_PARAMETERS_OFFSET,
			   single_parameters);

	/* Succeeded: the table is 88 bytes long. */
	*length = INTEL_WIFI_RATETABLE_SIZE;
	return INTEL_WIFI_RATETABLE_OK;
}

/*
 * Encodes one rate as a rate word of the older format.
 *
 * Reports INVALID for a rate the format cannot carry (HE, 160 MHz, an MCS
 * or stream count out of range, VHT MCS 9 at 20 MHz with one or two
 * streams).
 *
 * A legacy rate is encoded from its kind and legacy_index and the
 * antennas only; its other fields are not part of the word.
 */
int
drv_intel_wifi_ratetable_rate_encode(
	const struct intel_wifi_rate *rate,
	uint32_t *word)
{
	uint32_t encoded;
	int result;

	/* Refuses missing arguments. */
	if (rate == NULL || word == NULL)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses an antenna set that names no antenna or one that does not exist. */
	if (rate->antennas == 0U || rate->antennas > 3U)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Encodes the antennas, which every format carries. */
	encoded = (uint32_t)rate->antennas << RATEWORD_ANTENNA_SHIFT;

	/* Encodes a legacy rate by the PLCP value of its index. */
	if (rate->kind == INTEL_WIFI_RATE_CCK ||
	    rate->kind == INTEL_WIFI_RATE_OFDM) {
		if (rate->legacy_index >= INTEL_WIFI_RATE_LEGACY_COUNT)
			return INTEL_WIFI_RATETABLE_INVALID;

		/* A CCK rate is one of the first four and an OFDM rate one of the rest. */
		if (rate->kind == INTEL_WIFI_RATE_CCK &&
		    rate->legacy_index >= INTEL_WIFI_RATE_LEGACY_FIRST_OFDM) {
			return INTEL_WIFI_RATETABLE_INVALID;
		}
		if (rate->kind == INTEL_WIFI_RATE_OFDM &&
		    rate->legacy_index < INTEL_WIFI_RATE_LEGACY_FIRST_OFDM) {
			return INTEL_WIFI_RATETABLE_INVALID;
		}

		/* A legacy rate has the 800 ns guard interval only. */
		if (rate->guard_ns != 800U)
			return INTEL_WIFI_RATETABLE_INVALID;

		encoded |= ratetable_plcp[rate->legacy_index];
		if (rate->kind == INTEL_WIFI_RATE_CCK)
			encoded |= (uint32_t)RATEWORD_CCK;

		/* Succeeded: the legacy rate word. */
		*word = encoded;
		return INTEL_WIFI_RATETABLE_OK;
	}

	/* Encodes an HT or VHT rate; every other kind (HE) is refused. */
	result = ratetable_rate_encode_high(rate, &encoded);
	if (result != INTEL_WIFI_RATETABLE_OK)
		return result;

	/* Succeeded: the HT or VHT rate word. */
	*word = encoded;
	return INTEL_WIFI_RATETABLE_OK;
}

/*
 * Decodes a rate word of the older format.
 *
 * Reports MALFORMED for an unknown legacy PLCP value or an MCS the
 * modulation does not have.
 *
 * Bits the format does not define (reserved bits, the RTS and CTS requests,
 * duplicate mode) are ignored, so a word the firmware reports with them set
 * still decodes.
 */
int
drv_intel_wifi_ratetable_rate_decode(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	struct intel_wifi_rate decoded;
	unsigned antennas;
	int result;

	/* Refuses a missing destination. */
	if (rate == NULL)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses the HE format and the two formats set at once. */
	if ((word & RATEWORD_HE) != 0U)
		return INTEL_WIFI_RATETABLE_MALFORMED;
	if ((word & RATEWORD_HT) != 0U && (word & RATEWORD_VHT) != 0U)
		return INTEL_WIFI_RATETABLE_MALFORMED;

	/* Refuses a word that names no antenna. */
	antennas = (unsigned)((word & RATEWORD_ANTENNA_MASK) >> RATEWORD_ANTENNA_SHIFT);
	if (antennas == 0U)
		return INTEL_WIFI_RATETABLE_MALFORMED;

	/* Starts from an empty rate and fills the fields every format has. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.antennas = (uint8_t)antennas;
	decoded.guard_ns = 800U;

	/* Decodes by format. */
	if ((word & (RATEWORD_HT | RATEWORD_VHT)) != 0U)
		result = ratetable_rate_decode_high(word, &decoded);
	else
		result = ratetable_rate_decode_legacy(word, &decoded);
	if (result != INTEL_WIFI_RATETABLE_OK)
		return result;

	/* Succeeded: the rate the word describes. */
	*rate = decoded;
	return INTEL_WIFI_RATETABLE_OK;
}

/* Encodes the HT or VHT fields of a rate; reports a result. */
static int
ratetable_rate_encode_high(
	const struct intel_wifi_rate *rate,
	uint32_t *word)
{
	uint32_t encoded;
	unsigned mcs_max;
	unsigned width_max;

	/* Chooses the limits and the format bit of the modulation. */
	if (rate->kind == INTEL_WIFI_RATE_HT) {
		mcs_max = RATEWORD_HT_MCS_MAX;
		width_max = RATEWORD_HT_WIDTH_MAX;
		encoded = (uint32_t)RATEWORD_HT;
	} else if (rate->kind == INTEL_WIFI_RATE_VHT) {
		mcs_max = RATEWORD_VHT_MCS_MAX;
		width_max = RATEWORD_VHT_WIDTH_MAX;
		encoded = (uint32_t)RATEWORD_VHT;
	} else {
		/* HE and every unknown kind have no older-format word. */
		return INTEL_WIFI_RATETABLE_INVALID;
	}

	/* Refuses an MCS, stream count or width the modulation does not have. */
	if (rate->mcs > mcs_max)
		return INTEL_WIFI_RATETABLE_INVALID;
	if (rate->nss < 1U || rate->nss > RATEWORD_STREAMS_MAX)
		return INTEL_WIFI_RATETABLE_INVALID;
	if (rate->width > width_max)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Refuses VHT MCS 9 at 20 MHz, which one and two streams do not have. */
	if (rate->kind == INTEL_WIFI_RATE_VHT && rate->mcs == 9U && rate->width == 0U)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Writes the MCS and the streams in the low byte. */
	if (rate->kind == INTEL_WIFI_RATE_HT) {
		encoded |= rate->mcs;
		encoded |= (uint32_t)(rate->nss - 1U) << RATEWORD_HT_STREAMS_SHIFT;
	} else {
		encoded |= rate->mcs;
		encoded |= (uint32_t)(rate->nss - 1U) << RATEWORD_VHT_STREAMS_SHIFT;
	}

	/* Writes the width. */
	encoded |= (uint32_t)rate->width << RATEWORD_WIDTH_SHIFT;

	/* Writes the guard interval: 400 ns is the short one, 800 ns the normal. */
	if (rate->guard_ns == 400U)
		encoded |= (uint32_t)RATEWORD_SHORT_GUARD;
	else if (rate->guard_ns != 800U)
		return INTEL_WIFI_RATETABLE_INVALID;

	/* Writes the coding. */
	if (rate->stbc != 0U)
		encoded |= (uint32_t)RATEWORD_STBC;
	if (rate->ldpc != 0U)
		encoded |= (uint32_t)RATEWORD_LDPC;

	/* Succeeded: the word needs the antennas the caller already set. */
	*word |= encoded;
	return INTEL_WIFI_RATETABLE_OK;
}

/* Decodes the HT or VHT fields of a rate word; reports a result. */
static int
ratetable_rate_decode_high(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	uint32_t low;
	unsigned width;
	unsigned streams;

	/* Takes the width and refuses the one the formats do not carry. */
	width = (unsigned)((word & RATEWORD_WIDTH_MASK) >> RATEWORD_WIDTH_SHIFT);

	/* Takes the MCS and the streams of the modulation. */
	low = word & RATEWORD_LOW_BYTE;
	if ((word & RATEWORD_HT) != 0U) {
		/* Refuses bits 5-7 of the low byte, which mean no HT rate. */
		if ((low & 0xe0U) != 0U)
			return INTEL_WIFI_RATETABLE_MALFORMED;
		rate->kind = INTEL_WIFI_RATE_HT;
		rate->mcs = (uint8_t)(low & RATEWORD_HT_MCS_MASK);
		streams = (unsigned)((low & RATEWORD_HT_STREAMS_MASK) >> RATEWORD_HT_STREAMS_SHIFT);
		if (width > RATEWORD_HT_WIDTH_MAX)
			return INTEL_WIFI_RATETABLE_MALFORMED;
	} else {
		/* Refuses bits 6-7 of the low byte, which mean no VHT rate. */
		if ((low & 0xc0U) != 0U)
			return INTEL_WIFI_RATETABLE_MALFORMED;
		rate->kind = INTEL_WIFI_RATE_VHT;
		rate->mcs = (uint8_t)(low & RATEWORD_VHT_MCS_MASK);
		streams = (unsigned)((low & RATEWORD_VHT_STREAMS_MASK) >> RATEWORD_VHT_STREAMS_SHIFT);
		if (rate->mcs > RATEWORD_VHT_MCS_MAX)
			return INTEL_WIFI_RATETABLE_MALFORMED;
		if (width > RATEWORD_VHT_WIDTH_MAX)
			return INTEL_WIFI_RATETABLE_MALFORMED;
	}

	/* Refuses three or more streams, which the table never sends. */
	if (streams >= RATEWORD_STREAMS_MAX)
		return INTEL_WIFI_RATETABLE_MALFORMED;
	rate->nss = (uint8_t)(streams + 1U);
	rate->width = (uint8_t)width;

	/* Refuses VHT MCS 9 at 20 MHz, which the encoder does not produce. */
	if (rate->kind == INTEL_WIFI_RATE_VHT && rate->mcs == 9U && width == 0U)
		return INTEL_WIFI_RATETABLE_MALFORMED;

	/* Reads the guard interval and the coding. */
	if ((word & RATEWORD_SHORT_GUARD) != 0U)
		rate->guard_ns = 400U;
	if ((word & RATEWORD_STBC) != 0U)
		rate->stbc = 1U;
	if ((word & RATEWORD_LDPC) != 0U)
		rate->ldpc = 1U;

	/* Succeeded: the HT or VHT rate. */
	return INTEL_WIFI_RATETABLE_OK;
}

/* Decodes the PLCP value of a legacy rate word; reports a result. */
static int
ratetable_rate_decode_legacy(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	unsigned index;
	unsigned first;
	unsigned limit;
	uint8_t plcp;

	/* Takes the PLCP value and the range of rates the CCK bit selects. */
	plcp = (uint8_t)(word & RATEWORD_LOW_BYTE);
	if ((word & RATEWORD_CCK) != 0U) {
		first = 0U;
		limit = INTEL_WIFI_RATE_LEGACY_FIRST_OFDM;
		rate->kind = INTEL_WIFI_RATE_CCK;
	} else {
		first = INTEL_WIFI_RATE_LEGACY_FIRST_OFDM;
		limit = INTEL_WIFI_RATE_LEGACY_COUNT;
		rate->kind = INTEL_WIFI_RATE_OFDM;
	}

	/* Looks up the PLCP value among the rates of the modulation. */
	for (index = first; index < limit; index++) {
		if (ratetable_plcp[index] == plcp) {
			rate->legacy_index = (uint8_t)index;

			/* Succeeded: the legacy rate. */
			return INTEL_WIFI_RATETABLE_OK;
		}
	}

	/* Refuses a PLCP value no legacy rate has. */
	return INTEL_WIFI_RATETABLE_MALFORMED;
}

/* Stores a 16-bit little endian value. */
static void
ratetable_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
}

/* Stores a 32-bit little endian value. */
static void
ratetable_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
	bytes[2] = (uint8_t)((value >> 16) & 0xffU);
	bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}
