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
 * Builders follow the common contract of mt792x-cmdfw.h.  Pure.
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

/* The most channels one transmit power command carries. */
#define MT792X_POWER_CHANNEL_MAX 64U

/*
 * One channel scan.  seq is the driver's 7-bit scan number; band
 * WLAN_BAND_*; active 1 sends wildcard probes.
 */
struct mt792x_scan_request {
	uint8_t seq;
	uint8_t bss_index;
	uint8_t band;
	uint8_t channel;
	uint8_t active;
	uint8_t reserved[3];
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
 * information elements).  Answer NONE: completion is the scan-done event.
 * Connac3 (unified SCAN_REQ) is answered with the unified result.
 */
int drv_mt792x_cmd_scan_build(enum mt792x_gen gen,
	const struct mt792x_scan_request *request, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/* Cancels the scan seq.  No answer. */
int drv_mt792x_cmd_scan_cancel_build(enum mt792x_gen gen, uint8_t seq,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Reads the scan number from a scan-done event payload.  Returns 0 with
 * *seq; EINVAL for NULL or a short payload.
 */
int drv_mt792x_cmd_scan_done_parse(enum mt792x_gen gen, const uint8_t *payload,
	size_t length, uint8_t *seq);

/*
 * ROC acquire (type join) and abort: unified commands, answered with the
 * unified result; the grant itself is a later unsolicited event.
 */
int drv_mt792x_cmd_roc_build(enum mt792x_gen gen,
	const struct mt792x_roc_request *request, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);
int drv_mt792x_cmd_roc_abort_build(enum mt792x_gen gen, uint8_t bss_index,
	uint8_t token, uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Reads a ROC grant event: the token and the granted duration in ms.
 * Returns 0; EINVAL for NULL or a payload that is not a grant TLV.
 */
int drv_mt792x_cmd_roc_grant_parse(enum mt792x_gen gen, const uint8_t *payload,
	size_t length, uint8_t *token, uint32_t *duration_ms);

/*
 * The channel switch of firmware without channel contexts (EXT
 * CHANNEL_SWITCH) or the receive path setup (EXT SET_RX_PATH, rx_path 1).
 * Payload answer.
 */
int drv_mt792x_cmd_channel_build(enum mt792x_gen gen,
	const struct mt792x_channel_info *info, int rx_path, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * The channel domain (connac2: CE SET_CHAN_DOMAIN; connac3: unified
 * SET_DOMAIN_INFO).  Bandwidth fields: 2.4 GHz 20/40, 5 GHz up to 160.
 * No answer.
 */
int drv_mt792x_cmd_domain_build(enum mt792x_gen gen,
	const struct mt792x_domain *domain, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * One CLC rule (connac2: CE SET_CLC, version 1; connac3: unified
 * SET_POWER_LIMIT): table index, environment (indoor), the rule's alpha2
 * and type, then the rule payload bytes.  No answer (the chip-capability
 * event bit is not requested).
 */
int drv_mt792x_cmd_clc_build(enum mt792x_gen gen, uint8_t table_index,
	const char alpha2[2], const uint8_t type[2], const uint8_t *rule,
	size_t rule_length, uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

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
 */
int drv_mt792x_cmd_tx_power_build(enum mt792x_gen gen,
	const struct mt792x_power_limits *limits, uint8_t *out, size_t capacity,
	size_t *length, struct mt792x_mcu_command *command);

/*
 * Tests whether an unsolicited event is a beacon loss of bss_index.
 * Returns 1 or 0; 0 for NULL or a short payload.
 */
int drv_mt792x_cmd_beacon_loss_match(enum mt792x_gen gen,
	const struct mt792x_mcu_event *event, uint8_t bss_index);

#endif
