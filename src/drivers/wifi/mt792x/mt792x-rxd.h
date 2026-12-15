/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x receive descriptor (RXD).
 *
 * Every packet on a receive ring starts with an RXD whose type says whether
 * it is a received frame, an MCU event, a TX-free notice or a transmit
 * status.  For a frame, optional groups of words follow the base words, then
 * padding, then the 802.11 frame.  This module classifies packets, finds the
 * frame and reads the security and signal information.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_RXD_H
#define KERN_DRIVERS_MT792X_RXD_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-devices.h"

/* What a receive packet is. */
enum mt792x_rx_kind {
	MT792X_RX_FRAME = 1,
	MT792X_RX_EVENT = 2,
	MT792X_RX_TXFREE = 3,
	MT792X_RX_TXS = 4,
	MT792X_RX_OTHER = 5
};

/*
 * The cipher the chip reports for CCMP (the only one this driver accepts).
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt76.h
 * (enum mt76_cipher_type).
 */
#define MT792X_RX_CIPHER_CCMP 4U

/*
 * What one received packet is.  For a frame: frame_offset/frame_length
 * locate the 802.11 frame in the packet; the security fields say what the
 * chip did; rssi_dbm is the strongest chain, -128 when unknown.
 */
struct mt792x_rxd_info {
	enum mt792x_rx_kind kind;
	uint16_t wcid;
	uint8_t channel;
	uint8_t band_index;
	uint8_t cipher;
	uint8_t key_index;
	uint8_t decrypted;
	uint8_t integrity_error;
	uint8_t fcs_error;
	uint8_t length_error;
	uint8_t header_translated;
	uint8_t amsdu;
	uint8_t fragment;
	uint8_t non_ampdu;
	uint8_t has_packet_number;
	uint8_t reserved;
	uint8_t plain_mismatch;
	int32_t rssi_dbm;
	uint64_t packet_number;
	size_t frame_offset;
	size_t frame_length;
};

/*
 * Classifies a receive packet and, for a frame, parses its descriptor.
 *
 * The packet type is bits 31:27 of word 0: 2 (normal) and 8 (normal, via
 * the MCU) are frames; 7 is an event, except that a flag (bits 19:16) of 1
 * makes it a frame; 6 is a TX-free notice; 0 a transmit status; the rest
 * OTHER.  rssi_dbm is (RCPI - 220) / 2 of the strongest chain, the RCPIs
 * being bytes 0..3 of the second word of group 3 (connac2); a chain whose
 * value is 0 dBm or more is not a measurement and is skipped.  The driver
 * keeps group 5 off (the band setup clears its enable bit, as the reference
 * driver does); a packet that carries group 5 anyway has it skipped and its
 * RSSI still taken from group 3 (the reference driver reads the RCPIs from
 * word 6 of group 5 in that case).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mac.c (mt7921_mac_fill_rx) and mt792x_mac.c
 * (mt792x_mac_init_band, group 5 cleared).
 *
 * length is the packet's bytes (the ring descriptor's length).  The
 * descriptor's own length field is not trusted beyond length.  For a frame,
 * each present group is skipped by its size (connac2: group 4 and 1 four
 * words, group 2 and 3 two words, group 5 eighteen; connac3: group 4 and 1
 * four, group 2 and 3 four, group 5 twenty-four, after eight base words);
 * the header offset field adds 2 bytes per unit.  Decrypted: the security
 * mode is nonzero and neither cipher-mismatch bit is set.  The packet number
 * comes from group 1 bytes 0..5 (byte 0 the least significant) when the
 * frame is decrypted CCMP.  A frame flagged as a cipher mismatch (not a
 * cipher length mismatch) that is not header-translated, has at least two
 * bytes and has its Protected bit (byte 1 of the frame, 0x40) clear is a
 * plain frame from a station that has a key: it is reported as cipher 0,
 * key index 0, not decrypted, without a packet number, and plain_mismatch
 * is set to 1 (Linux 7.2 mt7921/mac.c, mt7921_mac_fill_rx, takes such a
 * frame as undecrypted).  A cipher mismatch with the Protected bit set is
 * left as an encrypted frame that was not decrypted.  Returns 0 with *info written (kind always set);
 * EINVAL for NULL or a packet shorter than the base descriptor or than the
 * groups it announces (kind and the fields read so far are written).
 *
 * Connac3 (eight base words): a packet whose type is not 2 but whose bits
 * 31:16 of word 0, masked with 0x380f, equal 0x3801 is a frame too.  Word
 * 1: wcid 11:0, groups 1..5 at bits 16..20, key index 22:21, cipher
 * mismatch 23 and 24, ICV error 25, band 28:27; word 2: header translated
 * 7, header offset 15:13, security mode 20:16, A-MSDU error 23, length
 * error 24, fragment 27, not in an A-MPDU 30; word 3: channel 15:8, FCS
 * error 24; word 4: payload format 1:0 (A-MSDU when nonzero).  Groups
 * follow in the order 4, 1, 2, 3, 5 (4, 4, 4, 4 and 24 words); rssi_dbm
 * from the RCPI bytes of word 3 of group 3.  An A-MSDU error counts as a
 * length error.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac3_mac.h (MT_RXD*_*, MT_PRXV_RCPI*) and mt7925/mac.c
 * (mt7925_mac_fill_rx, mt7925_queue_rx_skb).
 */
int drv_mt792x_rxd_parse(enum mt792x_gen gen, const uint8_t *packet,
	size_t length, struct mt792x_rxd_info *info);

/*
 * Tests whether a parsed frame may go to the WLAN layer: a frame kind,
 * no FCS or length error, band index 0, not header-translated, not an
 * A-MSDU part, not a fragment, and for an encrypted frame CCMP, decrypted
 * and with a packet number.  A plain frame reported through plain_mismatch
 * has cipher 0 and is deliverable; a cipher-mismatch frame with the
 * Protected bit set is not.  Returns 1 or 0 (0 for NULL).  The same as
 * drv_mt792x_rxd_deliverable_bands(info, 0x1).
 */
int drv_mt792x_rxd_deliverable(const struct mt792x_rxd_info *info);

/*
 * The same test with band_mask (drv_mt792x_devices_rx_band_mask()) in
 * place of "band index 0": the frame's band index must have its bit set
 * in band_mask (a band index of 32 or more never does).  Returns 1 or 0
 * (0 for NULL).
 */
int drv_mt792x_rxd_deliverable_bands(const struct mt792x_rxd_info *info,
	uint32_t band_mask);

#endif
