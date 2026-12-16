/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MT792x commands that describe the station's own interface (device
 * information), its BSS (BSS information) and the access point it talks to
 * (the station record, with its keys and block-ack sessions).
 *
 * The station runs one interface: own-MAC index 0, BSS index 0, WMM set 0.
 * The access point gets a wireless-table index from the driver; group
 * traffic uses a second index reserved for it.  Builders follow the common
 * contract of mt792x-cmdfw.h.  Every builder here answers with the unified
 * result (MT792X_MCU_ANSWER_UNI_STATUS) unless its comment says otherwise.
 * The connac3 layouts are cited per block in the .c file; the TLV order of
 * each command is the reference's.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_CMDBSS_H
#define KERN_DRIVERS_MT792X_CMDBSS_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/net/wlan-link.h>

#include "mt792x-caps.h"
#include "mt792x-devices.h"
#include "mt792x-mcu.h"

/*
 * The wireless-table indexes this driver uses: the chip has 20; the last
 * one is the station's own group record (group keys and group traffic),
 * access points get 1..14.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt792x.h
 * (MT792x_WTBL_SIZE, MT792x_WTBL_RESERVED).
 */
#define MT792X_WCID_COUNT 20U
#define MT792X_WCID_GROUP 19U
#define MT792X_WCID_AP_FIRST 1U
#define MT792X_WCID_AP_LAST 14U

/* The station record states. */
enum mt792x_sta_state {
	MT792X_STA_STATE_NONE = 0,
	MT792X_STA_STATE_ASSOC = 2
};

/* The interface: active or not, and its MAC address. */
struct mt792x_dev_info {
	uint8_t active;
	uint8_t own_mac_index;
	uint8_t band_index;
	uint8_t reserved;
	uint8_t address[6];
};

/*
 * The BSS's basic information and its channel.
 *
 * connected: 0 before association (BSSID set for the join), 1 after.
 * primary/center use 802.11 channel numbers; width_code WLAN_LINK_WIDTH_*;
 * band WLAN_BAND_*.  beacon_interval in TU, dtim_period beacons.
 * legacy_rates as in struct wlan_link_capabilities.  qos 1 when the access
 * point sent a WMM element.  he_bss_color 0 when HE is not used.
 * tx_streams is the radio's transmit stream count and rx_chains its receive
 * chain mask (3 for two chains), both from the NIC capabilities;
 * he_tx_mcs_80/he_tx_mcs_160 are the radio's own HE transmit MCS-NSS maps
 * (0xffff when unsupported).  band_index is the hardware band
 * (drv_mt792x_devices_band_index() or a grant's; connac2 always 0) and
 * own_address the station's MAC address; connac3 uses both (BASIC and MLD
 * TLVs), connac2 ignores them.  security is MT792X_BSS_SECURITY_OPEN until
 * the connection's first key, and MT792X_BSS_SECURITY_CCMP from the BSS
 * information sent just before that key onward (connac3 SEC TLV; connac2
 * ignores it).
 */
struct mt792x_bss_info {
	uint8_t active;
	uint8_t connected;
	uint8_t bss_index;
	uint8_t own_mac_index;
	uint8_t wmm_index;
	uint8_t band;
	uint8_t primary;
	uint8_t center;
	uint8_t width_code;
	uint8_t dtim_period;
	uint8_t qos;
	uint8_t he;
	uint8_t he_bss_color;
	uint8_t reserved[3];
	uint16_t ap_wcid;
	uint16_t group_wcid;
	uint16_t beacon_interval;
	uint16_t legacy_rates;
	uint8_t bssid[6];
	uint8_t tx_streams;
	uint8_t rx_chains;
	uint16_t he_tx_mcs_80;
	uint16_t he_tx_mcs_160;
	uint8_t band_index;
	uint8_t reserved2;
	uint8_t own_address[6];
	uint8_t security;
	uint8_t reserved3[3];
};

/* The values of struct mt792x_bss_info.security. */
#define MT792X_BSS_SECURITY_OPEN 0U
#define MT792X_BSS_SECURITY_CCMP 1U

/*
 * One station record: the access point's (group = 0, connection type
 * "infrastructure AP", address = its BSSID) or the station's own group
 * record (group = 1, connection type "broadcast", wcid
 * MT792X_WCID_GROUP, address = the BSSID once associated, else broadcast).
 */
struct mt792x_sta_info {
	uint8_t bss_index;
	uint8_t own_mac_index;
	uint16_t wcid;
	uint16_t aid;
	uint8_t enable;
	uint8_t state;
	uint8_t address[6];
	uint8_t has_caps;
	uint8_t group;
	struct mt792x_sta_caps caps;
	uint8_t rcpi;			/* initial signal, 2 * dBm + 220 */
	uint8_t reserved;
	uint16_t basic_rates;		/* the BSS's basic rates, as legacy_rates */
};

/*
 * One CCMP key for a station record (add = 0 removes the record's key).
 * peer_address is the record's peer (the access point's address for the
 * pairwise key, the BSSID for a group key); connac3 sends it, connac2
 * ignores it.
 */
struct mt792x_key_info {
	uint8_t bss_index;
	uint8_t add;
	uint16_t wcid;
	uint8_t key_index;
	uint8_t reserved[3];
	uint8_t key[16];
	uint8_t peer_address[6];
	uint8_t reserved2[2];
};

/*
 * One block-ack session of a station record.  On connac2 a session is set
 * up with two commands, in this order: one with wtbl nonzero (the station
 * record's WTBL TLV with the block-ack entry; a recipient session names the
 * peer's address), then one with wtbl zero (the block-ack TLV).  Connac3
 * sends the block-ack TLV alone (drv_mt792x_cmd_sta_ba_needs_wtbl()).
 */
struct mt792x_ba_info {
	uint8_t bss_index;
	uint8_t tid;
	uint16_t wcid;
	uint8_t enable;
	uint8_t originator;
	uint16_t window;
	uint16_t start_sequence;
	uint8_t wtbl;
	uint8_t reserved;
	uint8_t peer_address[6];
};

/* The EDCA parameters of the four access categories (order WLAN_LINK_AC_*). */
struct mt792x_edca_info {
	uint8_t bss_index;
	uint8_t reserved[3];
	struct wlan_link_edca ac[WLAN_LINK_AC_COUNT];
};

/* The beacon-filter command of a BSS: the interval and the DTIM period it watches. */
struct mt792x_bcnft_info {
	uint8_t bss_index;
	uint8_t dtim_period;
	uint16_t beacon_interval;
};

/* The device information command (DEV_INFO, tag active). */
int drv_mt792x_cmd_dev_info_build(enum mt792x_gen gen,
	const struct mt792x_dev_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The BSS information command.
 *
 * Connac2: the BASIC TLV always; with connected = 1 also, in this order in
 * the same payload, QoS, HE_BASIC and BSS_COLOR (when he) and RLM (channel
 * and width), which the reference driver sends as separate commands.
 *
 * Connac3 (one command, as the reference sends it): the 4-byte header
 * {bss_index, 1 reserved, le16 count of the TLVs that follow} (the
 * reference's TLV helper counts the TLVs in those bytes), then BASIC
 * (active, band_index, conn_state = !connected, bmc index group_wcid,
 * station index ap_wcid, phymode as connac2, non-HT basic PHY as a PHY
 * type index rather than connac2's bit mask: 1 (ERP) on 2.4 GHz, 3 (OFDM)
 * on 5 GHz, phymode_ext 0, link index bss_index), SEC (security OPEN: mode
 * 0, status 1, cipher 0; CCMP: mode 7 (WPA2-PSK), status 6, cipher 4;
 * EINVAL for another value), RATE (basic rate of the band; broadcast and
 * multicast fixed-rate index of the band's lowest mandatory rate: 11
 * (1 Mbit/s) on 2.4 GHz, 15 (6 Mbit/s) on 5 GHz, see
 * drv_mt792x_txd_legacy_rate_code()), QBSS (qos), MLD ("no MLD": link id
 * 0xff, group id 0xff, own id bss_index + 32, remap 0xff, own_address),
 * IFS_TIME (slot 9 us valid), HE_BASIC and BSS_COLOR when he (BSS_COLOR
 * {enable = 1 when connected and he_bss_color is nonzero, else 0; color =
 * he_bss_color when connected, else 0}); when connected, RLM and then
 * 11V_MBSSID {max indicator 0, index 0, transmitting BSS 0} (the values
 * for an access point outside a multiple-BSSID set, as the reference sends
 * for one).
 *
 * The connac3 RLM TLV (16 bytes) differs from connac2's: {control =
 * primary, center, center2 0, bandwidth code = width_code, tx streams =
 * rx streams = tx_streams (a stream count; rx_chains is not used), HT
 * operation 4 (0 at 20 MHz), secondary offset (1 when primary < center, 3
 * when primary > center, else 0), band 1 (2.4 GHz) or 2 (5 GHz), 3 pad};
 * it has no short-slot byte, so the last three fields sit one byte earlier
 * than on connac2.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (MODE_OPEN, MODE_WPA2_PSK), mt7925/mcu.h
 * (CONNAC3_CIPHER_AES_CCMP, struct bss_rlm_tlv) and mt76_connac_mcu.h
 * (PHY_TYPE_ERP_INDEX, PHY_TYPE_OFDM_INDEX).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_add_bss_info_sta and its TLV functions,
 * mt7925_mcu_bss_rlm_tlv, mt7925_mcu_bss_sec_tlv,
 * mt7925_mcu_bss_color_tlv) and mt76_connac_mcu.c
 * (mt76_connac_mcu_add_nested_tlv).
 */
int drv_mt792x_cmd_bss_info_build(enum mt792x_gen gen,
	const struct mt792x_bss_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The station record command.
 *
 * Connac2, its TLVs in this order: BASIC (enable, state, connection type
 * as the record's kind says, AID, address); when has_caps and state is
 * ASSOC, HT, VHT, HE and HE_V2 (as phy_modes says), PHY and RA; STATE;
 * then the WTBL TLV, a nested list from which the firmware builds the
 * record's wireless-table entry (GENERIC, RX and HDR_TRANS, plus HT, VHT
 * and SMPS when the record has those capabilities).  A group record
 * carries BASIC and the WTBL TLV (GENERIC, RX, HDR_TRANS) only.  enable = 0
 * builds the removal: BASIC (disconnected) and an empty WTBL TLV.
 *
 * Connac3, access point record with enable = 1: BASIC, PHY, then (when
 * has_caps and state is ASSOC, as phy_modes says) HT, VHT and HE_V2, then
 * RA, STATE (the version-2 layout: state, flags 0, and for a VHT record
 * vht_opmode = width code | nss << 4, the stream count not less one as on
 * connac2; it has no rcpi byte, so rcpi is unused), MLD when state is
 * not NONE (the peer address, primary and station index = wcid, one link
 * {wcid, bss_index}), HDR_TRANS (to-DS, receive header translation off).
 * Group record (group = 1, enable = 1): HDR_TRANS only (the reference
 * sends no BASIC for it).  enable = 0: REMOVE (action 0) and MLD_OFF,
 * nothing else.
 *
 * The connac3 PHY TLV (12 bytes): {basic rate (basic_rates in the band's
 * own rate order, as connac2), PHY type (as connac2), A-MPDU byte =
 * (caps.ampdu_exponent & 3) | caps.mpdu_density_code << 2, RTS policy 0,
 * rcpi 0, maximum A-MPDU length = caps.ampdu_exponent (0..7, the field
 * connac2 does not have), 1 reserved}.  The exponent is the access
 * point's VHT exponent when the link has one (struct
 * wlan_link_capabilities), which is what the reference's maximum of the
 * HT and VHT exponents gives.  An access point record with enable = 1 and
 * has_caps = 0 (state NONE, before association) still reads caps.band
 * (PHY type DSSS | ERP on 2.4 GHz, OFDM on 5 GHz; A-MPDU byte and length
 * 0) and caps.legacy_rates (RA legacy word), so the caller fills those two
 * fields, for example with drv_mt792x_caps_sta_legacy(); connac3 returns
 * EINVAL for such a record whose caps.legacy_rates is 0.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_sta_cmd, mt7925_mcu_sta_update and the TLV
 * functions it calls, mt7925_mcu_sta_phy_tlv) and mt76_connac_mcu.h
 * (struct sta_rec_phy).
 */
int drv_mt792x_cmd_sta_rec_build(enum mt792x_gen gen,
	const struct mt792x_sta_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The key TLV of a station record (connac2 KEY_V2, connac3 KEY_V3).
 * Connac3: add 1 installs and 0 removes (the opposite of connac2's wire
 * byte), the CCMP cipher number of connac3, tx_key and key_type 1 for a
 * pairwise key (wcid other than MT792X_WCID_GROUP), 0 for the group key,
 * peer_address, management protection 1, the 16 key bytes.  A removal
 * (add 0) writes the same record fields (tx_key, key_type, peer_address,
 * BSS and wcid, management protection) and leaves the cipher, key index,
 * key length and key bytes 0.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_sta_key_tlv) and mt7925/mcu.h
 * (struct sta_rec_sec_uni, CONNAC3_CIPHER_AES_CCMP).
 */
int drv_mt792x_cmd_sta_key_build(enum mt792x_gen gen,
	const struct mt792x_key_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The block-ack TLV of a station record, or its WTBL entry (info->wtbl).
 * Connac3: the unified block-ack TLV alone {tid, type originator or
 * recipient, amsdu 0, enable bit = enable << tid, start sequence, window};
 * info->wtbl nonzero is ENOTSUP (connac3 has no such step).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_sta_ba), mt7925/mcu.h (struct sta_rec_ba_uni)
 * and mt76_connac_mcu.h (MT_BA_TYPE_ORIGINATOR, MT_BA_TYPE_RECIPIENT).
 */
int drv_mt792x_cmd_sta_ba_build(enum mt792x_gen gen,
	const struct mt792x_ba_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * Tells whether a block-ack session of gen needs the WTBL step before the
 * block-ack TLV: 1 for connac2, 0 for connac3 and an unknown generation.
 * Pure.
 */
int drv_mt792x_cmd_sta_ba_needs_wtbl(enum mt792x_gen gen);

/*
 * The EDCA command (connac2: CE SET_EDCA_PARMS; connac3: unified EDCA).
 * Contention windows are sent as 2^ecw - 1, TXOP in 32 us units.  Answer
 * kind NONE: the reference driver sends it without waiting, and the
 * header of a CE set command does not ask the firmware for an
 * acknowledgement, so waiting for an answer could end in the firmware
 * limit.
 *
 * Connac3: unified EDCA_UPDATE, {bss_index, 1 reserved, le16 TLV count 4
 * (the reference's TLV helper counts the TLVs in those bytes)} then one
 * TLV per access category in the order voice, video, best effort,
 * background (queue numbers 0..3 of the reference), set mask 0x0f, cw_min
 * and cw_max as the exponents ecw, TXOP in 32 us units, AIFSN; answer kind
 * PAYLOAD (the reference waits for the answer but reads neither its
 * command number nor its status, mt792x-cmdfw.h), so the caller sends it
 * with purpose IGNORE.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_set_tx), mt76_connac_mcu.c
 * (mt76_connac2_mcu_fill_message) and mt7925/mcu.c (mt7925_mcu_set_tx).
 */
int drv_mt792x_cmd_edca_build(enum mt792x_gen gen,
	const struct mt792x_edca_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The beacon-filter command (unified BSS information, tag BCNFT): from
 * now on the firmware watches the beacons of the access point the BSS is
 * joined to and reports their loss with a beacon-loss event, instead of the
 * host counting beacons.  The payload is the BSS request header, then one
 * tag-length-value {tag 22, length 8, le16 beacon interval in TU, u8 DTIM
 * period, 1 pad}.  Sent after the association.  Connac3 has its own
 * command (not built here): ENOTSUP.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (UNI_BSS_INFO_BCNFT) and mt7921/mcu.c
 * (mt7921_mcu_uni_bss_bcnft, struct bcnft_tlv).
 */
int drv_mt792x_cmd_bss_bcnft_build(enum mt792x_gen gen,
	const struct mt792x_bcnft_info *info, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * The BSS abort command (CE SET_BSS_ABORT): ends the firmware's
 * beacon watch of the BSS, the opposite of the beacon-filter command.  The
 * payload is the BSS request header; the reference sends it without waiting
 * for an answer.  Connac3: ENOTSUP.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_CE_CMD_SET_BSS_ABORT) and mt7921/mcu.c
 * (mt7921_mcu_set_bss_pm).
 */
int drv_mt792x_cmd_bss_abort_build(enum mt792x_gen gen, uint8_t bss_index,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

#endif
