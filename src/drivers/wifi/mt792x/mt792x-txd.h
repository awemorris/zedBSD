/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit descriptor (TXD), the buffer pointer block (TXP) and
 * the TX-free notice.
 *
 * Every 802.11 frame the driver sends is a TXD (8 little-endian words) and a
 * TXP naming a token and the frame's DMA buffer; the ring descriptor points
 * at both.  The chip later returns tokens in TX-free notices with a status
 * per frame.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_TXD_H
#define KERN_DRIVERS_MT792X_TXD_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-devices.h"

/*
 * The TXD size and the TXP size this driver writes (one buffer), and the
 * write-info area they form at the start of each token buffer.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (MT_TXD_SIZE, struct mt76_connac_hw_txp).
 */
#define MT792X_TXD_SIZE 32U
#define MT792X_TXP_SIZE 32U
#define MT792X_TXWI_SIZE (MT792X_TXD_SIZE + MT792X_TXP_SIZE)

/*
 * The queues a frame goes to: data by access category, or the "ALTX" queue.
 * The numbers are the chip's queue numbers, in the chip's order, which is the
 * reverse of the access categories' own order: background is queue 0 and
 * voice queue 3.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (mt76_connac_lmac_mapping), mt76_connac2_mac.h
 * (MT_LMAC_AC00 to MT_LMAC_AC03, MT_LMAC_ALTX0).
 */
enum mt792x_txq {
	MT792X_TXQ_AC_BK = 0,
	MT792X_TXQ_AC_BE = 1,
	MT792X_TXQ_AC_VI = 2,
	MT792X_TXQ_AC_VO = 3,
	MT792X_TXQ_ALT = 0x10
};

/*
 * What one TXD says.
 *
 * frame_length is the bytes the TXP points at (after any CCMP strip);
 * header_length the 802.11 header's; tid 0..7 (management: 0).
 * fixed_rate 1 sends at rate_code (connac2: the 14-bit rate word; connac3:
 * the fixed-rate table index) with BA disabled; protect 1 lets the chip
 * encrypt with the record's key; set_sequence 1 makes the chip use sequence.
 */
struct mt792x_txd_request {
	enum mt792x_txq queue;
	uint16_t wcid;
	uint16_t frame_length;
	uint8_t header_length;
	uint8_t tid;
	uint8_t frame_type;
	uint8_t frame_subtype;
	uint8_t own_mac_index;
	uint8_t band_index;
	uint8_t protect;
	uint8_t multicast;
	uint8_t fixed_rate;
	uint8_t set_sequence;
	uint16_t rate_code;
	uint16_t sequence;
};

/* One frame a TX-free notice returns. */
struct mt792x_txfree_entry {
	uint16_t token;
	uint16_t wcid;
	uint8_t status;
	uint8_t tx_count;
	uint8_t has_wcid;
	uint8_t reserved;
};

/*
 * A cursor over one TX-free notice; frame points into the caller's buffer.
 * header_status and header_count hold the last connac3 "header" word of
 * the current pair (0 until one is read and after each pair word).
 */
struct mt792x_txfree_cursor {
	enum mt792x_gen gen;
	const uint8_t *frame;
	size_t length;
	size_t offset;
	uint32_t remaining;
	uint16_t wcid;
	uint8_t has_wcid;
	uint8_t reserved;
	uint8_t pending_second;
	uint8_t reserved2;
	uint16_t second_token;
	uint8_t header_status;
	uint8_t header_count;
	uint8_t reserved3[2];
};

/*
 * Writes a TXD.  The packet format is "cut-through" (the chip fetches the
 * frame through the TXP), the header format 802.11.  Returns 0; EINVAL for
 * NULL, tid above 7, a header length that is odd, zero or above
 * frame_length, sequence above 4095, or (connac3) rate_code above 63 with
 * fixed_rate.
 *
 * Connac3 words: 0 = frame_length + 32 (bits 15:0), format 0 (24:23),
 * queue (31:25: the enum mt792x_txq value); 1 = wcid (11:0), band (13:12:
 * band_index, 0 when band_index is MT792X_BAND_INDEX_AUTO), header format
 * 2 (15:14), header_length / 2 (20:16), tid (24:21), own_mac_index (30:25),
 * fixed_rate (31); 2 = frame type (5:4), subtype (3:0); 3 = remaining
 * tries 15 (15:11), protect (1), multicast (4), BA disabled (28) with
 * fixed_rate, set_sequence: sequence valid (31) and sequence (27:16);
 * 4, 5, 7 = 0; 6 = "DAS" (2), MSDU count 1 (9:4), "DIS_MAT" (3),
 * rate_code (21:16) with fixed_rate.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac3_mac.h (MT_TXD*_*) and mt7925/mac.c
 * (mt7925_mac_write_txwi, mt7925_mac_write_txwi_80211).
 */
int drv_mt792x_txd_build(enum mt792x_gen gen,
	const struct mt792x_txd_request *request, uint8_t txd[MT792X_TXD_SIZE]);

/*
 * Writes a TXP for one buffer (32 bytes: four 16-bit MSDU IDs, then two
 * pointer blocks {le32 buf0, le16 len0, le16 len1, le32 buf1}): the first
 * MSDU ID is the token with its valid bit (bit 15), the first buffer the
 * frame's address and length with the last bit (bit 15); everything else
 * 0.  The same on both generations.  Returns 0; EINVAL for NULL, token 0
 * or above 0x7fff, length 0 or above 0xfff.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mac.c (mt76_connac_write_hw_txp) and mt7925/pci_mac.c
 * (mt7925e_tx_prepare_skb).
 */
int drv_mt792x_txp_build(enum mt792x_gen gen, uint16_t token, uint32_t address,
	uint16_t length, uint8_t txp[MT792X_TXP_SIZE]);

/*
 * Starts reading a TX-free notice; frame starts at its receive descriptor,
 * whose first two words are the notice's header.
 *
 * Connac2: the MSDU count is bits 9:0 of the second 16-bit word (bits 25:16
 * of the first 32-bit word); entries start at offset 8.  The count covers
 * the MSDU entries only: "pair" words (which set the wireless index) are
 * not counted.  Connac3: the count is bits 25:16 of word 0, the version
 * (word 1 bits 19:16) must be 4 or more, entries start at offset 8.
 * Returns 0; EINVAL for NULL, a short header, or (connac3) an old version.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (struct mt76_connac_tx_free), mt76_connac2_mac.h and
 * mt76_connac3_mac.h (TX-free fields), mt7921/mac.c (mt7921_mac_tx_free).
 */
int drv_mt792x_txfree_begin(enum mt792x_gen gen, const uint8_t *frame,
	size_t length, struct mt792x_txfree_cursor *cursor);

/*
 * Returns the next frame of the notice.  A "pair" word sets the wireless
 * index for the frames after it and is neither returned nor counted.
 * Returns 0 with *entry; ENOENT at the end of the notice (count MSDU
 * entries returned, or the next word would lie past length, which is not an
 * error: the notice is then short and the caller counts it); EINVAL for
 * NULL.  Token 0x7fff (connac3 "invalid") is
 * skipped.
 *
 * Connac3 words after the pair word: bit 31 set: a pair word (wcid bits
 * 23:12; clears header_status and header_count); bit 30 set: a header word
 * (status bits 29:28, tries bits 27:24), stored in the cursor, neither
 * returned nor counted; otherwise two MSDU IDs (bits 14:0 and 29:15), each
 * returned in turn (0x7fff skipped and not counted) with entry->status =
 * header_status and entry->tx_count = header_count.  Whether the header's
 * status means "acknowledged" when 0 is unverified (the reference only
 * counts it as failed when nonzero).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mac.c (mt7925_mac_tx_free).
 */
int drv_mt792x_txfree_next(struct mt792x_txfree_cursor *cursor,
	struct mt792x_txfree_entry *entry);

/*
 * The rate_code of a fixed-rate frame sent at one legacy rate.  rate_index
 * is the rate's bit in the legacy rate order of struct
 * wlan_link_capabilities (0..11: 1, 2, 5.5, 11, 6, 9, 12, 18, 24, 36, 48,
 * 54 Mbit/s).  Connac2: the rate word (mode bits 9:6, CCK 0 or OFDM 1;
 * index bits 5:0): 0x0000, 0x0001, 0x0002, 0x0003, 0x004b, 0x004f,
 * 0x004a, 0x004e, 0x0049, 0x004d, 0x0048, 0x004c.  Connac3: the index of
 * the fixed-rate table the firmware start fills with the same 12 rates in
 * the same order from entry 11: 11 + rate_index.  Returns 0xffff for an
 * unknown generation or a rate_index above 11.  Pure.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mac80211.c (mt76_rates), mt76.h (MT_PHY_TYPE_CCK, MT_PHY_TYPE_OFDM),
 * mt792x.h (MT792x_BASIC_RATES_TBL) and mt7925/init.c
 * (mt7925_mac_init_basic_rates).
 */
uint16_t drv_mt792x_txd_legacy_rate_code(enum mt792x_gen gen,
	unsigned int rate_index);

#endif
