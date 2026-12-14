/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MT792x commands and events of scanning, channel residency and regulation:
 * the hardware scan of one channel, remain-on-channel for the join, the
 * channel switch of firmware without channel contexts, the channel domain
 * and the CLC power rules, and the scan-done, ROC and beacon-loss events.
 * Builders follow the common contract of mt792x-cmdfw.h.  Every connac3
 * command here reports answer kind PAYLOAD: the answer is matched by its
 * sequence number alone (mt792x-cmdfw.h, connac3 answers).  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_CMDSCAN_H
#define KERN_DRIVERS_MT792X_CMDSCAN_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-devices.h"
#include "mt792x-mcu.h"

/* The most channels one channel-domain command carries. */
#define MT792X_DOMAIN_CHANNEL_MAX 64U

/*
 * The event identifiers this module parses (connac2 values): the scan has
 * finished, the beacons of the BSS were lost (legacy events), and the
 * remain-on-channel grant (a unified event).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (event table, unified event table).
 */
#define MT792X_EVENT_SCAN_FINISHED 0x0dU
#define MT792X_EVENT_BEACON_LOST 0x13U
#define MT792X_EVENT_ROC_GRANTED 0x27U

/*
 * The connac3 identifiers of the same events (all unified, option bit 2);
 * the ROC grant keeps 0x27.  The driver tells events apart with
 * drv_mt792x_mcu_event_identify(); these name the values for the parsers.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_UNI_EVENT_SCAN_DONE, MCU_UNI_EVENT_BSS_BEACON_LOSS).
 */
#define MT792X_EVENT_SCAN_FINISHED_UNI 0x0eU
#define MT792X_EVENT_BEACON_LOST_UNI 0x0cU

/* The most channels of one band one connac3 transmit power command carries. */
#define MT792X_POWER_CHANNEL_MAX_CONNAC3 3U

/* The most channels one transmit power command carries. */
#define MT792X_POWER_CHANNEL_MAX 64U

/*
 * One channel scan.  seq is the driver's 7-bit scan number; band
 * WLAN_BAND_*; active 1 sends wildcard probes.  band_index is the hardware
 * band (connac3: its bit 0 goes to bit 7 of the scan number byte, as the
 * reference shifts it; MT792X_BAND_INDEX_AUTO thus sets bit 7); connac2
 * ignores it.
 */
struct mt792x_scan_request {
	uint8_t seq;
	uint8_t bss_index;
	uint8_t band;
	uint8_t channel;
	uint8_t active;
	uint8_t reserved[3];
	uint8_t band_index;
	uint8_t reserved2[3];
};

/* Remain-on-channel for the join: one 20 MHz channel for duration_ms. */
struct mt792x_roc_request {
	uint8_t bss_index;
	uint8_t token;
	uint8_t band;
	uint8_t channel;
	uint32_t duration_ms;
};

/* One channel of the channel domain: number, band and firmware flag bits. */
struct mt792x_domain_channel {
	uint8_t band;
	uint8_t channel;
	uint16_t reserved;
	uint32_t flags;
};

/* The channel domain: country "00" and the allowed channels. */
struct mt792x_domain {
	char alpha2[2];
	uint16_t count;
	struct mt792x_domain_channel channels[MT792X_DOMAIN_CHANNEL_MAX];
};

/* The channel to tune for firmware without channel contexts. */
struct mt792x_channel_info {
	uint8_t band;
	uint8_t primary;
	uint8_t center;
	uint8_t width_code;
	uint8_t tx_streams;
	uint8_t rx_stream_mask;
	uint8_t switch_reason;
	uint8_t reserved;
};

/*
 * The hardware scan of one channel (connac2: CE START_HW_SCAN, version 1,
 * one channel of type "specified", wildcard SSID when active, split scan,
 * dwell 0 = firmware default, BSSID broadcast ff:ff:ff:ff:ff:ff, no extra
 * information elements).  Answer NEVER: the firmware does not answer the
 * command (completion is the scan-done event), so its sequence number is not
 * held back.
 *
 * Connac3: unified SCAN_REQ, {seq | (band_index << 7) (8 bits), bss_index,
 * le16 count of the TLVs that follow (the reference's TLV helper counts
 * the TLVs in these two bytes; 5 for the TLVs below)}, then the TLVs
 * SCAN_REQ (type 1 and two probes when active, 0 and 0 when passive;
 * function split scan; dwell times 0), SSID (wildcard type bit 0, no SSID
 * entries), BSSID (broadcast), CHANNEL (type "specified", one channel
 * {band 1 for 2.4 GHz or 2 for 5 GHz, number}), MISC (no random address);
 * no IE TLV (as connac2).  Answer kind PAYLOAD; completion is the unified
 * scan-done event.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_hw_scan), mt7925/mcu.h (struct scan_*_tlv)
 * and mt76_connac_mcu.c (mt76_connac_mcu_add_nested_tlv).
 */
int drv_mt792x_cmd_scan_build(enum mt792x_gen gen,
	const struct mt792x_scan_request *request, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * Cancels the scan seq.  Connac2: answer NEVER, as the scan itself.  Connac3: unified SCAN_REQ, {seq, bss
 * index 0, 2 pad (0: the reference builds this one without its TLV
 * helper)} then the cancel TLV {is_ext_channel 0}; answer kind PAYLOAD.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_cancel_hw_scan).
 */
int drv_mt792x_cmd_scan_cancel_build(enum mt792x_gen gen, uint8_t seq,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Reads the scan number from a scan-done event payload.  Returns 0 with
 * *seq; EINVAL for NULL or a short payload.
 *
 * Connac3: the payload is 4 bytes, then TLVs {le16 tag, le16 length
 * counting the TLV header}; the event completes the scan only when it
 * carries the BASIC TLV (tag 0); *seq is the low 7 bits of payload byte 0
 * (unverified: the reference reads no number from this event).  ENOENT
 * when no BASIC TLV is found (for example an event with the channel
 * information TLV only); *seq is then not written.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/main.c (mt7925_scan_work) and mt7925/mcu.h
 * (UNI_EVENT_SCAN_DONE_BASIC).
 */
int drv_mt792x_cmd_scan_done_parse(enum mt792x_gen gen, const uint8_t *payload,
	size_t length, uint8_t *seq);

/*
 * ROC acquire (type join) and abort: unified commands (connac2 answer kind
 * UNI_STATUS, connac3 PAYLOAD); the grant itself is a later unsolicited
 * event.
 */
int drv_mt792x_cmd_roc_build(enum mt792x_gen gen,
	const struct mt792x_roc_request *request, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);
int drv_mt792x_cmd_roc_abort_build(enum mt792x_gen gen, uint8_t bss_index,
	uint8_t token, uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Reads a ROC grant event: the token and the granted duration in ms.
 * Returns 0; EINVAL for NULL or a payload that is not a grant TLV.  The ROC
 * acquire and abort payloads and the grant layout are the same on both
 * generations (only the event header differs, which mt792x-mcu strips).
 */
int drv_mt792x_cmd_roc_grant_parse(enum mt792x_gen gen, const uint8_t *payload,
	size_t length, uint8_t *token, uint32_t *duration_ms);

/*
 * Reads the hardware band a ROC grant names (the grant TLV's DBDC band
 * byte, payload offset 18).  The driver uses it as the connection's band
 * index on rows whose band_mode is not SINGLE.  Returns 0 with *band_index;
 * EINVAL as drv_mt792x_cmd_roc_grant_parse().
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (struct mt7925_roc_grant_tlv) and mt7925/mcu.c
 * (mt7925_mcu_roc_iter).
 */
int drv_mt792x_cmd_roc_grant_band_parse(enum mt792x_gen gen,
	const uint8_t *payload, size_t length, uint8_t *band_index);

/*
 * The channel switch of firmware without channel contexts (EXT
 * CHANNEL_SWITCH) or the receive path setup (EXT SET_RX_PATH, rx_path 1).
 * Payload answer.  Connac3: no such command (the channel is set by the ROC
 * grant and the BSS information's RLM TLV); the caller skips the step.
 */
int drv_mt792x_cmd_channel_build(enum mt792x_gen gen,
	const struct mt792x_channel_info *info, int rx_path, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * The channel domain (connac2: CE SET_CHAN_DOMAIN; connac3: unified
 * SET_DOMAIN_INFO).  Bandwidth fields: 2.4 GHz 20/40, 5 GHz up to 160.
 * No answer.  Connac3: {alpha2 in 4 bytes, bw_2g 0, bw_5g 3, bw_6g 3, pad}
 * then the channel TLV (tag 2, length = 8 + 8 per channel) {n_2g, n_5g,
 * n_6g 0, pad} and the channels {le16 number, le16 pad, le32 flags}, 2.4
 * GHz first; answer kind PAYLOAD.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_set_channel_domain).
 */
int drv_mt792x_cmd_domain_build(enum mt792x_gen gen,
	const struct mt792x_domain *domain, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * One CLC rule (connac2: CE SET_CLC, version 1): table index, environment
 * (indoor), the rule's alpha2 and type, then the rule payload bytes.  No
 * answer (the chip-capability event bit is not requested).  Connac3: use
 * drv_mt792x_cmd_clc3_build() (this builder returns ENOTSUP).
 */
int drv_mt792x_cmd_clc_build(enum mt792x_gen gen, uint8_t table_index,
	const char alpha2[2], const uint8_t type[2], const uint8_t *rule,
	size_t rule_length, uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * One connac3 CLC rule: unified SET_POWER_LIMIT, {4 reserved}, tag 3,
 * length = 80 + segment_length (the reference: its 84-byte header less 4,
 * plus the segment), then {version, pad, le16 segment_length,
 * table index, environment 1 (indoor), acpi_conf 0, pad, alpha2[2],
 * type[2], 64 reserved} and the segment bytes.  version is the table's
 * header byte 5 (struct mt792x_clc_table.version).  Answer kind PAYLOAD.
 * EINVAL for NULL or a segment longer than fits MT792X_MCU_PAYLOAD_MAX
 * (the caller logs the segment length when it skips one); connac2:
 * ENOTSUP.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (__mt7925_mcu_set_clc).
 */
int drv_mt792x_cmd_clc3_build(enum mt792x_gen gen, uint8_t table_index,
	uint8_t version, const char alpha2[2], const uint8_t type[2],
	const uint8_t *segment, size_t segment_length, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/* One channel's transmit power limit, in half-dBm, for every rate. */
struct mt792x_power_channel {
	uint8_t channel;
	int8_t limit_half_dbm;
};

/*
 * The transmit power limits of one band (built from the regulatory table).
 * last is nonzero on the final command of each band (the caller splits a
 * band into commands of at most 8 channels; the firmware takes a band's
 * table as complete with it).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_rate_txpower_band, last_msg).
 */
struct mt792x_power_limits {
	uint8_t band;
	uint8_t count;
	uint8_t last;
	uint8_t reserved;
	struct mt792x_power_channel channels[MT792X_POWER_CHANNEL_MAX];
};

/*
 * The per-channel transmit power limits (connac2: CE SET_RATE_TX_POWER, one
 * command per band, the reference driver's per-rate layout with every rate
 * of a channel set to its limit).  EINVAL for count 0, above
 * MT792X_POWER_CHANNEL_MAX, or when the payload would not fit
 * MT792X_MCU_PAYLOAD_MAX (more than 12 channels).  The caller splits a
 * band into commands of at most 8 channels and sets last on the final
 * command of each band.  No answer.
 *
 * Connac3: unified SET_POWER_LIMIT, {4 reserved}, tag 1, length (the
 * reference counts the whole 52-byte header in it: 52 + 450 per channel),
 * {version 0, pad, 2 reserved, count, band 1 or 2, last, limit type 0,
 * alpha2 "00" in 4 bytes, 32 pad}, then per channel {number, 449 limit
 * bytes}: 127 everywhere, the limit in the bytes the reference fills for
 * that band (2.4 GHz: 0..3 CCK; both: 4..11 OFDM, 44..60 HT, VHT 61 + 12i
 * .. 70 + 12i for i = 0..3 (the two bytes after each stay 127), 109..192
 * HE, 193..448 EHT).  At most MT792X_POWER_CHANNEL_MAX_CONNAC3
 * channels (EINVAL above); the caller splits a band into commands of 3 and
 * sets last on the final one.  Answer kind PAYLOAD.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_rate_txpower_band, mt7925_mcu_build_sku) and
 * mt7925/mcu.h (struct mt7925_tx_power_limit_tlv, struct mt7925_sku_tlv).
 */
int drv_mt792x_cmd_tx_power_build(enum mt792x_gen gen,
	const struct mt792x_power_limits *limits, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * Tests whether an unsolicited event is a beacon loss of bss_index.
 * Returns 1 or 0; 0 for NULL or a short payload.  Connac3: a unified event
 * MT792X_EVENT_BEACON_LOST_UNI whose payload byte 0 (the BSS index of its
 * 4-byte header) is bss_index.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (struct mt7925_uni_beacon_loss_event).
 */
int drv_mt792x_cmd_beacon_loss_match(enum mt792x_gen gen,
	const struct mt792x_mcu_event *event, uint8_t bss_index);

#endif
