/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x scan, channel and regulatory command builders and parsers.
 *
 * Declared in mt792x-cmdscan.h.  Both generations are built, except the
 * channel switch and the connac2 CLC rule, which connac3 does not have: a
 * builder of those given connac3 answers ENOTSUP.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-cmdscan.h"

/*
 * The command numbers.
 *
 * The scan, its cancellation, the channel domain, the CLC rule and the
 * transmit power limits are "CE" commands with a bare number; the channel
 * switch and the receive path setup are extended commands under the number
 * 0xed; the remain-on-channel command is a unified one.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_CE_CMD_START_HW_SCAN, MCU_CE_CMD_CANCEL_HW_SCAN,
 * MCU_CE_CMD_SET_CHAN_DOMAIN, MCU_CE_CMD_SET_CLC,
 * MCU_CE_CMD_SET_RATE_TX_POWER, MCU_EXT_CMD_CHANNEL_SWITCH,
 * MCU_EXT_CMD_SET_RX_PATH, MCU_UNI_CMD_ROC, MCU_CMD_EXT_CID).
 */
#define COMMAND_CE_SCAN 0x03U
#define COMMAND_CE_SCAN_CANCEL 0x1bU
#define COMMAND_CE_DOMAIN 0x0fU
#define COMMAND_CE_CLC 0x5cU
#define COMMAND_CE_TX_POWER 0x5dU
#define COMMAND_EXTENDED 0xedU
#define EXTENDED_CHANNEL_SWITCH 0x08U
#define EXTENDED_SET_RX_PATH 0x4eU
#define COMMAND_UNI_ROC 0x27U

/*
 * The hardware scan request of connac2.
 *
 * The request is one 1186-byte structure: the scan header (sequence, BSS,
 * scan type, SSID type, SSID count, probes per SSID, function bits, layout
 * version), four SSID slots of 36 bytes, three times (probe delay, dwell,
 * timeout), the channel type and count, 32 channel slots of 2 bytes, the
 * length of the extra information elements and 600 bytes of them, then the
 * fields that exist from layout version 1: counts of the extended channels
 * and SSIDs, the minimum dwell, 32 extended channel slots, 6 extended SSID
 * slots, the BSSID, a random MAC, 63 pad bytes and the extended SSID type.
 * Offsets below are counted from the start of the structure.
 *
 * The values this driver sends: a wildcard SSID, "specified channels" with
 * one channel, the split-scan function bit, layout version 1, dwell and
 * timeout 0 (the firmware's own) for an active scan, 2 probes per SSID for an
 * active scan and the broadcast BSSID.  A passive scan (a channel that may
 * not be probed) names its dwell: the channel dwell, the minimum dwell and
 * the timeout are MT792X_SCAN_PASSIVE_DWELL_MS each, which is more than one
 * beacon interval (102.4 ms) so a beacon is heard once in a dwell; 0 leaves
 * them to the firmware.  The reference sends 0 for this generation and twice
 * the 60 ms channel time (MT76_CONNAC_SCAN_CHANNEL_TIME) for the next one, so
 * whether this generation's firmware takes the value is read off the
 * hardware.  The scan sequence field holds the 7-bit scan number;
 * its top bit would carry the band index, which is 0 here.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac_hw_scan_req, struct
 * mt76_connac_mcu_scan_ssid, struct mt76_connac_mcu_scan_channel,
 * SCAN_FUNC_SPLIT_SCAN) and mt76_connac.h (MT76_CONNAC_SCAN_IE_LEN).
 */
#define SCAN_PAYLOAD_BYTES 1186U
#define SCAN_OFFSET_SEQUENCE 0U
#define SCAN_OFFSET_BSS 1U
#define SCAN_OFFSET_TYPE 2U
#define SCAN_OFFSET_SSID_TYPE 3U
#define SCAN_OFFSET_PROBES 5U
#define SCAN_OFFSET_FUNCTION 6U
#define SCAN_OFFSET_VERSION 7U
#define SCAN_OFFSET_DWELL 154U
#define SCAN_OFFSET_TIMEOUT 156U
#define SCAN_OFFSET_MIN_DWELL 828U
#define SCAN_OFFSET_CHANNEL_TYPE 158U
#define SCAN_OFFSET_CHANNEL_COUNT 159U
#define SCAN_OFFSET_CHANNELS 160U
#define SCAN_OFFSET_BSSID 1110U
#define SCAN_BSSID_BYTES 6U
#define SCAN_TYPE_ACTIVE 1U
#define SCAN_SSID_TYPE_WILDCARD 0x01U
#define SCAN_PROBES_ACTIVE 2U
#define SCAN_FUNCTION_SPLIT 0x20U
#define SCAN_LAYOUT_VERSION 1U
#define SCAN_CHANNEL_TYPE_SPECIFIED 4U
#define SCAN_SEQUENCE_MAX 0x7fU

/*
 * The dwell of a passive channel scan in milliseconds (0: the firmware's own).
 * Twice the 60 ms channel time, as the reference doubles it for a passive scan.
 */
#ifndef MT792X_SCAN_PASSIVE_DWELL_MS
#define MT792X_SCAN_PASSIVE_DWELL_MS 120U
#endif

/*
 * The scan cancellation: the scan sequence, a flag for the extended channel
 * list and 2 reserved bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_cancel_hw_scan).
 */
#define SCAN_CANCEL_BYTES 4U

/*
 * The firmware's band numbers in a channel slot, a ROC request, a channel
 * domain and a power command: 1 is 2.4 GHz and 2 is 5 GHz.  (The channel
 * switch command numbers its band 0 and 1 instead.)
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac_mcu_scan_channel) and
 * mt7921/mcu.c (mt7921_mcu_set_roc).
 */
#define FIRMWARE_BAND_2GHZ 1U
#define FIRMWARE_BAND_5GHZ 2U

/*
 * The remain-on-channel commands.
 *
 * A request is 4 reserved bytes and one tag-length-value; the acquire one is
 * 24 bytes (tag 0, length, BSS, token, control channel, secondary offset,
 * band, bandwidth, center channel, second center channel, the access
 * point's bandwidth, center and second center channel, request type, the
 * maximum interval, the DBDC band, 3 reserved bytes) and the abort one is
 * 12 bytes (tag 1, length, BSS, token, DBDC band, 5 reserved bytes).  A
 * 20 MHz channel has its center at its control channel, no secondary
 * offset, bandwidth code 0; the request type is "join" (0); the DBDC band
 * is 0xff (automatic).  The grant event is 4 reserved bytes and a 20-byte
 * tag-length-value: tag 0, length, BSS, token, status, primary channel,
 * secondary offset, band, bandwidth, two center segments, request type,
 * DBDC band, 1 reserved byte, and the granted interval in milliseconds.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_set_roc, mt7921_mcu_abort_roc,
 * mt7921_mcu_uni_roc_event), mt7921/mt7921.h (UNI_ROC_ACQUIRE,
 * UNI_ROC_ABORT, MT7921_ROC_REQ_JOIN, UNI_EVENT_ROC_GRANT, struct
 * mt7921_roc_grant_tlv) and mt76_connac.h (CMD_CBW_20MHZ).
 */
#define ROC_ACQUIRE_BYTES 28U
#define ROC_ABORT_BYTES 16U
#define ROC_TLV_OFFSET 4U
#define ROC_ACQUIRE_TLV_BYTES 24U
#define ROC_ABORT_TLV_BYTES 12U
#define ROC_TAG_ACQUIRE 0U
#define ROC_TAG_ABORT 1U
#define ROC_TAG_GRANT 0U
#define ROC_DBDC_AUTOMATIC 0xffU
#define ROC_GRANT_TLV_BYTES 20U
#define ROC_GRANT_BYTES 24U
#define ROC_GRANT_OFFSET_TOKEN 9U
#define ROC_GRANT_OFFSET_INTERVAL 20U

/*
 * The channel switch and receive path setup payload: 76 bytes.  The control
 * channel, center channel, bandwidth code, transmit streams, receive streams
 * (a count for the switch command, a mask for the receive path command),
 * switch reason, band index, second center channel, a 16-bit CAC case, the
 * band (0 for 2.4 GHz, 1 for 5 GHz), a reserved byte, a 32-bit out-of-band
 * frequency, the transmit power drop, the access point's bandwidth and
 * center channel, then 57 reserved bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_set_chan_info) and mt76_connac_mcu.h
 * (CH_SWITCH_NORMAL).
 */
#define CHANNEL_BYTES 76U
#define CHANNEL_OFFSET_CONTROL 0U
#define CHANNEL_OFFSET_CENTER 1U
#define CHANNEL_OFFSET_WIDTH 2U
#define CHANNEL_OFFSET_TX_STREAMS 3U
#define CHANNEL_OFFSET_RX_STREAMS 4U
#define CHANNEL_OFFSET_REASON 5U
#define CHANNEL_OFFSET_BAND 10U
#define CHANNEL_SWITCH_NORMAL 0U

/*
 * The channel domain payload: a 12-byte header (the country in 4 bytes, the
 * bandwidth codes of the 2.4, 5 and 6 GHz bands, a pad byte, the channel
 * counts of the three bands, a pad byte) and 8 bytes per channel (a 16-bit
 * channel number, 2 pad bytes, a 32-bit flag word), the channels of the
 * 2.4 GHz band first, then 5 GHz.  The bandwidth codes are 0 (20/40 MHz)
 * for 2.4 GHz and 3 (up to 160 MHz) for the others.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_set_channel_domain).
 */
#define DOMAIN_HEADER_BYTES 12U
#define DOMAIN_CHANNEL_BYTES 8U
#define DOMAIN_OFFSET_BANDWIDTH_2GHZ 4U
#define DOMAIN_OFFSET_BANDWIDTH_5GHZ 5U
#define DOMAIN_OFFSET_BANDWIDTH_6GHZ 6U
#define DOMAIN_OFFSET_COUNT_2GHZ 8U
#define DOMAIN_OFFSET_COUNT_5GHZ 9U
#define DOMAIN_BANDWIDTH_2GHZ 0U
#define DOMAIN_BANDWIDTH_WIDE 3U

/*
 * The CLC rule command: a 76-byte header (layout version 1, a pad byte, the
 * total length as a 16-bit word, the table index, the environment, the ACPI
 * configuration byte, the capability bits, the country, the rule type, the
 * 6 GHz power type, the MTCL configuration byte and 62 reserved bytes)
 * followed by the rule's own bytes.  The environment is "indoor" (1); the
 * capability bits are 0 so the firmware sends no capability event.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (__mt7921_mcu_set_clc, mt7921_mcu_set_clc) and Linux 7.2
 * include/net/regulatory.h (enum environment_cap).
 */
#define CLC_HEADER_BYTES 76U
#define CLC_VERSION 1U
#define CLC_ENVIRONMENT_INDOOR 1U
#define CLC_OFFSET_LENGTH 2U
#define CLC_OFFSET_INDEX 4U
#define CLC_OFFSET_ENVIRONMENT 5U
#define CLC_OFFSET_ALPHA2 8U
#define CLC_OFFSET_TYPE 10U

/*
 * The transmit power limit command of connac2: a 44-byte header (version,
 * pad, length, the channel count, the band, the "last message" mark, a pad
 * byte, the country in 4 bytes, 32 pad bytes) and per channel 162 bytes: the
 * channel number and 161 signed per-rate limits (CCK 4, OFDM 8, HT 17, VHT
 * 48, HE 84), in half dBm.  This driver sets every rate of a channel to the
 * channel's limit.  The country is "00".  The "last message" mark is set on
 * the final command of all bands, after which the firmware applies the
 * limits.  The reference driver sends at most 8 channels per command.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_rate_txpower_band,
 * mt76_connac_mcu_build_sku) and mt76_connac_mcu.h (struct
 * mt76_connac_tx_power_limit_tlv, struct mt76_connac_sku_tlv,
 * MT_SKU_POWER_LIMIT).
 */
#define POWER_HEADER_BYTES 44U
#define POWER_RATES 161U
#define POWER_CHANNEL_BYTES 162U
#define POWER_OFFSET_COUNT 4U
#define POWER_OFFSET_BAND 5U
#define POWER_OFFSET_LAST 6U
#define POWER_OFFSET_ALPHA2 8U

/*
 * The beacon loss event: the BSS index, a reason byte and 2 pad bytes.  The
 * connac3 event starts with the BSS index and 3 pad bytes, then a
 * tag-length-value.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac_beacon_loss_event) and
 * mt7925/mt7925.h (struct mt7925_uni_beacon_loss_event).
 */
#define BEACON_LOSS_BYTES 4U

/*
 * The connac3 scan request: the unified command SCAN_REQ.  The payload is a
 * 4-byte header (the scan number with the band index in bit 7, the BSS
 * index, the le16 count of tag-length-values) and five tag-length-values in
 * this order: the request (20 bytes), the SSID list (368: 4 + 4 + 10 slots
 * of 36), the BSSID (16), the channel list (136: 4 + 4 + 64 slots of 2) and
 * the miscellaneous values (12).  The reference's helper that appends a
 * tag-length-value counts it in header bytes 2..3, so the request has 5 there
 * (no probe information element is appended); the cancellation is a plain
 * structure with no count.  The cancellation is the header and one 8-byte
 * tag-length-value.  Every length counts its own 4-byte tag-length header.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.h (struct scan_hdr_tlv, struct scan_req_tlv, struct
 * scan_ssid_tlv, struct scan_bssid_tlv, struct scan_chan_info_tlv, struct
 * scan_misc_tlv, UNI_SCAN_*), mt7925/mcu.c (mt7925_mcu_hw_scan,
 * mt7925_mcu_cancel_hw_scan), mt76_connac_mcu.c
 * (mt76_connac_mcu_add_nested_tlv) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_SCAN_REQ, SCAN_FUNC_SPLIT_SCAN, struct
 * mt76_connac_mcu_scan_channel).
 */
#define COMMAND_UNI_SCAN 0x16U
#define SCAN3_HEADER_BYTES 4U
#define SCAN3_TAG_REQUEST 1U
#define SCAN3_TAG_CANCEL 2U
#define SCAN3_TAG_SSID 10U
#define SCAN3_TAG_BSSID 11U
#define SCAN3_TAG_CHANNEL 12U
#define SCAN3_TAG_MISC 14U
#define SCAN3_REQUEST_BYTES 20U
#define SCAN3_SSID_BYTES 368U
#define SCAN3_BSSID_BYTES 16U
#define SCAN3_CHANNEL_BYTES 136U
#define SCAN3_MISC_BYTES 12U
#define SCAN3_CANCEL_BYTES 8U
#define SCAN3_OFFSET_REQUEST SCAN3_HEADER_BYTES
#define SCAN3_OFFSET_SSID (SCAN3_OFFSET_REQUEST + SCAN3_REQUEST_BYTES)
#define SCAN3_OFFSET_BSSID (SCAN3_OFFSET_SSID + SCAN3_SSID_BYTES)
#define SCAN3_OFFSET_CHANNEL (SCAN3_OFFSET_BSSID + SCAN3_BSSID_BYTES)
#define SCAN3_OFFSET_MISC (SCAN3_OFFSET_CHANNEL + SCAN3_CHANNEL_BYTES)
#define SCAN3_PAYLOAD_BYTES (SCAN3_OFFSET_MISC + SCAN3_MISC_BYTES)
#define SCAN3_CANCEL_PAYLOAD_BYTES (SCAN3_HEADER_BYTES + SCAN3_CANCEL_BYTES)
#define SCAN3_TLV_COUNT 5U
#define SCAN3_BAND_SHIFT 7U
#define SCAN3_SSID_WILDCARD 0x01U
#define SCAN3_DONE_TAG_BASIC 0U

/*
 * The connac3 channel domain: the unified command SET_DOMAIN_INFO.  An
 * 8-byte header (the country in 4 bytes, the bandwidth codes of the 2.4, 5
 * and 6 GHz bands, a pad byte) is followed by one tag-length-value (tag 2,
 * length 8 + 8 per channel) {n_2g, n_5g, n_6g, pad} and the channels {le16
 * number, le16 pad, le32 flags}.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_set_channel_domain) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_SET_DOMAIN_INFO).
 */
#define COMMAND_UNI_DOMAIN 0x15U
#define DOMAIN3_HEADER_BYTES 16U
#define DOMAIN3_TAG_CHANNELS 2U
#define DOMAIN3_OFFSET_TAG 8U
#define DOMAIN3_OFFSET_COUNT_2GHZ 12U
#define DOMAIN3_OFFSET_COUNT_5GHZ 13U

/*
 * The connac3 CLC rule: the unified command SET_POWER_LIMIT with tag 3.  An
 * 84-byte header (4 reserved, tag, length, version, pad, the segment length,
 * the table index, the environment, the ACPI byte, a pad byte, the country
 * and the rule type in 2 bytes each, 64 reserved) and then the segment.  The
 * tag-length-value length is the whole header less the 4 reserved bytes plus
 * the segment.  The environment is "indoor" (1).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (__mt7925_mcu_set_clc) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_SET_POWER_LIMIT).
 */
#define COMMAND_UNI_POWER_LIMIT 0x2cU
#define CLC3_HEADER_BYTES 84U
#define CLC3_TAG 3U
#define CLC3_OFFSET_TAG 4U
#define CLC3_OFFSET_VERSION 8U
#define CLC3_OFFSET_SIZE 10U
#define CLC3_OFFSET_INDEX 12U
#define CLC3_OFFSET_ENVIRONMENT 13U
#define CLC3_OFFSET_ALPHA2 16U
#define CLC3_OFFSET_TYPE 18U

/*
 * The connac3 transmit power limit command: the unified command
 * SET_POWER_LIMIT with tag 1.  A 52-byte header (4 reserved, tag, length,
 * version, pad, 2 reserved, the channel count, the band, the "last message"
 * mark, the limit type, the country in 4 bytes, 32 pad) and per channel 450
 * bytes: the channel number and 449 signed limits in half dBm.  The length
 * counts the whole header.  A limit byte the driver does not set holds 127
 * ("no limit").  The bytes it sets, counted from the first limit byte: CCK
 * 0..3 (2.4 GHz only), OFDM 4..11, HT 44..60, VHT 10 bytes at 61 + 12i for i
 * = 0..3, HE 109..192 and EHT 193..448.  The band numbers are 1 (2.4 GHz)
 * and 2 (5 GHz).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_rate_txpower_band, mt7925_mcu_build_sku) and
 * mt7925/mcu.h (struct mt7925_tx_power_limit_tlv, struct mt7925_sku_tlv,
 * MT_CONNAC3_SKU_POWER_LIMIT) and mt76.h (struct mt76_power_limits).
 */
#define POWER3_HEADER_BYTES 52U
#define POWER3_CHANNEL_BYTES 450U
#define POWER3_LIMITS 449U
#define POWER3_TAG 1U
#define POWER3_OFFSET_TAG 4U
#define POWER3_OFFSET_COUNT 12U
#define POWER3_OFFSET_BAND 13U
#define POWER3_OFFSET_LAST 14U
#define POWER3_OFFSET_ALPHA2 16U
#define POWER3_NO_LIMIT 127U
#define POWER3_CCK_FIRST 0U
#define POWER3_CCK_COUNT 4U
#define POWER3_OFDM_FIRST 4U
#define POWER3_OFDM_COUNT 8U
#define POWER3_HT_FIRST 44U
#define POWER3_HT_COUNT 17U
#define POWER3_VHT_FIRST 61U
#define POWER3_VHT_STEP 12U
#define POWER3_VHT_COUNT 10U
#define POWER3_VHT_GROUPS 4U
#define POWER3_HE_FIRST 109U
#define POWER3_HE_COUNT 84U
#define POWER3_EHT_FIRST 193U
#define POWER3_EHT_COUNT 256U

/*
 * The connac3 ROC grant carries the DBDC band the firmware chose in the
 * byte at offset 18 of the event payload.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (struct mt7925_roc_grant_tlv) and mt7925/mcu.c
 * (mt7925_mcu_roc_iter).
 */
#define ROC_GRANT_OFFSET_BAND 18U

static int cmdscan_check_arguments(enum mt792x_gen gen, const uint8_t *out, const size_t *length, const struct mt792x_mcu_command *command);
static int cmdscan_check_room(size_t capacity, size_t needed);
static void cmdscan_describe(struct mt792x_mcu_command *command, enum mt792x_mcu_kind kind, uint16_t id, uint8_t ext_id, uint8_t query, enum mt792x_mcu_answer answer);
static void cmdscan_zero(uint8_t *bytes, size_t length);
static int cmdscan_firmware_band(uint8_t band, uint8_t *firmware_band);
static unsigned int cmdscan_count_bits(uint8_t value);
static enum mt792x_mcu_answer cmdscan_uni_answer(enum mt792x_gen gen);
static int scan3_build(const struct mt792x_scan_request *request, uint8_t firmware_band, uint8_t *out, size_t *length, struct mt792x_mcu_command *command);
static int scan3_done_parse(const uint8_t *payload, size_t length, uint8_t *seq);
static void scan3_tlv(uint8_t *out, size_t offset, uint16_t tag, uint16_t length);
static void power3_entry(const struct mt792x_power_channel *channel, uint8_t firmware_band, uint8_t *out);
static void power3_fill(uint8_t *limits, size_t first, size_t count, uint8_t value);
static void domain3_header(uint8_t *out, unsigned int count_2ghz, unsigned int count_5ghz, size_t total);

/*
 * Builds the hardware scan of one channel.
 *
 * The payload is the whole 1186-byte request with one channel; the answer
 * to it is the scan-done event, so the command itself has none.
 */
int
drv_mt792x_cmd_scan_build(
	enum mt792x_gen gen,
	const struct mt792x_scan_request *request,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint8_t firmware_band;
	unsigned int index;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (request == NULL)
		return EINVAL;

	/* Refuses a scan number above 7 bits and a channel number 0. */
	if (request->seq > SCAN_SEQUENCE_MAX)
		return EINVAL;
	if (request->channel == 0)
		return EINVAL;

	/* Turns the band into the firmware's number. */
	error = cmdscan_firmware_band(request->band, &firmware_band);
	if (error != 0)
		return error;

	/* Builds the unified request of connac3. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdscan_check_room(capacity, SCAN3_PAYLOAD_BYTES);
		if (error != 0)
			return error;
		return scan3_build(request, firmware_band, out, length, command);
	}

	/* Refuses a destination that cannot hold the request. */
	error = cmdscan_check_room(capacity, SCAN_PAYLOAD_BYTES);
	if (error != 0)
		return error;

	/* Clears the request, then writes the fixed fields of the header. */
	cmdscan_zero(out, SCAN_PAYLOAD_BYTES);
	out[SCAN_OFFSET_SEQUENCE] = request->seq;
	out[SCAN_OFFSET_BSS] = request->bss_index;
	out[SCAN_OFFSET_SSID_TYPE] = SCAN_SSID_TYPE_WILDCARD;
	out[SCAN_OFFSET_FUNCTION] = SCAN_FUNCTION_SPLIT;
	out[SCAN_OFFSET_VERSION] = SCAN_LAYOUT_VERSION;

	/* An active scan sends probe requests; a passive one does not and names its dwell. */
	if (request->active != 0) {
		out[SCAN_OFFSET_TYPE] = SCAN_TYPE_ACTIVE;
		out[SCAN_OFFSET_PROBES] = SCAN_PROBES_ACTIVE;
	} else if (MT792X_SCAN_PASSIVE_DWELL_MS != 0U) {
		mt792x_le16_store(out + SCAN_OFFSET_DWELL, MT792X_SCAN_PASSIVE_DWELL_MS);
		mt792x_le16_store(out + SCAN_OFFSET_TIMEOUT, MT792X_SCAN_PASSIVE_DWELL_MS);
		mt792x_le16_store(out + SCAN_OFFSET_MIN_DWELL, MT792X_SCAN_PASSIVE_DWELL_MS);
	}

	/* Names the one channel to scan. */
	out[SCAN_OFFSET_CHANNEL_TYPE] = SCAN_CHANNEL_TYPE_SPECIFIED;
	out[SCAN_OFFSET_CHANNEL_COUNT] = 1;
	out[SCAN_OFFSET_CHANNELS] = firmware_band;
	out[SCAN_OFFSET_CHANNELS + 1U] = request->channel;

	/* Addresses the probe requests to the broadcast BSSID. */
	for (index = 0; index < SCAN_BSSID_BYTES; index++)
		out[SCAN_OFFSET_BSSID + index] = 0xff;

	/* Names the command: no answer, the scan-done event ends the scan. */
	cmdscan_describe(command, MT792X_MCU_CE, COMMAND_CE_SCAN, 0, 0, MT792X_MCU_ANSWER_NEVER);
	*length = SCAN_PAYLOAD_BYTES;

	/* Succeeded: the scan command is built. */
	return 0;
}

/*
 * Builds the cancellation of a scan.
 *
 * The payload is the scan number, a flag for the extended channel list (0)
 * and 2 reserved bytes; the firmware does not answer.
 */
int
drv_mt792x_cmd_scan_cancel_build(
	enum mt792x_gen gen,
	uint8_t seq,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a scan number above 7 bits. */
	if (seq > SCAN_SEQUENCE_MAX)
		return EINVAL;

	/* Builds the unified cancellation of connac3. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdscan_check_room(capacity, SCAN3_CANCEL_PAYLOAD_BYTES);
		if (error != 0)
			return error;
		cmdscan_zero(out, SCAN3_CANCEL_PAYLOAD_BYTES);
		out[0] = seq;
		scan3_tlv(out, SCAN3_HEADER_BYTES, SCAN3_TAG_CANCEL, SCAN3_CANCEL_BYTES);
		cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_SCAN, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
		*length = SCAN3_CANCEL_PAYLOAD_BYTES;
		return 0;
	}

	/* Refuses a destination that cannot hold the payload. */
	error = cmdscan_check_room(capacity, SCAN_CANCEL_BYTES);
	if (error != 0)
		return error;

	/* Writes the scan number and the zero fields. */
	cmdscan_zero(out, SCAN_CANCEL_BYTES);
	out[0] = seq;

	/* Names the command: no answer. */
	cmdscan_describe(command, MT792X_MCU_CE, COMMAND_CE_SCAN_CANCEL, 0, 0, MT792X_MCU_ANSWER_NEVER);
	*length = SCAN_CANCEL_BYTES;

	/* Succeeded: the cancellation is built. */
	return 0;
}

/*
 * Reads the scan number from a scan-done event.
 *
 * The first payload byte is the number the scan was started with; the
 * firmware repeats the band index in its top bit, which is dropped.
 */
int
drv_mt792x_cmd_scan_done_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	uint8_t *seq)
{
	/* Refuses a missing argument, an unknown generation or an empty payload. */
	if (payload == NULL || seq == NULL)
		return EINVAL;
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;
	if (length < 1U)
		return EINVAL;

	/* Looks for the basic tag-length-value of a connac3 event. */
	if (gen == MT792X_GEN_CONNAC3)
		return scan3_done_parse(payload, length, seq);

	/* Reports the 7-bit scan number. */
	*seq = (uint8_t)(payload[0] & SCAN_SEQUENCE_MAX);

	/* Succeeded: *seq is the finished scan's number. */
	return 0;
}

/*
 * Builds the remain-on-channel request that holds the join channel.
 *
 * It is a unified command with one acquire tag-length-value for a 20 MHz
 * channel of the "join" kind.  The firmware answers with the unified
 * result and later sends the grant as an event.
 */
int
drv_mt792x_cmd_roc_build(
	enum mt792x_gen gen,
	const struct mt792x_roc_request *request,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint8_t firmware_band;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (request == NULL)
		return EINVAL;

	/* Refuses a channel number 0 and a band that is not one of the two. */
	if (request->channel == 0)
		return EINVAL;
	error = cmdscan_firmware_band(request->band, &firmware_band);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the request. */
	error = cmdscan_check_room(capacity, ROC_ACQUIRE_BYTES);
	if (error != 0)
		return error;

	/* Clears the request, then writes the tag and its length. */
	cmdscan_zero(out, ROC_ACQUIRE_BYTES);
	mt792x_le16_store(out + ROC_TLV_OFFSET, ROC_TAG_ACQUIRE);
	mt792x_le16_store(out + ROC_TLV_OFFSET + 2U, ROC_ACQUIRE_TLV_BYTES);

	/* Names the BSS, the token and the channel: control and center agree. */
	out[ROC_TLV_OFFSET + 4U] = request->bss_index;
	out[ROC_TLV_OFFSET + 5U] = request->token;
	out[ROC_TLV_OFFSET + 6U] = request->channel;
	out[ROC_TLV_OFFSET + 8U] = firmware_band;
	out[ROC_TLV_OFFSET + 10U] = request->channel;
	out[ROC_TLV_OFFSET + 13U] = request->channel;

	/* Writes the interval and lets the firmware pick the DBDC band. */
	mt792x_le32_store(out + ROC_TLV_OFFSET + 16U, request->duration_ms);
	out[ROC_TLV_OFFSET + 20U] = ROC_DBDC_AUTOMATIC;

	/* Names the command: the unified result answers it (connac3: the sequence alone). */
	cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_ROC, 0, 0, cmdscan_uni_answer(gen));
	*length = ROC_ACQUIRE_BYTES;

	/* Succeeded: the acquire request is built. */
	return 0;
}

/*
 * Builds the abort of a remain-on-channel request.
 *
 * It is a unified command with one abort tag-length-value for the token.
 */
int
drv_mt792x_cmd_roc_abort_build(
	enum mt792x_gen gen,
	uint8_t bss_index,
	uint8_t token,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the request. */
	error = cmdscan_check_room(capacity, ROC_ABORT_BYTES);
	if (error != 0)
		return error;

	/* Clears the request, then writes the tag, its length and the token. */
	cmdscan_zero(out, ROC_ABORT_BYTES);
	mt792x_le16_store(out + ROC_TLV_OFFSET, ROC_TAG_ABORT);
	mt792x_le16_store(out + ROC_TLV_OFFSET + 2U, ROC_ABORT_TLV_BYTES);
	out[ROC_TLV_OFFSET + 4U] = bss_index;
	out[ROC_TLV_OFFSET + 5U] = token;
	out[ROC_TLV_OFFSET + 6U] = ROC_DBDC_AUTOMATIC;

	/* Names the command: the unified result answers it (connac3: the sequence alone). */
	cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_ROC, 0, 0, cmdscan_uni_answer(gen));
	*length = ROC_ABORT_BYTES;

	/* Succeeded: the abort request is built. */
	return 0;
}

/*
 * Reads a remain-on-channel grant event.
 *
 * The payload is 4 reserved bytes and a grant tag-length-value; the token
 * and the granted interval are read from it.
 */
int
drv_mt792x_cmd_roc_grant_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	uint8_t *token,
	uint32_t *duration_ms)
{
	uint16_t tag;
	uint16_t tlv_length;

	/* Refuses a missing argument or an unknown generation. */
	if (payload == NULL || token == NULL || duration_ms == NULL)
		return EINVAL;
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Refuses a payload too short for the grant tag-length-value. */
	if (length < ROC_GRANT_BYTES)
		return EINVAL;

	/* Refuses a tag-length-value that is not a grant. */
	tag = mt792x_le16_load(payload + ROC_TLV_OFFSET);
	tlv_length = mt792x_le16_load(payload + ROC_TLV_OFFSET + 2U);
	if (tag != ROC_TAG_GRANT)
		return EINVAL;
	if (tlv_length < ROC_GRANT_TLV_BYTES)
		return EINVAL;

	/* Reports the token and the granted interval. */
	*token = payload[ROC_GRANT_OFFSET_TOKEN];
	*duration_ms = mt792x_le32_load(payload + ROC_GRANT_OFFSET_INTERVAL);

	/* Succeeded: the grant is read. */
	return 0;
}

/*
 * Builds the channel switch or the receive path setup.
 *
 * Both carry the same 76-byte payload.  The switch gives the number of
 * receive streams and its reason as the caller names it; the receive path
 * setup gives the mask of receive streams and always the normal reason.
 */
int
drv_mt792x_cmd_channel_build(
	enum mt792x_gen gen,
	const struct mt792x_channel_info *info,
	int rx_path,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint8_t extended_id;
	uint8_t receive_streams;
	uint8_t reason;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (info == NULL)
		return EINVAL;

	/* Refuses a generation whose command is not built. */
	if (gen != MT792X_GEN_CONNAC2)
		return ENOTSUP;

	/* Refuses a channel number 0 and a band that is not one of the two. */
	if (info->primary == 0)
		return EINVAL;
	if (info->band != 0 && info->band != 1)
		return EINVAL;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdscan_check_room(capacity, CHANNEL_BYTES);
	if (error != 0)
		return error;

	/* Chooses the command, the receive stream field and the reason. */
	extended_id = EXTENDED_CHANNEL_SWITCH;
	receive_streams = (uint8_t)cmdscan_count_bits(info->rx_stream_mask);
	reason = info->switch_reason;
	if (rx_path != 0) {
		extended_id = EXTENDED_SET_RX_PATH;
		receive_streams = info->rx_stream_mask;
		reason = CHANNEL_SWITCH_NORMAL;
	}

	/* Clears the payload, then writes the channel fields. */
	cmdscan_zero(out, CHANNEL_BYTES);
	out[CHANNEL_OFFSET_CONTROL] = info->primary;
	out[CHANNEL_OFFSET_CENTER] = info->center;
	out[CHANNEL_OFFSET_WIDTH] = info->width_code;
	out[CHANNEL_OFFSET_TX_STREAMS] = info->tx_streams;
	out[CHANNEL_OFFSET_RX_STREAMS] = receive_streams;
	out[CHANNEL_OFFSET_REASON] = reason;
	out[CHANNEL_OFFSET_BAND] = info->band;

	/* Names the command: the answer is read as a payload. */
	cmdscan_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, extended_id, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = CHANNEL_BYTES;

	/* Succeeded: the channel command is built. */
	return 0;
}

/*
 * Builds the channel domain.
 *
 * The header gives the country and the number of channels of each band; the
 * channels follow, 2.4 GHz first and 5 GHz after it whatever order they
 * were given in.  The firmware does not answer.
 */
int
drv_mt792x_cmd_domain_build(
	enum mt792x_gen gen,
	const struct mt792x_domain *domain,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	unsigned int index;
	unsigned int band;
	unsigned int count_2ghz;
	unsigned int count_5ghz;
	size_t header;
	size_t position;
	size_t total;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (domain == NULL)
		return EINVAL;

	/* Refuses more channels than the domain holds. */
	if (domain->count > MT792X_DOMAIN_CHANNEL_MAX)
		return EINVAL;

	/* Counts the channels of each band and refuses a bad channel. */
	count_2ghz = 0;
	count_5ghz = 0;
	for (index = 0; index < domain->count; index++) {
		if (domain->channels[index].channel == 0)
			return EINVAL;
		if (domain->channels[index].band == 0) {
			count_2ghz++;
		} else if (domain->channels[index].band == 1) {
			count_5ghz++;
		} else {
			return EINVAL;
		}
	}

	/* Refuses a destination that cannot hold the payload. */
	header = DOMAIN_HEADER_BYTES;
	if (gen == MT792X_GEN_CONNAC3)
		header = DOMAIN3_HEADER_BYTES;
	total = header + (size_t)domain->count * DOMAIN_CHANNEL_BYTES;
	error = cmdscan_check_room(capacity, total);
	if (error != 0)
		return error;

	/* Clears the payload, then writes the header of the generation. */
	cmdscan_zero(out, total);
	out[0] = (uint8_t)domain->alpha2[0];
	out[1] = (uint8_t)domain->alpha2[1];
	out[DOMAIN_OFFSET_BANDWIDTH_2GHZ] = DOMAIN_BANDWIDTH_2GHZ;
	out[DOMAIN_OFFSET_BANDWIDTH_5GHZ] = DOMAIN_BANDWIDTH_WIDE;
	out[DOMAIN_OFFSET_BANDWIDTH_6GHZ] = DOMAIN_BANDWIDTH_WIDE;
	if (gen == MT792X_GEN_CONNAC3) {
		domain3_header(out, count_2ghz, count_5ghz, total);
	} else {
		out[DOMAIN_OFFSET_COUNT_2GHZ] = (uint8_t)count_2ghz;
		out[DOMAIN_OFFSET_COUNT_5GHZ] = (uint8_t)count_5ghz;
	}

	/* Writes the channels band by band, 2.4 GHz first. */
	position = header;
	for (band = 0; band < 2U; band++) {
		for (index = 0; index < domain->count; index++) {
			if (domain->channels[index].band != band)
				continue;

			mt792x_le16_store(out + position, domain->channels[index].channel);
			mt792x_le32_store(out + position + 4U, domain->channels[index].flags);
			position += DOMAIN_CHANNEL_BYTES;
		}
	}

	/* Names the command: connac2 has no answer, connac3 answers by sequence. */
	if (gen == MT792X_GEN_CONNAC3)
		cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_DOMAIN, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	else
		cmdscan_describe(command, MT792X_MCU_CE, COMMAND_CE_DOMAIN, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = total;

	/* Succeeded: the domain command is built. */
	return 0;
}

/*
 * Builds the command of one CLC rule.
 *
 * The header names the table and the rule's country and type, then the
 * rule's own bytes follow unchanged.  The firmware does not answer.
 */
int
drv_mt792x_cmd_clc_build(
	enum mt792x_gen gen,
	uint8_t table_index,
	const char alpha2[2],
	const uint8_t type[2],
	const uint8_t *rule,
	size_t rule_length,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	size_t index;
	size_t total;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (alpha2 == NULL || type == NULL)
		return EINVAL;
	if (rule == NULL && rule_length != 0)
		return EINVAL;

	/* Refuses a generation whose command is not built. */
	if (gen != MT792X_GEN_CONNAC2)
		return ENOTSUP;

	/* Refuses a rule that would make the command longer than one command holds. */
	if (rule_length > MT792X_MCU_PAYLOAD_MAX - CLC_HEADER_BYTES)
		return EINVAL;

	/* Refuses a destination that cannot hold the command. */
	total = CLC_HEADER_BYTES + rule_length;
	error = cmdscan_check_room(capacity, total);
	if (error != 0)
		return error;

	/* Clears the header, then writes the version, the length and the table. */
	cmdscan_zero(out, CLC_HEADER_BYTES);
	out[0] = CLC_VERSION;
	mt792x_le16_store(out + CLC_OFFSET_LENGTH, (uint16_t)total);
	out[CLC_OFFSET_INDEX] = table_index;
	out[CLC_OFFSET_ENVIRONMENT] = CLC_ENVIRONMENT_INDOOR;

	/* Writes the rule's country and type. */
	out[CLC_OFFSET_ALPHA2] = (uint8_t)alpha2[0];
	out[CLC_OFFSET_ALPHA2 + 1U] = (uint8_t)alpha2[1];
	out[CLC_OFFSET_TYPE] = type[0];
	out[CLC_OFFSET_TYPE + 1U] = type[1];

	/* Copies the rule's bytes after the header. */
	for (index = 0; index < rule_length; index++)
		out[CLC_HEADER_BYTES + index] = rule[index];

	/* Names the command: no answer. */
	cmdscan_describe(command, MT792X_MCU_CE, COMMAND_CE_CLC, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = total;

	/* Succeeded: the rule command is built. */
	return 0;
}

/*
 * Builds the transmit power limits of one band.
 *
 * Every rate of a channel is given the channel's limit.  The firmware does
 * not answer.
 */
int
drv_mt792x_cmd_tx_power_build(
	enum mt792x_gen gen,
	const struct mt792x_power_limits *limits,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint8_t firmware_band;
	unsigned int index;
	unsigned int rate;
	size_t position;
	size_t total;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (limits == NULL)
		return EINVAL;

	/* Refuses an empty list and one longer than a power command holds. */
	if (limits->count == 0)
		return EINVAL;
	if (gen == MT792X_GEN_CONNAC3 && limits->count > MT792X_POWER_CHANNEL_MAX_CONNAC3)
		return EINVAL;
	if (limits->count > MT792X_POWER_CHANNEL_MAX)
		return EINVAL;
	if (gen == MT792X_GEN_CONNAC3)
		total = POWER3_HEADER_BYTES + (size_t)limits->count * POWER3_CHANNEL_BYTES;
	else
		total = POWER_HEADER_BYTES + (size_t)limits->count * POWER_CHANNEL_BYTES;
	if (total > MT792X_MCU_PAYLOAD_MAX)
		return EINVAL;

	/* Turns the band into the firmware's number. */
	error = cmdscan_firmware_band(limits->band, &firmware_band);
	if (error != 0)
		return error;

	/* Builds the unified command of connac3. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdscan_check_room(capacity, total);
		if (error != 0)
			return error;
		cmdscan_zero(out, total);
		scan3_tlv(out, POWER3_OFFSET_TAG, POWER3_TAG, (uint16_t)total);
		out[POWER3_OFFSET_COUNT] = limits->count;
		out[POWER3_OFFSET_BAND] = firmware_band;
		if (limits->last != 0)
			out[POWER3_OFFSET_LAST] = 1;
		out[POWER3_OFFSET_ALPHA2] = (uint8_t)'0';
		out[POWER3_OFFSET_ALPHA2 + 1U] = (uint8_t)'0';
		position = POWER3_HEADER_BYTES;
		for (index = 0; index < limits->count; index++) {
			power3_entry(&limits->channels[index], firmware_band, out + position);
			position += POWER3_CHANNEL_BYTES;
		}
		cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_POWER_LIMIT, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
		*length = total;
		return 0;
	}

	/* Refuses a destination that cannot hold the command. */
	error = cmdscan_check_room(capacity, total);
	if (error != 0)
		return error;

	/* Clears the command, then writes the header. */
	cmdscan_zero(out, total);
	out[POWER_OFFSET_COUNT] = limits->count;
	out[POWER_OFFSET_BAND] = firmware_band;
	if (limits->last != 0)
		out[POWER_OFFSET_LAST] = 1;
	out[POWER_OFFSET_ALPHA2] = (uint8_t)'0';
	out[POWER_OFFSET_ALPHA2 + 1U] = (uint8_t)'0';

	/* Writes each channel: its number, then its limit for every rate. */
	position = POWER_HEADER_BYTES;
	for (index = 0; index < limits->count; index++) {
		out[position] = limits->channels[index].channel;
		for (rate = 0; rate < POWER_RATES; rate++)
			out[position + 1U + rate] = (uint8_t)limits->channels[index].limit_half_dbm;
		position += POWER_CHANNEL_BYTES;
	}

	/* Names the command: no answer. */
	cmdscan_describe(command, MT792X_MCU_CE, COMMAND_CE_TX_POWER, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = total;

	/* Succeeded: the power command is built. */
	return 0;
}

/*
 * Tests whether an event is the loss of the beacons of one BSS.
 *
 * The beacon loss event is a legacy event (connac3: a unified one) whose
 * payload starts with the index of the BSS it is about.
 */
int
drv_mt792x_cmd_beacon_loss_match(
	enum mt792x_gen gen,
	const struct mt792x_mcu_event *event,
	uint8_t bss_index)
{
	/* A missing event, an unknown generation or an empty payload is no match. */
	if (event == NULL)
		return 0;
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return 0;
	if (event->payload == NULL)
		return 0;
	if (event->payload_length < BEACON_LOSS_BYTES)
		return 0;

	/* Another event is no match: connac3's is unified, connac2's legacy. */
	if (gen == MT792X_GEN_CONNAC3) {
		if (event->kind != MT792X_MCU_EVENT_UNI_UNSOLICITED)
			return 0;
		if (event->eid != MT792X_EVENT_BEACON_LOST_UNI)
			return 0;
	} else if (event->eid != MT792X_EVENT_BEACON_LOST) {
		return 0;
	}

	/* Another BSS's beacon loss is no match. */
	if (event->payload[0] != bss_index)
		return 0;

	/* Succeeded: the event is this BSS's beacon loss. */
	return 1;
}

/* Refuses a missing pointer and a generation value that names no generation. */
static int
cmdscan_check_arguments(
	enum mt792x_gen gen,
	const uint8_t *out,
	const size_t *length,
	const struct mt792x_mcu_command *command)
{
	/* A builder needs its destination, its length and its identity. */
	if (out == NULL || length == NULL || command == NULL)
		return EINVAL;

	/* Only the two generations of the family exist. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Succeeded: the arguments are usable. */
	return 0;
}

/* Refuses a destination that is smaller than the payload. */
static int
cmdscan_check_room(
	size_t capacity,
	size_t needed)
{
	/* A payload that does not fit is not written at all. */
	if (capacity < needed)
		return ENOBUFS;

	/* Succeeded: the payload fits. */
	return 0;
}

/* Fills every field of a command identity (the option is the generation's default). */
static void
cmdscan_describe(
	struct mt792x_mcu_command *command,
	enum mt792x_mcu_kind kind,
	uint16_t id,
	uint8_t ext_id,
	uint8_t query,
	enum mt792x_mcu_answer answer)
{
	/* Names the command. */
	command->kind = kind;
	command->id = id;
	command->ext_id = ext_id;
	command->query = query;
	command->option = 0;

	/* Clears the padding so a copy compares equal byte for byte. */
	command->reserved[0] = 0;
	command->reserved[1] = 0;
	command->reserved[2] = 0;

	/* Says how the answer is read. */
	command->answer = answer;
}

/* Clears a byte range. */
static void
cmdscan_zero(
	uint8_t *bytes,
	size_t length)
{
	size_t index;

	/* Clears every byte. */
	for (index = 0; index < length; index++)
		bytes[index] = 0;
}

/* Turns a WLAN band number into the firmware's, or refuses it. */
static int
cmdscan_firmware_band(
	uint8_t band,
	uint8_t *firmware_band)
{
	/* The 2.4 GHz band is 0 here and 1 in the firmware. */
	if (band == 0) {
		*firmware_band = FIRMWARE_BAND_2GHZ;
		return 0;
	}

	/* The 5 GHz band is 1 here and 2 in the firmware. */
	if (band == 1) {
		*firmware_band = FIRMWARE_BAND_5GHZ;
		return 0;
	}

	/* The driver has no other band. */
	return EINVAL;
}

/* Counts the bits set in a byte. */
static unsigned int
cmdscan_count_bits(
	uint8_t value)
{
	unsigned int count;
	unsigned int bit;

	/* Adds one for each set bit. */
	count = 0;
	for (bit = 0; bit < 8U; bit++) {
		if ((value & (1U << bit)) != 0)
			count++;
	}

	/* Reports the number of set bits. */
	return count;
}

/*
 * Reads the DBDC band of a ROC grant.
 *
 * The grant is checked as drv_mt792x_cmd_roc_grant_parse() checks it; the
 * band is the byte at offset 18 of the payload.
 */
int
drv_mt792x_cmd_roc_grant_band_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	uint8_t *band_index)
{
	int error;
	uint8_t token;
	uint32_t duration_ms;

	/* Refuses a missing destination; the grant itself is checked below. */
	if (band_index == NULL)
		return EINVAL;

	/* Refuses a payload that is not a grant. */
	error = drv_mt792x_cmd_roc_grant_parse(gen, payload, length, &token, &duration_ms);
	if (error != 0)
		return error;

	/* Reports the band the firmware chose. */
	*band_index = payload[ROC_GRANT_OFFSET_BAND];

	/* Succeeded: the band is read. */
	return 0;
}

/*
 * Builds one connac3 CLC rule.
 *
 * The header names the table, the version and the rule's country and type;
 * the segment's bytes follow unchanged.  The firmware answers by sequence.
 */
int
drv_mt792x_cmd_clc3_build(
	enum mt792x_gen gen,
	uint8_t table_index,
	uint8_t version,
	const char alpha2[2],
	const uint8_t type[2],
	const uint8_t *segment,
	size_t segment_length,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	size_t index;
	size_t total;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdscan_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (alpha2 == NULL || type == NULL)
		return EINVAL;
	if (segment == NULL && segment_length != 0)
		return EINVAL;

	/* Refuses a generation that has no such rule. */
	if (gen != MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Refuses a segment that would make the command longer than one command holds. */
	if (segment_length > MT792X_MCU_PAYLOAD_MAX - CLC3_HEADER_BYTES)
		return EINVAL;

	/* Refuses a destination that cannot hold the command. */
	total = CLC3_HEADER_BYTES + segment_length;
	error = cmdscan_check_room(capacity, total);
	if (error != 0)
		return error;

	/* Clears the header, then writes the tag, its length and the table. */
	cmdscan_zero(out, CLC3_HEADER_BYTES);
	scan3_tlv(out, CLC3_OFFSET_TAG, CLC3_TAG, (uint16_t)(total - CLC3_OFFSET_TAG));
	out[CLC3_OFFSET_VERSION] = version;
	mt792x_le16_store(out + CLC3_OFFSET_SIZE, (uint16_t)segment_length);
	out[CLC3_OFFSET_INDEX] = table_index;
	out[CLC3_OFFSET_ENVIRONMENT] = CLC_ENVIRONMENT_INDOOR;

	/* Writes the rule's country and type. */
	out[CLC3_OFFSET_ALPHA2] = (uint8_t)alpha2[0];
	out[CLC3_OFFSET_ALPHA2 + 1U] = (uint8_t)alpha2[1];
	out[CLC3_OFFSET_TYPE] = type[0];
	out[CLC3_OFFSET_TYPE + 1U] = type[1];

	/* Copies the segment's bytes after the header. */
	for (index = 0; index < segment_length; index++)
		out[CLC3_HEADER_BYTES + index] = segment[index];

	/* Names the command: the sequence alone matches the answer. */
	cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_POWER_LIMIT, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = total;

	/* Succeeded: the rule command is built. */
	return 0;
}

/*
 * The answer kind of a unified command: connac3's firmware answers only a
 * few unified commands with the command number and a status (the BSS, the
 * station and the device information, and two others this module does not
 * build), so everything else is matched by its sequence number alone.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_parse_response).
 */
static enum mt792x_mcu_answer
cmdscan_uni_answer(
	enum mt792x_gen gen)
{
	/* Connac3 matches by sequence. */
	if (gen == MT792X_GEN_CONNAC3)
		return MT792X_MCU_ANSWER_PAYLOAD;

	/* Connac2 reads the unified result. */
	return MT792X_MCU_ANSWER_UNI_STATUS;
}

/* Writes the tag and the length of a tag-length-value at offset. */
static void
scan3_tlv(
	uint8_t *out,
	size_t offset,
	uint16_t tag,
	uint16_t length)
{
	/* Both are little-endian 16-bit fields. */
	mt792x_le16_store(out + offset, tag);
	mt792x_le16_store(out + offset + 2U, length);
}

/* Builds the connac3 scan request; the destination is known to hold it. */
static int
scan3_build(
	const struct mt792x_scan_request *request,
	uint8_t firmware_band,
	uint8_t *out,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	unsigned int index;

	/* Clears the payload, then writes the header: the number and the band index. */
	cmdscan_zero(out, SCAN3_PAYLOAD_BYTES);
	out[0] = (uint8_t)(request->seq | ((request->band_index & 1U) << SCAN3_BAND_SHIFT));
	out[1] = request->bss_index;
	mt792x_le16_store(out + 2, SCAN3_TLV_COUNT);

	/* The request: an active scan sends two probes, a passive one none; split scan. */
	scan3_tlv(out, SCAN3_OFFSET_REQUEST, SCAN3_TAG_REQUEST, SCAN3_REQUEST_BYTES);
	if (request->active != 0) {
		out[SCAN3_OFFSET_REQUEST + 4U] = SCAN_TYPE_ACTIVE;
		out[SCAN3_OFFSET_REQUEST + 5U] = SCAN_PROBES_ACTIVE;
	}
	out[SCAN3_OFFSET_REQUEST + 6U] = SCAN_FUNCTION_SPLIT;

	/* The SSID list: the wildcard and no entries. */
	scan3_tlv(out, SCAN3_OFFSET_SSID, SCAN3_TAG_SSID, SCAN3_SSID_BYTES);
	out[SCAN3_OFFSET_SSID + 4U] = SCAN3_SSID_WILDCARD;

	/* The BSSID: broadcast. */
	scan3_tlv(out, SCAN3_OFFSET_BSSID, SCAN3_TAG_BSSID, SCAN3_BSSID_BYTES);
	for (index = 0; index < SCAN_BSSID_BYTES; index++)
		out[SCAN3_OFFSET_BSSID + 4U + index] = 0xff;

	/* The channel list: one specified channel. */
	scan3_tlv(out, SCAN3_OFFSET_CHANNEL, SCAN3_TAG_CHANNEL, SCAN3_CHANNEL_BYTES);
	out[SCAN3_OFFSET_CHANNEL + 4U] = SCAN_CHANNEL_TYPE_SPECIFIED;
	out[SCAN3_OFFSET_CHANNEL + 5U] = 1;
	out[SCAN3_OFFSET_CHANNEL + 8U] = firmware_band;
	out[SCAN3_OFFSET_CHANNEL + 9U] = request->channel;

	/* The miscellaneous values: no random address. */
	scan3_tlv(out, SCAN3_OFFSET_MISC, SCAN3_TAG_MISC, SCAN3_MISC_BYTES);

	/* Names the command: the sequence alone matches the answer; the scan-done event ends the scan. */
	cmdscan_describe(command, MT792X_MCU_UNI, COMMAND_UNI_SCAN, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = SCAN3_PAYLOAD_BYTES;

	/* Succeeded: the request is built. */
	return 0;
}

/*
 * Reads a connac3 scan-done event: 4 bytes, then tag-length-values.  Only an
 * event with the basic one completes the scan.
 */
static int
scan3_done_parse(
	const uint8_t *payload,
	size_t length,
	uint8_t *seq)
{
	size_t position;
	uint16_t tag;
	uint16_t tlv_length;

	/* Refuses a payload shorter than the 4 fixed bytes. */
	if (length < SCAN3_HEADER_BYTES)
		return EINVAL;

	/* Walks the tag-length-values; a bad length ends the walk. */
	position = SCAN3_HEADER_BYTES;
	while (length - position >= 4U) {
		tag = mt792x_le16_load(payload + position);
		tlv_length = mt792x_le16_load(payload + position + 2U);
		if (tlv_length < 4U || tlv_length > length - position)
			break;

		/* The basic one names the scan that finished. */
		if (tag == SCAN3_DONE_TAG_BASIC) {
			*seq = (uint8_t)(payload[0] & SCAN_SEQUENCE_MAX);
			return 0;
		}
		position += tlv_length;
	}

	/* No basic tag-length-value: the scan has not finished. */
	return ENOENT;
}

/* Writes the 8-byte header and the channel tag-length-value header of a connac3 domain. */
static void
domain3_header(
	uint8_t *out,
	unsigned int count_2ghz,
	unsigned int count_5ghz,
	size_t total)
{
	/* The caller wrote the country and the bandwidths; this writes the channel tag-length-value. */
	scan3_tlv(out, DOMAIN3_OFFSET_TAG, DOMAIN3_TAG_CHANNELS, (uint16_t)(total - DOMAIN3_OFFSET_TAG));
	out[DOMAIN3_OFFSET_COUNT_2GHZ] = (uint8_t)count_2ghz;
	out[DOMAIN3_OFFSET_COUNT_5GHZ] = (uint8_t)count_5ghz;
}

/* Sets count limit bytes from first. */
static void
power3_fill(
	uint8_t *limits,
	size_t first,
	size_t count,
	uint8_t value)
{
	size_t index;

	/* Writes the value. */
	for (index = 0; index < count; index++)
		limits[first + index] = value;
}

/* Writes one channel's 450 bytes of a connac3 power command. */
static void
power3_entry(
	const struct mt792x_power_channel *channel,
	uint8_t firmware_band,
	uint8_t *out)
{
	uint8_t value;
	unsigned int group;
	uint8_t *limits;

	/* The channel number, then 127 ("no limit") in every limit byte. */
	out[0] = channel->channel;
	limits = out + 1;
	value = (uint8_t)channel->limit_half_dbm;
	power3_fill(limits, 0, POWER3_LIMITS, POWER3_NO_LIMIT);

	/* CCK exists on 2.4 GHz only; OFDM, HT, VHT, HE and EHT follow the channel's limit. */
	if (firmware_band == FIRMWARE_BAND_2GHZ)
		power3_fill(limits, POWER3_CCK_FIRST, POWER3_CCK_COUNT, value);
	power3_fill(limits, POWER3_OFDM_FIRST, POWER3_OFDM_COUNT, value);
	power3_fill(limits, POWER3_HT_FIRST, POWER3_HT_COUNT, value);
	for (group = 0; group < POWER3_VHT_GROUPS; group++)
		power3_fill(limits, POWER3_VHT_FIRST + group * POWER3_VHT_STEP, POWER3_VHT_COUNT, value);
	power3_fill(limits, POWER3_HE_FIRST, POWER3_HE_COUNT, value);
	power3_fill(limits, POWER3_EHT_FIRST, POWER3_EHT_COUNT, value);
}
