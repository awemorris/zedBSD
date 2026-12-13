/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit descriptor, buffer pointer block and TX-free notice.
 *
 * Declared in mt792x-txd.h.  Both generations are built.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-txd.h"

/*
 * The fields of the connac2 transmit descriptor (word and bit positions).
 *
 * Word 0: the byte count of the descriptor and the frame (bits 15:0), the
 * packet format (bits 24:23, 0 is "cut-through") and the queue (bits
 * 31:25).  Word 1: the WLAN index (bits 9:0), the header information (bits
 * 15:11, the 802.11 header length in 16-bit units), the header format
 * (bits 17:16, 2 is 802.11), the TID (bits 22:20), the own-MAC index (bits
 * 29:24), the band group bit (bit 30) and the long-format bit (bit 31).
 * Word 2: the frame subtype (bits 3:0), the frame type (bits 5:4), the
 * multicast bit (bit 10), the HT-control-valid bit (bit 13) and the
 * fixed-rate bit (bit 31).  Word 3: the "protect the frame" bit (bit 1),
 * the remaining transmit count (bits 15:11), the sequence number (bits
 * 27:16), the BA-disable bit (bit 28) and the sequence-valid bit (bit 31).
 * Word 6: the fixed-bandwidth bit (bit 2) and the rate (bits 29:16).  Word
 * 7: the frame subtype (bits 19:16) and type (bits 21:20) again.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac2_mac.h (MT_TXD0_* to MT_TXD7_*) and mt76_connac_mac.c
 * (mt76_connac2_mac_write_txwi, mt76_connac2_mac_write_txwi_80211).
 */
#define TXD_WORD_COUNT 8U
#define TXD0_QUEUE_SHIFT 25U
#define TXD1_LONG_FORMAT 0x80000000UL
#define TXD1_BAND_GROUP 0x40000000UL
#define TXD1_OWN_MAC_SHIFT 24U
#define TXD1_TID_SHIFT 20U
#define TXD1_FORMAT_80211 2UL
#define TXD1_FORMAT_SHIFT 16U
#define TXD1_HEADER_INFO_SHIFT 11U
#define TXD2_FIXED_RATE 0x80000000UL
#define TXD2_HT_CONTROL_VALID 0x00002000UL
#define TXD2_MULTICAST 0x00000400UL
#define TXD2_TYPE_SHIFT 4U
#define TXD3_SEQUENCE_VALID 0x80000000UL
#define TXD3_BA_DISABLE 0x10000000UL
#define TXD3_SEQUENCE_SHIFT 16U
#define TXD3_REMAINING_COUNT_SHIFT 11U
#define TXD3_REMAINING_COUNT 15UL
#define TXD3_PROTECT_FRAME 0x00000002UL
#define TXD6_FIXED_BANDWIDTH 0x00000004UL
#define TXD6_RATE_SHIFT 16U
#define TXD7_TYPE_SHIFT 20U
#define TXD7_SUBTYPE_SHIFT 16U

/*
 * The limits that follow from the field widths above: a 10-bit WLAN index,
 * a 5-bit header information field (so a header of at most 62 bytes), a
 * 3-bit TID, a 6-bit own-MAC index, a 12-bit sequence number, a 14-bit rate
 * word, a 2-bit type, a 4-bit subtype and a 16-bit byte count.
 */
#define WCID_MAX 1023U
#define WCID3_MAX 4095U
#define RATE_CODE3_MAX 63U
#define HEADER_LENGTH_MAX 62U
#define TID_MAX 7U
#define OWN_MAC_MAX 63U
#define SEQUENCE_MAX 4095U
#define RATE_CODE_MAX 0x3fffU
#define FRAME_TYPE_MAX 3U
#define FRAME_SUBTYPE_MAX 15U
#define BYTE_COUNT_MAX 0xffffUL

/*
 * The buffer pointer block layout: four 16-bit MSDU identifiers, then two
 * pairs of buffer descriptors {32-bit address 0, 16-bit length 0, 16-bit
 * length 1, 32-bit address 1}.  An MSDU identifier is valid with bit 15 set
 * and the last buffer of a frame is marked with bit 15 of its length.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (struct mt76_connac_hw_txp, MT_MSDU_ID_VALID,
 * MT_TXD_LEN_LAST, MT_TXD_LEN_MASK) and mt76_connac_mac.c
 * (mt76_connac_write_hw_txp).
 */
#define TXP_MSDU_ID_VALID 0x8000U
#define TXP_LENGTH_LAST 0x8000U
#define TXP_TOKEN_MAX 0x7fffU
#define TXP_LENGTH_MAX 0xfffU
#define TXP_ADDRESS_OFFSET 8U
#define TXP_LENGTH_OFFSET 12U

/*
 * The TX-free notice layout: the first word is the notice header (the
 * packet type is in its top bits), the 16-bit field at byte 2 holds the
 * MSDU count in bits 9:0.  The entries are 32-bit words from byte 8.  An
 * entry with bit 31 set is a "pair" that names the wireless index (bits
 * 23:14) of the frames after it; any other entry names one frame by its
 * token (bits 30:16), status (bits 14:13, 0 is success) and transmit count
 * (bits 12:0).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (struct mt76_connac_tx_free), mt76_connac2_mac.h
 * (MT_TX_FREE_*) and mt7921/mac.c (mt7921_mac_tx_free).
 */
#define TXFREE_HEADER_BYTES 8U
#define TXFREE_COUNT_OFFSET 2U
#define TXFREE_COUNT_MASK 0x03ffU
#define TXFREE_PAIR 0x80000000UL
#define TXFREE_WCID_SHIFT 14U
#define TXFREE_WCID_MASK 0x03ffUL
#define TXFREE_TOKEN_SHIFT 16U
#define TXFREE_TOKEN_MASK 0x7fffUL
#define TXFREE_STATUS_SHIFT 13U
#define TXFREE_STATUS_MASK 0x03UL
#define TXFREE_COUNT_FIELD_MASK 0x1fffUL

/*
 * The fields of the connac3 transmit descriptor.
 *
 * Word 0: the byte count (bits 15:0), the packet format (bits 24:23) and the
 * queue (bits 31:25).  Word 1: the WLAN index (bits 11:0), the band group
 * (bits 13:12), the header format (bits 15:14, 2 is 802.11), the header
 * information (bits 20:16, in 16-bit units), the TID (bits 24:21), the
 * own-MAC index (bits 30:25) and the fixed-rate bit (bit 31).  Word 2: the
 * frame subtype (bits 3:0) and type (bits 5:4).  Word 3: the "protect the
 * frame" bit (bit 1), the broadcast/multicast bit (bit 4), the remaining
 * transmit count (bits 15:11), the sequence number (bits 27:16), the
 * BA-disable bit (bit 28) and the sequence-valid bit (bit 31).  Word 6: the
 * "DAS" bit (bit 2), the "DIS_MAT" bit (bit 3), the MSDU count (bits 9:4)
 * and the rate-table index (bits 21:16).  Words 4, 5 and 7 stay 0.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac3_mac.h (MT_TXD0_* to MT_TXD7_*) and mt7925/mac.c
 * (mt7925_mac_write_txwi, mt7925_mac_write_txwi_80211).
 */
#define C3_TXD1_BAND_SHIFT 12U
#define C3_TXD1_FORMAT_SHIFT 14U
#define C3_TXD1_HEADER_INFO_SHIFT 16U
#define C3_TXD1_TID_SHIFT 21U
#define C3_TXD1_OWN_MAC_SHIFT 25U
#define C3_TXD1_FIXED_RATE 0x80000000UL
#define C3_TXD3_MULTICAST 0x00000010UL
#define C3_TXD6_DAS 0x00000004UL
#define C3_TXD6_DIS_MAT 0x00000008UL
#define C3_TXD6_MSDU_COUNT_ONE 0x00000010UL

/*
 * The TX-free notice of connac3: word 0 holds the notice type (bits
 * 31:27), the MSDU count (bits 25:16, the field connac2 has) and the byte
 * count (bits 15:0); word
 * 1 the version (bits 19:16), which must be 4 or more.  The words from
 * byte 8 are a pair (bit 31 set; the wireless index in bits 23:12), a
 * header (bit 30 set; status bits 29:28, transmit count bits 27:24) or two
 * MSDU identifiers (bits 14:0 and 29:15; 0x7fff means none).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac3_mac.h (MT_TXFREE_*, MT_TXFREE0_*, MT_TXFREE_INFO_*) and
 * mt7925/mac.c (mt7925_mac_tx_free).
 */
#define TXFREE3_VERSION_OFFSET 4U
#define TXFREE3_VERSION_SHIFT 16U
#define TXFREE3_VERSION_MASK 0x0fUL
#define TXFREE3_VERSION_MIN 4UL
#define TXFREE3_PAIR 0x80000000UL
#define TXFREE3_HEADER 0x40000000UL
#define TXFREE3_WCID_SHIFT 12U
#define TXFREE3_WCID_MASK 0x0fffUL
#define TXFREE3_STATUS_SHIFT 28U
#define TXFREE3_STATUS_MASK 0x03UL
#define TXFREE3_TRIES_SHIFT 24U
#define TXFREE3_TRIES_MASK 0x0fUL
#define TXFREE3_MSDU_MASK 0x7fffUL
#define TXFREE3_MSDU_SECOND_SHIFT 15U
#define TXFREE3_MSDU_NONE 0x7fffUL

/*
 * The fixed-rate table of connac3: the firmware start fills the 12 legacy
 * rates from entry 11, in the order 1, 2, 5.5, 11, 6, 9, 12, 18, 24, 36,
 * 48 and 54 Mbit/s.  The connac2 rate word of the same 12 rates is the mode
 * (bits 9:6, CCK 0 or OFDM 1) and the index (bits 5:0) of the reference's
 * rate table.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mac80211.c (mt76_rates), mt76.h (MT_PHY_TYPE_CCK, MT_PHY_TYPE_OFDM),
 * mt792x.h (MT792x_BASIC_RATES_TBL) and mt7925/init.c
 * (mt7925_mac_init_basic_rates).
 */
#define LEGACY_RATE_COUNT 12U
#define LEGACY_RATE_INVALID 0xffffU
#define LEGACY_RATE3_FIRST 11U

static const uint16_t legacy_rate_words[LEGACY_RATE_COUNT] = {
	0x0000U, 0x0001U, 0x0002U, 0x0003U, 0x004bU, 0x004fU,
	0x004aU, 0x004eU, 0x0049U, 0x004dU, 0x0048U, 0x004cU
};

static int txd_queue_valid(enum mt792x_txq queue);
static void txd3_words(const struct mt792x_txd_request *request, uint8_t txd[MT792X_TXD_SIZE]);
static void txfree3_entry(struct mt792x_txfree_cursor *cursor, uint16_t token, struct mt792x_txfree_entry *entry);
static int txfree3_next(struct mt792x_txfree_cursor *cursor, struct mt792x_txfree_entry *entry);

/*
 * Writes a transmit descriptor.
 *
 * Nothing is written on an error.  Only connac2 is built.
 */
int
drv_mt792x_txd_build(
	enum mt792x_gen gen,
	const struct mt792x_txd_request *request,
	uint8_t txd[MT792X_TXD_SIZE])
{
	uint32_t word0;
	uint32_t word1;
	uint32_t word2;
	uint32_t word3;
	uint32_t word6;
	uint32_t word7;
	unsigned int index;

	/* Refuses a missing argument. */
	if (request == NULL || txd == NULL)
		return EINVAL;

	/* Refuses a value that names no generation. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Refuses a queue the chip does not have. */
	if (!txd_queue_valid(request->queue))
		return EINVAL;

	/* Refuses a header length that is zero, odd or too long. */
	if (request->header_length == 0 || (request->header_length & 1U) != 0)
		return EINVAL;
	if (request->header_length > HEADER_LENGTH_MAX)
		return EINVAL;
	if (request->header_length > request->frame_length)
		return EINVAL;

	/* Refuses a frame whose descriptor byte count would not fit 16 bits. */
	if ((unsigned long)request->frame_length + MT792X_TXD_SIZE > BYTE_COUNT_MAX)
		return EINVAL;

	/* Refuses values that do not fit their fields. */
	if (request->tid > TID_MAX)
		return EINVAL;
	if (request->own_mac_index > OWN_MAC_MAX)
		return EINVAL;
	if (request->sequence > SEQUENCE_MAX)
		return EINVAL;
	if (request->frame_type > FRAME_TYPE_MAX)
		return EINVAL;
	if (request->frame_subtype > FRAME_SUBTYPE_MAX)
		return EINVAL;

	/* Connac3: a 12-bit station index, a band index of 0, 1 or "automatic", a table index when fixed. */
	if (gen == MT792X_GEN_CONNAC3) {
		if (request->wcid > WCID3_MAX)
			return EINVAL;
		if (request->band_index > 1U && request->band_index != MT792X_BAND_INDEX_AUTO)
			return EINVAL;
		if (request->fixed_rate != 0 && request->rate_code > RATE_CODE3_MAX)
			return EINVAL;
		txd3_words(request, txd);
		return 0;
	}

	/* Connac2: a 10-bit station index, a band index of 0 or 1, a 14-bit rate word. */
	if (request->wcid > WCID_MAX)
		return EINVAL;
	if (request->band_index > 1U)
		return EINVAL;
	if (request->rate_code > RATE_CODE_MAX)
		return EINVAL;

	/* Word 0: the byte count of descriptor and frame, cut-through, the queue. */
	word0 = (uint32_t)request->frame_length + MT792X_TXD_SIZE;
	word0 |= (uint32_t)((uint32_t)request->queue << TXD0_QUEUE_SHIFT);

	/* Word 1: the long format, the 802.11 header, the TID, the own MAC and the station. */
	word1 = (uint32_t)TXD1_LONG_FORMAT;
	word1 |= (uint32_t)(TXD1_FORMAT_80211 << TXD1_FORMAT_SHIFT);
	word1 |= (uint32_t)((request->header_length / 2U) << TXD1_HEADER_INFO_SHIFT);
	word1 |= (uint32_t)((uint32_t)request->tid << TXD1_TID_SHIFT);
	word1 |= (uint32_t)((uint32_t)request->own_mac_index << TXD1_OWN_MAC_SHIFT);
	word1 |= request->wcid;
	if (request->band_index != 0)
		word1 |= (uint32_t)TXD1_BAND_GROUP;

	/* Word 2: the frame type and subtype, and the multicast and fixed-rate bits. */
	word2 = (uint32_t)((uint32_t)request->frame_type << TXD2_TYPE_SHIFT);
	word2 |= request->frame_subtype;
	if (request->multicast != 0)
		word2 |= (uint32_t)TXD2_MULTICAST;
	if (request->fixed_rate != 0) {
		/* The chip adds no HT control to a fixed-rate frame. */
		word2 |= (uint32_t)TXD2_FIXED_RATE;
		word2 |= (uint32_t)TXD2_HT_CONTROL_VALID;
	}

	/* Word 3: the transmit count, protection, the sequence number and BA disable. */
	word3 = (uint32_t)(TXD3_REMAINING_COUNT << TXD3_REMAINING_COUNT_SHIFT);
	if (request->protect != 0)
		word3 |= (uint32_t)TXD3_PROTECT_FRAME;
	if (request->fixed_rate != 0)
		word3 |= (uint32_t)TXD3_BA_DISABLE;
	if (request->set_sequence != 0) {
		word3 |= (uint32_t)TXD3_SEQUENCE_VALID;
		word3 |= (uint32_t)((uint32_t)request->sequence << TXD3_SEQUENCE_SHIFT);
	}

	/* Word 6: the fixed bandwidth and the rate of a fixed-rate frame. */
	word6 = 0;
	if (request->fixed_rate != 0) {
		word6 |= (uint32_t)TXD6_FIXED_BANDWIDTH;
		word6 |= (uint32_t)((uint32_t)request->rate_code << TXD6_RATE_SHIFT);
	}

	/* Word 7: the frame type and subtype once more. */
	word7 = (uint32_t)((uint32_t)request->frame_type << TXD7_TYPE_SHIFT);
	word7 |= (uint32_t)((uint32_t)request->frame_subtype << TXD7_SUBTYPE_SHIFT);

	/* Stores the words; words 4 and 5 (packet number and status control) stay 0. */
	for (index = 0; index < TXD_WORD_COUNT; index++)
		mt792x_le32_store(txd + 4U * index, 0);
	mt792x_le32_store(txd, word0);
	mt792x_le32_store(txd + 4, word1);
	mt792x_le32_store(txd + 8, word2);
	mt792x_le32_store(txd + 12, word3);
	mt792x_le32_store(txd + 24, word6);
	mt792x_le32_store(txd + 28, word7);

	/* Succeeded: the descriptor is written. */
	return 0;
}

/*
 * Writes a buffer pointer block for one buffer.
 *
 * Nothing is written on an error.  The block is the same on both
 * generations.
 */
int
drv_mt792x_txp_build(
	enum mt792x_gen gen,
	uint16_t token,
	uint32_t address,
	uint16_t length,
	uint8_t txp[MT792X_TXP_SIZE])
{
	unsigned int index;

	/* Refuses a missing argument. */
	if (txp == NULL)
		return EINVAL;

	/* Refuses a value that names no generation. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Refuses a token that is 0 or does not fit 15 bits. */
	if (token == 0 || token > TXP_TOKEN_MAX)
		return EINVAL;

	/* Refuses a buffer length that is 0 or does not fit 12 bits. */
	if (length == 0 || length > TXP_LENGTH_MAX)
		return EINVAL;

	/* Clears the whole block. */
	for (index = 0; index < MT792X_TXP_SIZE; index++)
		txp[index] = 0;

	/* Names the frame by its token, marked valid. */
	mt792x_le16_store(txp, (uint16_t)(token | TXP_MSDU_ID_VALID));

	/* Points the first buffer at the frame and marks it as the last. */
	mt792x_le32_store(txp + TXP_ADDRESS_OFFSET, address);
	mt792x_le16_store(txp + TXP_LENGTH_OFFSET, (uint16_t)(length | TXP_LENGTH_LAST));

	/* Succeeded: the block is written. */
	return 0;
}

/*
 * Starts reading a TX-free notice.
 *
 * The notice's entries are read one at a time by
 * drv_mt792x_txfree_next().  Connac3 needs the notice version 4 or more.
 */
int
drv_mt792x_txfree_begin(
	enum mt792x_gen gen,
	const uint8_t *frame,
	size_t length,
	struct mt792x_txfree_cursor *cursor)
{
	/* Refuses a missing argument. */
	if (frame == NULL || cursor == NULL)
		return EINVAL;

	/* Refuses a value that names no generation. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Refuses a notice shorter than its header. */
	if (length < TXFREE_HEADER_BYTES)
		return EINVAL;

	/* Refuses a connac3 notice of a version older than 4. */
	if (gen == MT792X_GEN_CONNAC3) {
		if (((mt792x_le32_load(frame + TXFREE3_VERSION_OFFSET) >> TXFREE3_VERSION_SHIFT) & TXFREE3_VERSION_MASK) < TXFREE3_VERSION_MIN)
			return EINVAL;
	}

	/* Starts at the first entry with the MSDU count the header announces. */
	cursor->gen = gen;
	cursor->frame = frame;
	cursor->length = length;
	cursor->offset = TXFREE_HEADER_BYTES;
	cursor->remaining = (uint32_t)(mt792x_le16_load(frame + TXFREE_COUNT_OFFSET) & TXFREE_COUNT_MASK);

	/* No pair has been seen yet, so no frame has a wireless index. */
	cursor->wcid = 0;
	cursor->has_wcid = 0;
	cursor->reserved = 0;
	cursor->pending_second = 0;
	cursor->reserved2 = 0;
	cursor->second_token = 0;
	cursor->header_status = 0;
	cursor->header_count = 0;
	cursor->reserved3[0] = 0;
	cursor->reserved3[1] = 0;

	/* Succeeded: the cursor is at the first entry. */
	return 0;
}

/*
 * Returns the next frame of a TX-free notice.
 *
 * *entry is written only when a frame is returned.
 */
int
drv_mt792x_txfree_next(
	struct mt792x_txfree_cursor *cursor,
	struct mt792x_txfree_entry *entry)
{
	uint32_t word;
	uint32_t count;

	/* Refuses a missing argument. */
	if (cursor == NULL || entry == NULL)
		return EINVAL;

	/* Connac3 words carry two MSDU identifiers and header words. */
	if (cursor->gen == MT792X_GEN_CONNAC3)
		return txfree3_next(cursor, entry);

	/* Reads words until a frame entry is found or the notice ends. */
	while (cursor->remaining != 0) {
		/* Ends the notice when the next word lies past its bytes. */
		if (cursor->offset > cursor->length || cursor->length - cursor->offset < 4U)
			return ENOENT;

		/* Takes the next word. */
		word = mt792x_le32_load(cursor->frame + cursor->offset);
		cursor->offset += 4U;

		/* A pair sets the wireless index of the frames after it and is not a frame. */
		if ((word & TXFREE_PAIR) != 0) {
			cursor->wcid = (uint16_t)((word >> TXFREE_WCID_SHIFT) & TXFREE_WCID_MASK);
			cursor->has_wcid = 1;
			continue;
		}

		/* A frame entry counts against the notice's MSDU count. */
		cursor->remaining--;

		/* Describes the frame: token, wireless index, status and transmit count. */
		count = word & TXFREE_COUNT_FIELD_MASK;
		entry->token = (uint16_t)((word >> TXFREE_TOKEN_SHIFT) & TXFREE_TOKEN_MASK);
		entry->wcid = 0;
		if (cursor->has_wcid != 0)
			entry->wcid = cursor->wcid;
		entry->status = (uint8_t)((word >> TXFREE_STATUS_SHIFT) & TXFREE_STATUS_MASK);
		if (count > 255U)
			count = 255U;
		entry->tx_count = (uint8_t)count;
		entry->has_wcid = cursor->has_wcid;
		entry->reserved = 0;

		/* Succeeded: one frame is returned. */
		return 0;
	}

	/* The announced number of frames has been returned. */
	return ENOENT;
}

/* Tells whether the queue is one the chip has. */
static int
txd_queue_valid(
	enum mt792x_txq queue)
{
	/* The four access categories and the "ALTX" queue exist. */
	switch (queue) {
	case MT792X_TXQ_AC_BE:
	case MT792X_TXQ_AC_BK:
	case MT792X_TXQ_AC_VI:
	case MT792X_TXQ_AC_VO:
	case MT792X_TXQ_ALT:
		return 1;
	default:
		break;
	}

	/* Any other value is no queue. */
	return 0;
}

/*
 * Returns the rate_code of a fixed-rate frame sent at one legacy rate.
 *
 * The 12 rates are in the order of their bits in the capabilities.
 */
uint16_t
drv_mt792x_txd_legacy_rate_code(
	enum mt792x_gen gen,
	unsigned int rate_index)
{
	/* Refuses a rate the 12 do not include. */
	if (rate_index >= LEGACY_RATE_COUNT)
		return LEGACY_RATE_INVALID;

	/* Connac3 numbers the rates in the firmware's fixed-rate table. */
	if (gen == MT792X_GEN_CONNAC3)
		return (uint16_t)(LEGACY_RATE3_FIRST + rate_index);

	/* Connac2 sends the rate word itself. */
	if (gen == MT792X_GEN_CONNAC2)
		return legacy_rate_words[rate_index];

	/* Any other value names no generation. */
	return LEGACY_RATE_INVALID;
}

/* Writes the eight words of a connac3 descriptor; the request is checked. */
static void
txd3_words(
	const struct mt792x_txd_request *request,
	uint8_t txd[MT792X_TXD_SIZE])
{
	uint32_t word0;
	uint32_t word1;
	uint32_t word2;
	uint32_t word3;
	uint32_t word6;
	unsigned int index;
	unsigned int band;

	/* Word 0: the byte count of descriptor and frame, cut-through, the queue. */
	word0 = (uint32_t)request->frame_length + MT792X_TXD_SIZE;
	word0 |= (uint32_t)((uint32_t)request->queue << TXD0_QUEUE_SHIFT);

	/* Word 1: the station, the band (0 when automatic), the 802.11 header, the TID, the own MAC. */
	band = request->band_index;
	if (band == MT792X_BAND_INDEX_AUTO)
		band = 0;
	word1 = request->wcid;
	word1 |= (uint32_t)((uint32_t)band << C3_TXD1_BAND_SHIFT);
	word1 |= (uint32_t)(TXD1_FORMAT_80211 << C3_TXD1_FORMAT_SHIFT);
	word1 |= (uint32_t)((uint32_t)(request->header_length / 2U) << C3_TXD1_HEADER_INFO_SHIFT);
	word1 |= (uint32_t)((uint32_t)request->tid << C3_TXD1_TID_SHIFT);
	word1 |= (uint32_t)((uint32_t)request->own_mac_index << C3_TXD1_OWN_MAC_SHIFT);
	if (request->fixed_rate != 0)
		word1 |= (uint32_t)C3_TXD1_FIXED_RATE;

	/* Word 2: the frame type and subtype. */
	word2 = (uint32_t)((uint32_t)request->frame_type << TXD2_TYPE_SHIFT);
	word2 |= request->frame_subtype;

	/* Word 3: the transmit count, protection, multicast, BA disable and the sequence number. */
	word3 = (uint32_t)(TXD3_REMAINING_COUNT << TXD3_REMAINING_COUNT_SHIFT);
	if (request->protect != 0)
		word3 |= (uint32_t)TXD3_PROTECT_FRAME;
	if (request->multicast != 0)
		word3 |= (uint32_t)C3_TXD3_MULTICAST;
	if (request->fixed_rate != 0)
		word3 |= (uint32_t)TXD3_BA_DISABLE;
	if (request->set_sequence != 0) {
		word3 |= (uint32_t)TXD3_SEQUENCE_VALID;
		word3 |= (uint32_t)((uint32_t)request->sequence << TXD3_SEQUENCE_SHIFT);
	}

	/* Word 6: one MSDU, and the table index of a fixed-rate frame. */
	word6 = (uint32_t)(C3_TXD6_DAS | C3_TXD6_DIS_MAT | C3_TXD6_MSDU_COUNT_ONE);
	if (request->fixed_rate != 0)
		word6 |= (uint32_t)((uint32_t)request->rate_code << TXD6_RATE_SHIFT);

	/* Stores the words; 4, 5 and 7 stay 0. */
	for (index = 0; index < TXD_WORD_COUNT; index++)
		mt792x_le32_store(txd + 4U * index, 0);
	mt792x_le32_store(txd, word0);
	mt792x_le32_store(txd + 4, word1);
	mt792x_le32_store(txd + 8, word2);
	mt792x_le32_store(txd + 12, word3);
	mt792x_le32_store(txd + 24, word6);
}

/* Fills the entry of one returned MSDU of a connac3 notice. */
static void
txfree3_entry(
	struct mt792x_txfree_cursor *cursor,
	uint16_t token,
	struct mt792x_txfree_entry *entry)
{
	/* The frame counts against the notice's MSDU count. */
	cursor->remaining--;

	/* The status and the transmit count are the last header word's. */
	entry->token = token;
	entry->wcid = 0;
	if (cursor->has_wcid != 0)
		entry->wcid = cursor->wcid;
	entry->status = cursor->header_status;
	entry->tx_count = cursor->header_count;
	entry->has_wcid = cursor->has_wcid;
	entry->reserved = 0;
}

/* Returns the next frame of a connac3 TX-free notice. */
static int
txfree3_next(
	struct mt792x_txfree_cursor *cursor,
	struct mt792x_txfree_entry *entry)
{
	uint32_t word;
	uint32_t first;
	uint32_t second;

	/* Reads words until a frame is found or the notice ends. */
	while (cursor->remaining != 0) {
		/* The second identifier of the last word is returned first. */
		if (cursor->pending_second != 0) {
			cursor->pending_second = 0;
			txfree3_entry(cursor, cursor->second_token, entry);
			return 0;
		}

		/* Ends the notice when the next word lies past its bytes. */
		if (cursor->offset > cursor->length || cursor->length - cursor->offset < 4U)
			return ENOENT;

		/* Takes the next word. */
		word = mt792x_le32_load(cursor->frame + cursor->offset);
		cursor->offset += 4U;

		/* A pair sets the wireless index of the frames after it and clears the header. */
		if ((word & TXFREE3_PAIR) != 0) {
			cursor->wcid = (uint16_t)((word >> TXFREE3_WCID_SHIFT) & TXFREE3_WCID_MASK);
			cursor->has_wcid = 1;
			cursor->header_status = 0;
			cursor->header_count = 0;
			continue;
		}

		/* A header word holds the status and the tries of the frames after it. */
		if ((word & TXFREE3_HEADER) != 0) {
			cursor->header_status = (uint8_t)((word >> TXFREE3_STATUS_SHIFT) & TXFREE3_STATUS_MASK);
			cursor->header_count = (uint8_t)((word >> TXFREE3_TRIES_SHIFT) & TXFREE3_TRIES_MASK);
			continue;
		}

		/* Otherwise two identifiers; 0x7fff is no frame and is not counted. */
		first = word & TXFREE3_MSDU_MASK;
		second = (word >> TXFREE3_MSDU_SECOND_SHIFT) & TXFREE3_MSDU_MASK;
		if (first != TXFREE3_MSDU_NONE) {
			if (second != TXFREE3_MSDU_NONE) {
				cursor->pending_second = 1;
				cursor->second_token = (uint16_t)second;
			}
			txfree3_entry(cursor, (uint16_t)first, entry);
			return 0;
		}
		if (second != TXFREE3_MSDU_NONE) {
			txfree3_entry(cursor, (uint16_t)second, entry);
			return 0;
		}
	}

	/* The announced number of frames has been returned. */
	return ENOENT;
}
