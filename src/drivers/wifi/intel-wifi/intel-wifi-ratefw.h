/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware rate control (the AX211 image).
 *
 * The newer images choose the transmit rate themselves.  The driver tells
 * the firmware, once per association and again when the link is
 * authorized, which rates the link may use; the firmware answers with a
 * notification whenever it changes the rate.  This module builds the
 * configuration from the link's capabilities, encodes the command, and
 * decodes the notification and the newer rate word it carries.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RATEFW_H
#define KERN_DRIVERS_INTEL_WIFI_RATEFW_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/net/wlan-link.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"
#include "intel-wifi-rate.h"

/*
 * The configuration command (group 5, opcode 0x0f, layout 4, 28 bytes) and
 * the notification (group 5, opcode 0xf7, layout 3, 20 bytes).  The
 * notification's rate word is of the newer rate format, version 2.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (DATA_PATH_GROUP), fw/api/datapath.h (TLC_MNG_CONFIG_CMD,
 * TLC_MNG_UPDATE_NOTIF) and fw/api/rs.h (struct iwl_tlc_config_cmd_v4,
 * struct iwl_tlc_update_notif).
 */
#define INTEL_WIFI_RATEFW_GROUP 0x05U
#define INTEL_WIFI_RATEFW_CONFIG_OPCODE 0x0fU
#define INTEL_WIFI_RATEFW_CONFIG_LAYOUT 4U
#define INTEL_WIFI_RATEFW_CONFIG_SIZE 28U
#define INTEL_WIFI_RATEFW_NOTICE_OPCODE 0xf7U
#define INTEL_WIFI_RATEFW_NOTICE_LAYOUT 3U
#define INTEL_WIFI_RATEFW_NOTICE_SIZE 20U

/*
 * The rate configuration and notice of the core 107 images.
 *
 * The configuration version 6 is 44 bytes: a station mask (1 << station)
 * instead of the station id, the PHY id, and the rate masks as little-endian
 * 32-bit words.  The notice version 4 has the layout of version 3 with the
 * rate word in format 3; the notice decoder converts the rate when the
 * message's version is 4 and decodes any other version as today.
 *
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/rs.h
 * (struct iwl_tlc_config_cmd and struct iwl_tlc_update_notif).
 */
#define INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT 6U
#define INTEL_WIFI_RATEFW_CONFIG_V6_SIZE 44U
#define INTEL_WIFI_RATEFW_NOTICE_V4_LAYOUT 4U
#define INTEL_WIFI_RATEFW_RATE_FORMAT 2U

/*
 * The values of the configuration's fields.
 *
 * The widths and modes are codes of the command; the flags allow STBC,
 * LDPC, STBC at HE 160 MHz and dual carrier modulation at one or two
 * streams.  The MCS sets are given per stream (two) and per width group:
 * channels up to 80 MHz, 160 MHz and 320 MHz.  The notification's flags
 * say whether the rate or the A-MSDU size changed.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (enum iwl_tlc_mng_cfg_cw, enum iwl_tlc_mng_cfg_mode, enum
 * iwl_tlc_mng_cfg_flags, enum iwl_tlc_mng_cfg_chains, enum
 * iwl_tlc_mng_ht_rates, IWL_TLC_NSS_MAX, IWL_TLC_MCS_PER_BW_NUM_V4, enum
 * iwl_tlc_update_flags).
 */
#define INTEL_WIFI_RATEFW_WIDTH_20 0U
#define INTEL_WIFI_RATEFW_WIDTH_40 1U
#define INTEL_WIFI_RATEFW_WIDTH_80 2U
#define INTEL_WIFI_RATEFW_WIDTH_160 3U
#define INTEL_WIFI_RATEFW_MODE_LEGACY 0U
#define INTEL_WIFI_RATEFW_MODE_HT 1U
#define INTEL_WIFI_RATEFW_MODE_VHT 2U
#define INTEL_WIFI_RATEFW_MODE_HE 3U
#define INTEL_WIFI_RATEFW_FLAG_STBC 0x0001U
#define INTEL_WIFI_RATEFW_FLAG_LDPC 0x0002U
#define INTEL_WIFI_RATEFW_FLAG_HE_STBC_160 0x0004U
#define INTEL_WIFI_RATEFW_FLAG_HE_DCM_1 0x0008U
#define INTEL_WIFI_RATEFW_FLAG_HE_DCM_2 0x0010U
#define INTEL_WIFI_RATEFW_CHAIN_A 0x01U
#define INTEL_WIFI_RATEFW_CHAIN_B 0x02U
#define INTEL_WIFI_RATEFW_STREAMS 2U
#define INTEL_WIFI_RATEFW_WIDTH_GROUPS 3U
#define INTEL_WIFI_RATEFW_NOTICE_RATE_CHANGED 0x00000001U
#define INTEL_WIFI_RATEFW_NOTICE_AMSDU_CHANGED 0x00000002U

/* The results of the firmware rate control module. */
enum intel_wifi_ratefw_result {
	INTEL_WIFI_RATEFW_OK = 0,
	INTEL_WIFI_RATEFW_INVALID = 1,
	INTEL_WIFI_RATEFW_UNSUPPORTED = 2,
	INTEL_WIFI_RATEFW_TRUNCATED = 3,
	INTEL_WIFI_RATEFW_MALFORMED = 4
};

/*
 * The rates the firmware may choose from for one station.
 *
 * max_width and mode are the codes above; chains the transmit chains;
 * short_gi_widths has bit n set when short guard interval is allowed at
 * width code n.  legacy_rates holds the allowed legacy rates in the legacy
 * bit order of intel-wifi-rate.h.  mcs_rates[stream][group] is, for HT, the
 * bitmap of MCS 0-7 of that stream, and for VHT and HE every bit up to the
 * highest MCS the stream may use.  max_mpdu_length 0 forbids A-MSDU;
 * max_txop 0 sets no limit.  A value owns nothing.
 */
struct intel_wifi_ratefw_config {
	uint16_t flags;
	uint16_t legacy_rates;
	uint16_t mcs_rates[INTEL_WIFI_RATEFW_STREAMS][INTEL_WIFI_RATEFW_WIDTH_GROUPS];
	uint16_t max_mpdu_length;
	uint16_t max_txop;
	uint8_t station;
	uint8_t max_width;
	uint8_t mode;
	uint8_t chains;
	uint8_t short_gi_widths;
	uint8_t reserved[3];

	/*
	 * The layout to encode (INTEL_WIFI_RATEFW_CONFIG_LAYOUT or
	 * INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT; 0 is read as
	 * INTEL_WIFI_RATEFW_CONFIG_LAYOUT) and the PHY context the station's
	 * link uses (version 6 only).  The caller fills layout from the image's
	 * ratefw_config_layout.
	 */
	uint8_t layout;
	uint8_t phy_id;
};

/*
 * One rate change the firmware announced.
 *
 * flags are the notification's INTEL_WIFI_RATEFW_NOTICE_* bits; rate is the
 * decoded rate (valid when rate_valid is set) and rate_word the raw word for
 * the log.  The A-MSDU fields are read but not used.
 */
struct intel_wifi_ratefw_notice {
	struct intel_wifi_rate rate;
	uint32_t flags;
	uint32_t rate_word;
	uint32_t amsdu_size;
	uint32_t amsdu_enabled;
	uint8_t station;
	uint8_t rate_valid;
	uint8_t reserved[2];
};

int
drv_intel_wifi_ratefw_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_ratefw_config_legacy(
	uint8_t station,
	uint16_t legacy_rates,
	uint8_t chains,
	struct intel_wifi_ratefw_config *config);

int
drv_intel_wifi_ratefw_config_from_link(
	const struct wlan_link_capabilities *link,
	uint8_t station,
	uint8_t chains,
	uint8_t authorized,
	struct intel_wifi_ratefw_config *config);

/*
 * Names the layout of the image to a built configuration.
 *
 * Input: api (must not be NULL) whose ratefw_config_layout is 4 or 6 (0 is
 * read as 4); phy_id, the channel context of the station's link; config
 * (must not be NULL), as built by drv_intel_wifi_ratefw_config_legacy() or
 * drv_intel_wifi_ratefw_config_from_link().
 * Output: OK with config->layout the layout (also the command's version) and,
 * under layout 6, config->phy_id phy_id; under layout 4 config->phy_id is 0.
 * On error config is not written.
 * Errors: INTEL_WIFI_RATEFW_INVALID for NULL arguments;
 * INTEL_WIFI_RATEFW_UNSUPPORTED for another layout.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (struct
 * iwl_tlc_config_cmd_v4 and struct iwl_tlc_config_cmd for the 28 and 44
 * bytes).
 */
int
drv_intel_wifi_ratefw_config_layout_set(
	const struct intel_wifi_fw_api *api,
	uint8_t phy_id,
	struct intel_wifi_ratefw_config *config);

int
drv_intel_wifi_ratefw_config_encode(
	const struct intel_wifi_ratefw_config *config,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

int
drv_intel_wifi_ratefw_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_ratefw_notice *notice);

int
drv_intel_wifi_ratefw_rate_decode(
	uint32_t word,
	struct intel_wifi_rate *rate);

#endif
