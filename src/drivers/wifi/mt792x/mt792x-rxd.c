/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x receive descriptor.
 *
 * Declared in mt792x-rxd.h.  Both generations are built.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-rxd.h"

/*
 * The connac2 receive descriptor's first word: the packet type is in bits
 * 31:27 and a packet flag in bits 19:16.  The types: 0 transmit status, 2
 * a received frame, 6 a TX-free notice, 7 an MCU event (a flag of 1 makes
 * it a frame the MCU hands over) and 8 a received frame from the MCU.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (enum rx_pkt_type), mt76_connac2_mac.h (MT_RXD0_*) and
 * mt7921/mac.c (mt7921_queue_rx_skb).
 */
#define RXD0_TYPE_SHIFT 27U
#define RXD0_FLAG_SHIFT 16U
#define RXD0_FLAG_MASK 0x0fU
#define PACKET_TYPE_STATUS 0U
#define PACKET_TYPE_NORMAL 2U
#define PACKET_TYPE_TXFREE 6U
#define PACKET_TYPE_EVENT 7U
#define PACKET_TYPE_NORMAL_MCU 8U
#define PACKET_FLAG_EVENT_IS_FRAME 1U

/*
 * The fields of a received frame's descriptor.
 *
 * Word 1: the station index (bits 9:0), the group-present bits (bit 11
 * group 1, 12 group 2, 13 group 3, 14 group 4, 15 group 5), the security
 * mode (bits 20:16), the key index (bits 22:21), the "cipher mismatch" bit
 * (bit 23), the "cipher length mismatch" bit (bit 24), the ICV error bit
 * (bit 25), the FCS error bit (bit 27) and the band index bit (bit 28).
 * Word 2: the header translated bit (bit 13), the header offset (bits
 * 15:14, in 2-byte units), the A-MSDU error bit (bit 23), the maximum
 * length error bit (bit 24), the fragment bit (bit 27) and the non-A-MPDU
 * bit (bit 30).  Word 3: the channel (bits 15:8).  Word 4: the payload
 * format (bits 1:0), which is not 0 for a part of an A-MSDU.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac2_mac.h (MT_RXD1_NORMAL_* to MT_RXD4_NORMAL_*) and
 * mt7921/mac.c (mt7921_mac_fill_rx).
 */
#define RXD1_WCID_MASK 0x03ffU
#define RXD1_GROUP_1 0x00000800UL
#define RXD1_GROUP_2 0x00001000UL
#define RXD1_GROUP_3 0x00002000UL
#define RXD1_GROUP_4 0x00004000UL
#define RXD1_GROUP_5 0x00008000UL
#define RXD1_SECURITY_SHIFT 16U
#define RXD1_SECURITY_MASK 0x1fU
#define RXD1_KEY_SHIFT 21U
#define RXD1_KEY_MASK 0x03U
#define RXD1_CIPHER_MISMATCH 0x00800000UL
#define RXD1_CIPHER_LENGTH_MISMATCH 0x01000000UL
/* The Protected bit of the second byte of an 802.11 frame control field. */
#define FRAME_CONTROL_PROTECTED 0x40U
#define RXD1_ICV_ERROR 0x02000000UL
#define RXD1_FCS_ERROR 0x08000000UL
#define RXD1_BAND_INDEX 0x10000000UL
#define RXD2_HEADER_TRANSLATED 0x00002000UL
#define RXD2_HEADER_OFFSET_SHIFT 14U
#define RXD2_HEADER_OFFSET_MASK 0x03U
#define RXD2_AMSDU_ERROR 0x00800000UL
#define RXD2_LENGTH_ERROR 0x01000000UL
#define RXD2_FRAGMENT 0x08000000UL
#define RXD2_NON_AMPDU 0x40000000UL
#define RXD3_CHANNEL_SHIFT 8U
#define RXD4_PAYLOAD_FORMAT_MASK 0x03UL

/*
 * The sizes, in bytes, of the receive descriptor's base words and of its
 * optional groups on connac2.  The groups follow the base words in the
 * order 4, 1, 2, 3, 5.  Group 1 starts with the 6-byte packet number of a
 * decrypted frame (byte 0 is the least significant).  Group 3 is the
 * received signal vector; the second of its two words holds the received
 * channel power indicator of four chains (one byte each, chain 0 first).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mac.c (mt7921_mac_fill_rx) and mt76_connac2_mac.h (MT_PRXV_RCPI*).
 */
#define BASE_BYTES 24U
#define GROUP_4_BYTES 16U
#define GROUP_1_BYTES 16U
#define GROUP_2_BYTES 8U
#define GROUP_3_BYTES 8U
#define GROUP_5_BYTES 72U
#define PACKET_NUMBER_BYTES 6U
#define SIGNAL_WORD_OFFSET 4U
#define CHAIN_COUNT 4U

/*
 * The conversion from a received channel power indicator to dBm: one unit
 * is half a dB above -110 dBm, so the value is (indicator - 220) / 2.  The
 * strongest chain wins and a chain at or above 0 dBm is not a measurement.
 * -128 stands for "unknown".
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mac.c (mt7921_mac_fill_rx, to_rssi).
 */
#define RCPI_OFFSET 220U
#define RSSI_UNKNOWN (-128)

/*
 * The connac3 receive descriptor: eight base words (32 bytes), and the
 * groups in the order 4, 1, 2, 3, 5 of 16, 16, 16, 16 and 96 bytes.
 *
 * Word 0: the same packet type and flag as connac2; a packet whose bits
 * 31:16, masked with 0x380f, are 0x3801 is a frame whatever its type.
 * Word 1: the station (bits 11:0), the group-present bits (bits 16 to 20
 * for groups 1 to 5), the key index (bits 22:21), the cipher mismatch bits
 * (bits 23 and 24), the ICV error bit (bit 25) and the band index (bits
 * 28:27).  Word 2: the header translated bit (bit 7), the header offset
 * (bits 15:13, in 2-byte units), the security mode (bits 20:16), the A-MSDU
 * error bit (bit 23), the maximum length error bit (bit 24), the fragment
 * bit (bit 27) and the non-A-MPDU bit (bit 30).  Word 3: the channel (bits
 * 15:8) and the FCS error bit (bit 24).  Word 4: the payload format (bits
 * 1:0).  Group 3's fourth word holds the four chains' power indicators.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac3_mac.h (MT_RXD0_* to MT_RXD4_*, MT_PRXV_RCPI*) and
 * mt7925/mac.c (mt7925_mac_fill_rx, mt7925_queue_rx_skb).
 */
#define C3_BASE_BYTES 32U
#define C3_GROUP_BYTES 16U
#define C3_GROUP_5_BYTES 96U
#define C3_SIGNAL_WORD_OFFSET 12U
#define C3_SW_TYPE_SHIFT 16U
#define C3_SW_TYPE_MASK 0x380fU
#define C3_SW_TYPE_FRAME 0x3801U
#define C3_RXD1_WCID_MASK 0x0fffU
#define C3_RXD1_GROUP_1 0x00010000UL
#define C3_RXD1_GROUP_2 0x00020000UL
#define C3_RXD1_GROUP_3 0x00040000UL
#define C3_RXD1_GROUP_4 0x00080000UL
#define C3_RXD1_GROUP_5 0x00100000UL
#define C3_RXD1_KEY_SHIFT 21U
#define C3_RXD1_BAND_SHIFT 27U
#define C3_RXD1_BAND_MASK 0x03U
#define C3_RXD2_HEADER_TRANSLATED 0x00000080UL
#define C3_RXD2_HEADER_OFFSET_SHIFT 13U
#define C3_RXD2_HEADER_OFFSET_MASK 0x07U
#define C3_RXD2_SECURITY_SHIFT 16U
#define C3_RXD3_FCS_ERROR 0x01000000UL

static enum mt792x_rx_kind rxd_classify(uint32_t word0);
static enum mt792x_rx_kind rxd3_classify(uint32_t word0);
static int rxd3_parse(const uint8_t *packet, size_t length, struct mt792x_rxd_info *info);
static void rxd_plain_mismatch(const uint8_t *packet, uint32_t word1, struct mt792x_rxd_info *info);
static int32_t rxd_rcpi_to_dbm(uint8_t rcpi);
static int rxd_group_fits(size_t position, size_t size, size_t length);

/*
 * Classifies a receive packet and parses a frame's descriptor.
 *
 * *info is cleared first, so a packet that is not a frame has every field 0
 * except its kind and -128 for the signal.
 *
 * A frame the chip flags as a cipher mismatch (CM) whose Protected bit is 0
 * is a plain frame from a station that has a key (a Block Ack action frame
 * or a deauthentication without protected management frames).  It is
 * reported as plain: cipher 0, key 0, not decrypted, no packet number, and
 * plain_mismatch 1.  A cipher length mismatch, a header-translated frame,
 * a frame of under 2 bytes and a frame with the Protected bit set are not
 * changed.  The reference driver treats a CM frame with an 802.11 header
 * as undecrypted and passes it up (Linux 7.2 mt7921/mac.c,
 * mt7921_mac_fill_rx).
 */
int
drv_mt792x_rxd_parse(
	enum mt792x_gen gen,
	const uint8_t *packet,
	size_t length,
	struct mt792x_rxd_info *info)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t word2;
	uint32_t word3;
	uint32_t word4;
	size_t position;
	size_t offset_pad;
	int32_t strongest;
	int32_t signal;
	unsigned int chain;

	/* Refuses a missing argument. */
	if (packet == NULL || info == NULL)
		return EINVAL;

	/* Refuses a value that names no generation. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Starts from an empty description. */
	info->kind = MT792X_RX_OTHER;
	info->wcid = 0;
	info->channel = 0;
	info->band_index = 0;
	info->cipher = 0;
	info->key_index = 0;
	info->decrypted = 0;
	info->integrity_error = 0;
	info->fcs_error = 0;
	info->length_error = 0;
	info->header_translated = 0;
	info->amsdu = 0;
	info->fragment = 0;
	info->non_ampdu = 0;
	info->has_packet_number = 0;
	info->reserved = 0;
	info->plain_mismatch = 0;
	info->rssi_dbm = RSSI_UNKNOWN;
	info->packet_number = 0;
	info->frame_offset = 0;
	info->frame_length = 0;

	/* Refuses a packet too short to hold the first word. */
	if (length < 4U)
		return EINVAL;

	/* Classifies the packet by its first word. */
	word0 = mt792x_le32_load(packet);
	if (gen == MT792X_GEN_CONNAC3)
		info->kind = rxd3_classify(word0);
	else
		info->kind = rxd_classify(word0);

	/* Only a received frame has more to parse. */
	if (info->kind != MT792X_RX_FRAME)
		return 0;

	/* Connac3 has its own base and groups. */
	if (gen == MT792X_GEN_CONNAC3)
		return rxd3_parse(packet, length, info);

	/* Refuses a frame shorter than the base descriptor. */
	if (length < BASE_BYTES)
		return EINVAL;

	/* Reads the base words that carry the frame's flags. */
	word1 = mt792x_le32_load(packet + 4);
	word2 = mt792x_le32_load(packet + 8);
	word3 = mt792x_le32_load(packet + 12);
	word4 = mt792x_le32_load(packet + 16);

	/* Takes the station, the channel and the position of the frame. */
	info->wcid = (uint16_t)(word1 & RXD1_WCID_MASK);
	info->channel = (uint8_t)((word3 >> RXD3_CHANNEL_SHIFT) & 0xffU);
	if ((word1 & RXD1_BAND_INDEX) != 0)
		info->band_index = 1;

	/* Takes what the chip did to the frame and what it found wrong with it. */
	info->cipher = (uint8_t)((word1 >> RXD1_SECURITY_SHIFT) & RXD1_SECURITY_MASK);
	info->key_index = (uint8_t)((word1 >> RXD1_KEY_SHIFT) & RXD1_KEY_MASK);
	if (info->cipher != 0 && (word1 & (RXD1_CIPHER_MISMATCH | RXD1_CIPHER_LENGTH_MISMATCH)) == 0)
		info->decrypted = 1;
	if ((word1 & RXD1_ICV_ERROR) != 0)
		info->integrity_error = 1;
	if ((word1 & RXD1_FCS_ERROR) != 0)
		info->fcs_error = 1;
	if ((word2 & (RXD2_LENGTH_ERROR | RXD2_AMSDU_ERROR)) != 0)
		info->length_error = 1;
	if ((word2 & RXD2_HEADER_TRANSLATED) != 0)
		info->header_translated = 1;
	if ((word2 & RXD2_FRAGMENT) != 0)
		info->fragment = 1;
	if ((word2 & RXD2_NON_AMPDU) != 0)
		info->non_ampdu = 1;
	if ((word4 & RXD4_PAYLOAD_FORMAT_MASK) != 0)
		info->amsdu = 1;

	/* Skips group 4, which is not read. */
	position = BASE_BYTES;
	if ((word1 & RXD1_GROUP_4) != 0) {
		if (!rxd_group_fits(position, GROUP_4_BYTES, length))
			return EINVAL;
		position += GROUP_4_BYTES;
	}

	/* Reads group 1: the packet number of a decrypted CCMP frame. */
	if ((word1 & RXD1_GROUP_1) != 0) {
		if (!rxd_group_fits(position, GROUP_1_BYTES, length))
			return EINVAL;

		/* Byte 0 is the least significant byte of the 48-bit packet number. */
		if (info->decrypted != 0 && info->cipher == MT792X_RX_CIPHER_CCMP) {
			info->packet_number = (uint64_t)packet[position];
			info->packet_number |= (uint64_t)packet[position + 1] << 8;
			info->packet_number |= (uint64_t)packet[position + 2] << 16;
			info->packet_number |= (uint64_t)packet[position + 3] << 24;
			info->packet_number |= (uint64_t)packet[position + 4] << 32;
			info->packet_number |= (uint64_t)packet[position + 5] << 40;
			info->has_packet_number = 1;
		}
		position += GROUP_1_BYTES;
	}

	/* Skips group 2, which is not read. */
	if ((word1 & RXD1_GROUP_2) != 0) {
		if (!rxd_group_fits(position, GROUP_2_BYTES, length))
			return EINVAL;
		position += GROUP_2_BYTES;
	}

	/* Reads group 3: the strongest of the four chains' signal. */
	if ((word1 & RXD1_GROUP_3) != 0) {
		if (!rxd_group_fits(position, GROUP_3_BYTES, length))
			return EINVAL;

		/* Keeps the strongest chain that holds a measurement. */
		strongest = RSSI_UNKNOWN;
		for (chain = 0; chain < CHAIN_COUNT; chain++) {
			signal = rxd_rcpi_to_dbm(packet[position + SIGNAL_WORD_OFFSET + chain]);
			if (signal < 0 && signal > strongest)
				strongest = signal;
		}
		info->rssi_dbm = strongest;
		position += GROUP_3_BYTES;
	}

	/* Skips group 5, which is not read. */
	if ((word1 & RXD1_GROUP_5) != 0) {
		if (!rxd_group_fits(position, GROUP_5_BYTES, length))
			return EINVAL;
		position += GROUP_5_BYTES;
	}

	/* The header offset field moves the frame on by 2 bytes a unit. */
	offset_pad = 2U * (size_t)((word2 >> RXD2_HEADER_OFFSET_SHIFT) & RXD2_HEADER_OFFSET_MASK);
	position += offset_pad;

	/* Refuses a packet that leaves no byte for the frame. */
	if (position >= length)
		return EINVAL;

	/* Publishes where the 802.11 frame is. */
	info->frame_offset = position;
	info->frame_length = length - position;

	/* Reports a plain frame that the chip flagged as a cipher mismatch as plain. */
	rxd_plain_mismatch(packet, word1, info);

	/* Succeeded: the frame is located and described. */
	return 0;
}

/*
 * Tells whether a parsed frame may go to the WLAN layer.
 *
 * It returns 0 for NULL.
 */
int
drv_mt792x_rxd_deliverable(
	const struct mt792x_rxd_info *info)
{
	/* Band 0 only. */
	return drv_mt792x_rxd_deliverable_bands(info, 1U);
}

/*
 * Tells whether a parsed frame may go to the WLAN layer, with the bands it
 * may come from given as a mask.
 *
 * It returns 0 for NULL.
 */
int
drv_mt792x_rxd_deliverable_bands(
	const struct mt792x_rxd_info *info,
	uint32_t band_mask)
{
	/* Refuses a missing description. */
	if (info == NULL)
		return 0;

	/* Only a received frame can be delivered. */
	if (info->kind != MT792X_RX_FRAME)
		return 0;

	/* Refuses a frame the chip found damaged. */
	if (info->fcs_error != 0)
		return 0;
	if (info->length_error != 0)
		return 0;

	/* Refuses a frame of a band the driver does not take. */
	if (info->band_index >= 32U)
		return 0;
	if (((band_mask >> info->band_index) & 1U) == 0)
		return 0;

	/* Refuses a frame whose header the chip translated to Ethernet. */
	if (info->header_translated != 0)
		return 0;

	/* Refuses a part of an A-MSDU and a fragment, which the WLAN layer cannot take. */
	if (info->amsdu != 0)
		return 0;
	if (info->fragment != 0)
		return 0;

	/* An unencrypted frame is deliverable as it is. */
	if (info->cipher == 0)
		return 1;

	/* An encrypted frame must be CCMP, decrypted and carry its packet number. */
	if (info->cipher != MT792X_RX_CIPHER_CCMP)
		return 0;
	if (info->decrypted == 0)
		return 0;
	if (info->has_packet_number == 0)
		return 0;

	/* A decrypted CCMP frame with its packet number is deliverable. */
	return 1;
}

/* Maps the packet type (and flag) of the first word to what the packet is. */
static enum mt792x_rx_kind
rxd_classify(
	uint32_t word0)
{
	uint32_t type;
	uint32_t flag;

	/* Reads the packet type and the packet flag. */
	type = word0 >> RXD0_TYPE_SHIFT;
	flag = (word0 >> RXD0_FLAG_SHIFT) & RXD0_FLAG_MASK;

	/* Picks the kind of the packet. */
	switch (type) {
	case PACKET_TYPE_NORMAL:
	case PACKET_TYPE_NORMAL_MCU:
		return MT792X_RX_FRAME;
	case PACKET_TYPE_EVENT:
		/* An event with flag 1 is a frame the MCU hands over. */
		if (flag == PACKET_FLAG_EVENT_IS_FRAME)
			return MT792X_RX_FRAME;
		return MT792X_RX_EVENT;
	case PACKET_TYPE_TXFREE:
		return MT792X_RX_TXFREE;
	case PACKET_TYPE_STATUS:
		return MT792X_RX_TXS;
	default:
		break;
	}

	/* Any other packet type is not handled. */
	return MT792X_RX_OTHER;
}

/*
 * Converts a received channel power indicator to dBm, (indicator - 220) / 2
 * rounded toward zero.
 */
static int32_t
rxd_rcpi_to_dbm(
	uint8_t rcpi)
{
	/* An indicator at or above 220 is 0 dBm or more, which is no measurement. */
	if (rcpi >= RCPI_OFFSET)
		return (int32_t)((rcpi - RCPI_OFFSET) / 2U);

	/* A weaker indicator is a negative number of half-dB steps below. */
	return -(int32_t)((RCPI_OFFSET - rcpi) / 2U);
}

/*
 * Turns a plain frame the chip flagged as a cipher mismatch into a plain
 * frame in *info, once the frame has been located.
 *
 * It does nothing unless the security mode is nonzero, the cipher mismatch
 * bit is set, the cipher length mismatch bit is not, the header is not
 * translated, the frame has at least its frame control field and its
 * Protected bit is 0.
 */
static void
rxd_plain_mismatch(
	const uint8_t *packet,
	uint32_t word1,
	struct mt792x_rxd_info *info)
{
	/* A frame the chip did not call a cipher mismatch is left as it is. */
	if (info->cipher == 0 || (word1 & RXD1_CIPHER_MISMATCH) == 0)
		return;
	if ((word1 & RXD1_CIPHER_LENGTH_MISMATCH) != 0)
		return;

	/* A header translated frame has no 802.11 header to look at. */
	if (info->header_translated != 0)
		return;

	/* The Protected bit is in the second byte of the frame. */
	if (info->frame_length < 2U)
		return;
	if ((packet[info->frame_offset + 1U] & FRAME_CONTROL_PROTECTED) != 0)
		return;

	/* Reports the frame as a plain frame from a station that has a key. */
	info->cipher = 0;
	info->key_index = 0;
	info->decrypted = 0;
	info->has_packet_number = 0;
	info->packet_number = 0;
	info->plain_mismatch = 1;
}

/*
 * Tells whether a group of size bytes at position leaves at least one byte
 * of the packet after it.
 */
static int
rxd_group_fits(
	size_t position,
	size_t size,
	size_t length)
{
	/* The group must end before the packet does. */
	if (position + size >= length)
		return 0;

	/* The group lies inside the packet with data to follow. */
	return 1;
}

/*
 * Classifies a connac3 packet: as connac2, and a packet whose software
 * type bits say "frame" is a frame whatever its type.
 */
static enum mt792x_rx_kind
rxd3_classify(
	uint32_t word0)
{
	/* The software type bits of bits 31:16 mark a frame. */
	if (((word0 >> C3_SW_TYPE_SHIFT) & C3_SW_TYPE_MASK) == C3_SW_TYPE_FRAME)
		return MT792X_RX_FRAME;

	/* The others are told by the packet type and flag. */
	return rxd_classify(word0);
}

/* Parses the descriptor of a connac3 frame; info is cleared and kind is FRAME. */
static int
rxd3_parse(
	const uint8_t *packet,
	size_t length,
	struct mt792x_rxd_info *info)
{
	uint32_t word1;
	uint32_t word2;
	uint32_t word3;
	uint32_t word4;
	size_t position;
	int32_t strongest;
	int32_t signal;
	unsigned int chain;

	/* Refuses a frame shorter than the base descriptor. */
	if (length < C3_BASE_BYTES)
		return EINVAL;

	/* Reads the base words that carry the frame's flags. */
	word1 = mt792x_le32_load(packet + 4);
	word2 = mt792x_le32_load(packet + 8);
	word3 = mt792x_le32_load(packet + 12);
	word4 = mt792x_le32_load(packet + 16);

	/* Takes the station, the channel and the band. */
	info->wcid = (uint16_t)(word1 & C3_RXD1_WCID_MASK);
	info->channel = (uint8_t)((word3 >> RXD3_CHANNEL_SHIFT) & 0xffU);
	info->band_index = (uint8_t)((word1 >> C3_RXD1_BAND_SHIFT) & C3_RXD1_BAND_MASK);

	/* Takes what the chip did to the frame and what it found wrong with it. */
	info->cipher = (uint8_t)((word2 >> C3_RXD2_SECURITY_SHIFT) & RXD1_SECURITY_MASK);
	info->key_index = (uint8_t)((word1 >> C3_RXD1_KEY_SHIFT) & RXD1_KEY_MASK);
	if (info->cipher != 0 && (word1 & (RXD1_CIPHER_MISMATCH | RXD1_CIPHER_LENGTH_MISMATCH)) == 0)
		info->decrypted = 1;
	if ((word1 & RXD1_ICV_ERROR) != 0)
		info->integrity_error = 1;
	if ((word3 & C3_RXD3_FCS_ERROR) != 0)
		info->fcs_error = 1;
	if ((word2 & (RXD2_LENGTH_ERROR | RXD2_AMSDU_ERROR)) != 0)
		info->length_error = 1;
	if ((word2 & C3_RXD2_HEADER_TRANSLATED) != 0)
		info->header_translated = 1;
	if ((word2 & RXD2_FRAGMENT) != 0)
		info->fragment = 1;
	if ((word2 & RXD2_NON_AMPDU) != 0)
		info->non_ampdu = 1;
	if ((word4 & RXD4_PAYLOAD_FORMAT_MASK) != 0)
		info->amsdu = 1;

	/* Skips group 4, which is not read. */
	position = C3_BASE_BYTES;
	if ((word1 & C3_RXD1_GROUP_4) != 0) {
		if (!rxd_group_fits(position, C3_GROUP_BYTES, length))
			return EINVAL;
		position += C3_GROUP_BYTES;
	}

	/* Reads group 1: the packet number of a decrypted CCMP frame. */
	if ((word1 & C3_RXD1_GROUP_1) != 0) {
		if (!rxd_group_fits(position, C3_GROUP_BYTES, length))
			return EINVAL;

		/* Byte 0 is the least significant byte of the 48-bit packet number. */
		if (info->decrypted != 0 && info->cipher == MT792X_RX_CIPHER_CCMP) {
			info->packet_number = (uint64_t)packet[position];
			info->packet_number |= (uint64_t)packet[position + 1] << 8;
			info->packet_number |= (uint64_t)packet[position + 2] << 16;
			info->packet_number |= (uint64_t)packet[position + 3] << 24;
			info->packet_number |= (uint64_t)packet[position + 4] << 32;
			info->packet_number |= (uint64_t)packet[position + 5] << 40;
			info->has_packet_number = 1;
		}
		position += C3_GROUP_BYTES;
	}

	/* Skips group 2, which is not read. */
	if ((word1 & C3_RXD1_GROUP_2) != 0) {
		if (!rxd_group_fits(position, C3_GROUP_BYTES, length))
			return EINVAL;
		position += C3_GROUP_BYTES;
	}

	/* Reads group 3: the strongest of the four chains' signal. */
	if ((word1 & C3_RXD1_GROUP_3) != 0) {
		if (!rxd_group_fits(position, C3_GROUP_BYTES, length))
			return EINVAL;

		/* Keeps the strongest chain that holds a measurement. */
		strongest = RSSI_UNKNOWN;
		for (chain = 0; chain < CHAIN_COUNT; chain++) {
			signal = rxd_rcpi_to_dbm(packet[position + C3_SIGNAL_WORD_OFFSET + chain]);
			if (signal < 0 && signal > strongest)
				strongest = signal;
		}
		info->rssi_dbm = strongest;
		position += C3_GROUP_BYTES;
	}

	/* Skips group 5, which is not read. */
	if ((word1 & C3_RXD1_GROUP_5) != 0) {
		if (!rxd_group_fits(position, C3_GROUP_5_BYTES, length))
			return EINVAL;
		position += C3_GROUP_5_BYTES;
	}

	/* The header offset field moves the frame on by 2 bytes a unit. */
	position += 2U * (size_t)((word2 >> C3_RXD2_HEADER_OFFSET_SHIFT) & C3_RXD2_HEADER_OFFSET_MASK);

	/* Refuses a packet that leaves no byte for the frame. */
	if (position >= length)
		return EINVAL;

	/* Publishes where the 802.11 frame is. */
	info->frame_offset = position;
	info->frame_length = length - position;

	/* Reports a plain frame that the chip flagged as a cipher mismatch as plain. */
	rxd_plain_mismatch(packet, word1, info);

	/* Succeeded: the frame is located and described. */
	return 0;
}
