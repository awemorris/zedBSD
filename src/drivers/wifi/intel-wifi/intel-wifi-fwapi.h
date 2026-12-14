/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware API selection.
 *
 * A firmware image lists, in its command-version table, the layout of every
 * command and notification it speaks.  The driver encodes a fixed set of
 * layouts, so it reads the table once, when the image is loaded, and keeps the
 * layouts it found in one structure that every encoder reads.  An image whose
 * table lists a layout the driver does not encode is refused at attach.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_FWAPI_H
#define KERN_DRIVERS_INTEL_WIFI_FWAPI_H

#include "intel-wifi-devices.h"
#include "intel-wifi-protocol.h"

#include <stddef.h>
#include <stdint.h>

struct intel_wifi_firmware_manifest;

/*
 * The capability bit that says the firmware speaks the MAC, link and station
 * configuration commands (the MLD command set).
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_capa,
 * IWL_UCODE_TLV_CAPA_MLD_API_SUPPORT).
 */
#define INTEL_WIFI_FWAPI_CAPABILITY_MLD 110U

/*
 * The capability bit that says the firmware chooses the transmit rate itself
 * once the driver has told it which rates a station may use.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_capa,
 * IWL_UCODE_TLV_CAPA_TLC_OFFLOAD).
 */
#define INTEL_WIFI_FWAPI_CAPABILITY_RATE_CONTROL 43U

/*
 * Who chooses the transmit rate of data frames.
 *
 * FIRMWARE: the image takes a rate configuration per station and picks the
 * rate itself.  HOST: the driver keeps a rate table per station up to date.
 * NONE: the image speaks neither in a layout the driver encodes, and every
 * frame keeps the fixed basic rate.
 */
enum intel_wifi_rate_control {
	INTEL_WIFI_RATE_CONTROL_NONE = 0,
	INTEL_WIFI_RATE_CONTROL_FIRMWARE = 1,
	INTEL_WIFI_RATE_CONTROL_HOST = 2
};

/* The command set the firmware speaks for stations and links. */
enum intel_wifi_station_api {
	INTEL_WIFI_STATION_API_LEGACY = 1,
	INTEL_WIFI_STATION_API_MLD = 2
};

/*
 * Layout values that are not a firmware version.
 *
 * The ALIVE notification of a split image comes in two lengths, one or two
 * lower-CPU records, and the decoder tells them apart by length.  The 8000
 * family delivers a received frame as two notifications, the PHY record and
 * then the frame; the 9000 family delivers one descriptor of 48 bytes.
 */
#define INTEL_WIFI_FWAPI_ALIVE_BY_LENGTH 3U
#define INTEL_WIFI_FWAPI_RX_PHY_PAIR 0x80U
#define INTEL_WIFI_FWAPI_RX_DESCRIPTOR_48 1U

/* The scan-channel count of an image that does not state it. */
#define INTEL_WIFI_FWAPI_DEFAULT_SCAN_CHANNELS 40U

/*
 * The command profiles of an image: which fixed set of layouts it speaks.
 *
 * SPLIT is the split image of the 8000 and 9000 families.  API89 is the API
 * 89 image of the AX210 family (So, Ma).  CORE107 is the core 107 image of
 * the Bz and Sc families with an FM or WH radio.  API100 is the API 100 image
 * of the Bz and Sc families with a GF radio.  0 is no profile: an instance
 * not filled by drv_intel_wifi_fwapi_select() is read as API89.
 */
#define INTEL_WIFI_FWAPI_PROFILE_SPLIT 1U
#define INTEL_WIFI_FWAPI_PROFILE_API89 2U
#define INTEL_WIFI_FWAPI_PROFILE_CORE107 3U
#define INTEL_WIFI_FWAPI_PROFILE_API100 4U

/*
 * A layout field value that says the command is not sent at all (the
 * receive-chains command of the API 100 and core 107 images, whose version 3
 * or later means the firmware chooses the chains itself).  Zero in a field
 * added for these profiles means the API 89 value, not "absent".
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/mvm/mvm.h (iwl_mvm_has_rlc_offload,
 * RLC_CONFIG version 3 or later).
 */
#define INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT 0xffU

/*
 * The layouts the driver encodes, chosen once for one firmware image.
 *
 * Every layout field holds the version of one command or notification layout,
 * one of the values above, or zero when the image has no such command.  The
 * key and session layouts are read together with the station API: under the
 * legacy API they are the station-key and time-event commands, under the MLD
 * API the security-key and session-protection commands.  rate_control is an
 * enum intel_wifi_rate_control; the firmware rate configuration and its
 * notification have layouts only under FIRMWARE, the rate table only under
 * HOST.  rx_session_layout is the layout of the receive block-ack session
 * command, zero when the image has none the driver encodes (it then takes no
 * receive session).  An image without a usable rate control is not refused.
 * An instance is filled by drv_intel_wifi_fwapi_select() and then only read;
 * it lives as long as the image it describes.
 *
 * The fields after capability_words were added for the API 100 and core 107
 * profiles.  In each of them 0 means the API 89 value, so an instance its
 * callers or tests build by hand with zeros keeps today's behaviour; select
 * writes the profile's value explicitly in every profile (the API 89 values
 * as well):
 * - profile: INTEL_WIFI_FWAPI_PROFILE_*; 0 is read as API89.
 * - rate_format: the rate word format the image uses, 1 (the split images'),
 *   2 (API 89 and API 100) or 3 (core 107); 0 is read as today's format (2
 *   under the MLD station API, 1 under the legacy one).
 * - receive_chains_layout: the receive-chains command (5/0x08) layout, 2 under
 *   API 89; INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT when the command is not sent
 *   (API 100, core 107); 0 is read as 2.
 * - peer_setup_layout: the station configuration (STA_CONFIG) layout 1, 2 or
 *   3; 0 is read as 1.
 * - mac_power_layout: the MAC power command (1/0xa9) layout 1 or 3; 0 is
 *   read as 1.
 * - nvm_info_layout: the NVM answer version 4 or 5; 0 is read as 4.
 * - ba_notice_layout: the block-ack notice (0/0xc5) version 5 or 7; 0 is read
 *   as 5.
 * The split images fill profile SPLIT and rate_format 1 and leave the other
 * new fields 0 (their engines do not read them).
 *
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/mvm/ops.c
 * (the rate format rule) and the command-version records of the pinned
 * images, linux-firmware 20260410 (commit
 * dc85ccedc9c973682fbcf4d628ca61174bcc3120) and 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5).
 */
struct intel_wifi_fw_api {
	uint8_t station_api;
	uint8_t unified;
	uint8_t alive_layout;
	uint8_t scan_config_layout;
	uint8_t scan_request_layout;
	uint8_t phy_context_layout;
	uint8_t mac_config_layout;
	uint8_t link_config_layout;
	uint8_t add_sta_layout;
	uint8_t key_layout;
	uint8_t tx_layout;
	uint8_t tx_response_layout;
	uint8_t rx_layout;
	uint8_t mcc_response_layout;
	uint8_t power_layout;
	uint8_t beacon_filter_layout;
	uint8_t session_layout;
	uint8_t send_soc_config;
	uint8_t send_time_quota;
	uint8_t send_dqa_enable;
	uint8_t uses_paging;
	uint8_t rate_control;
	uint8_t ratefw_config_layout;
	uint8_t ratefw_notice_layout;
	uint8_t ratetable_layout;
	uint8_t rx_session_layout;
	uint16_t scan_channel_slots;
	uint32_t api_words[4];
	uint32_t capability_words[5];
	uint8_t profile;
	uint8_t rate_format;
	uint8_t receive_chains_layout;
	uint8_t peer_setup_layout;
	uint8_t mac_power_layout;
	uint8_t nvm_info_layout;
	uint8_t ba_notice_layout;
};

/*
 * Chooses the layouts of an image from its command-version table, its
 * interface and capability words and its scan-channel count, for one adapter.
 *
 * For a row of boot flow UNIFIED_GEN3 the profile is API89 when
 * drv_intel_wifi_protocol_command_table_validate_api89() accepts the table,
 * else API100 when _validate_api100() does, else CORE107 when
 * _validate_core107() does; a row of family AX210 takes only API89, families
 * BZ and SC only API100 or CORE107; anything else is
 * INTEL_WIFI_PROTOCOL_UNSUPPORTED.  The MLD capability and the TLC offload
 * capability are required in all three.  Under API100 and CORE107 the
 * profile's own probe list is checked instead of the API 89 one.
 *
 * Under API89 and API100 the probe entry of the country answer (group 1,
 * opcode 0xc8) takes command version 1 with notification version 5 or 6,
 * and mcc_response_layout is that version.  Version 5 is taken only when the
 * image has the 11ax country-answer capability (capability 89, word 2 bit
 * 25; every HR image has it), else the image is UNSUPPORTED.  CORE107 keeps
 * mcc_response_layout 10.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (IWL_UCODE_TLV_CAPA_MCC_UPDATE_11AX_SUPPORT).  Procedure referenced: Linux
 * v7.3 drivers/net/wireless/intel/iwlwifi/mvm/nvm.c
 * (iwl_mvm_update_mcc, which reads an answer below version 8 with the
 * version-4 layout only when the image has that capability).
 */
int drv_intel_wifi_fwapi_select(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_device *device, struct intel_wifi_fw_api *api);

/*
 * Maps the notification version the receive side pins for a message to the
 * version the running image uses.
 *
 * Input: api is the running image's layouts (NULL allowed); group and opcode
 * name the notification; pinned is the version pinned today for it (0 for a
 * command answer, whose version the command layer sets).
 * Output: pinned unchanged when api is NULL, its profile is 0, SPLIT or
 * API89, or pinned is 0.  Otherwise: ALIVE (0/0x01) alive_layout; the
 * transmit response (opcode 0x1c in group 0 or in INTEL_WIFI_TX_FAMILY, the
 * group the receive side gives a transmit event) tx_response_layout; a
 * received frame (0/0xc1) rx_layout; the block-ack notice (0/0xc5)
 * ba_notice_layout; the country answer notification (1/0xc8)
 * mcc_response_layout; the rate notice (5/0xf7) ratefw_notice_layout; pinned
 * for anything else.  For API 89 the result is today's value for every
 * message.
 * Preconditions: none.  Pure.
 * Errors: none.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (the
 * opcodes) and the command-version records of the pinned images.
 * Untrusted input: only compared.
 */
uint8_t drv_intel_wifi_fwapi_notification_version(const struct intel_wifi_fw_api *api, uint8_t group, uint8_t opcode, uint8_t pinned);

/*
 * Converts a rate word of the image's format to the version-2 format every
 * decoder of the driver reads.
 *
 * Input: word is the rate word as the firmware wrote it; format is its
 * format (INTEL_WIFI_RATE_WORD_FORMAT_V2 or _V3; any other value).
 * Output: for format 3: when the modulation (bits 10:8) is HT (2), VHT (3),
 * HE (4) or EHT (5), the MCS is bits 4:0 and NSS 2 is bit 5;
 * INTEL_WIFI_RATE_WORD_UNKNOWN when the MCS exceeds 15, else the word with
 * bits 5:0 replaced by the MCS in bits 3:0 and the NSS bit in bit 4.  CCK and
 * OFDM (0, 1) are returned unchanged; modulation 6 or 7 gives
 * INTEL_WIFI_RATE_WORD_UNKNOWN.  For format 2 and any other value: word
 * unchanged.
 * Preconditions: none.  Pure.
 * Errors: none (INTEL_WIFI_RATE_WORD_UNKNOWN is the refusal).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (the rate
 * word versions 2 and 3, iwl_v3_rate_from_v2_v3).
 * Untrusted input: only masks and shifts of a 32-bit word.
 */
uint32_t drv_intel_wifi_rate_to_v2(uint32_t word, uint8_t format);

#endif
