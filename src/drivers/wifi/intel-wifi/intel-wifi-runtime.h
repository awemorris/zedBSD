/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi runtime codecs contract: the API 89 image's, and the older
 * images' country answer.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RUNTIME_H
#define KERN_DRIVERS_INTEL_WIFI_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-internal.h"
#include "intel-wifi-protocol.h"

/* zedBSD's bounds: one second per runtime command and its largest payload. */
#define INTEL_WIFI_RUNTIME_COMMAND_TIMEOUT_US 1000000U
#define INTEL_WIFI_RUNTIME_PAYLOAD_MAX 60U

/*
 * The command families of the runtime start commands.
 *
 * Family 1 is the classic opcode space through the wide header, family 2
 * holds the platform (system) commands and family 4 the radio (PHY)
 * operations.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (enum
 * iwl_mvm_command_groups).
 */
#define INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE 1U
#define INTEL_WIFI_RUNTIME_FAMILY_PLATFORM 2U
#define INTEL_WIFI_RUNTIME_FAMILY_RADIO 4U

/*
 * The commands that bring a freshly started firmware to the state in which
 * it can scan, with their opcodes, layout versions and payload sizes.
 *
 * The versions are those listed in the command version record of the pinned
 * API 89 image.  The runtime sends the commands one at a time and waits for
 * each answer, in the order of enum intel_wifi_runtime_step:
 * - TRANSMIT_CHAINS (1/0x98, v1, 4 bytes): the transmit chain mask from the
 *   NVM answer.
 * - COEXISTENCE (1/0x9b, v6, 8 bytes): the Bluetooth coexistence mode word,
 *   sent as 3 (BT_COEX_WIFI).
 * - SOC_CONFIG (2/0x01, v2, 8 bytes): the platform flags 0x0a and the
 *   crystal start-up latency of 12000 (see below).
 * - LATENCY_TOLERANCE (1/0xee, v3, 32 bytes): sent only when the PCI Express
 *   LTR is enabled and the firmware does not set the latency itself
 *   (FEATURE_BIT_SELF_LATENCY); the first word is 1.
 * - TEMP_REPORT (4/0x04, v1, 20 bytes): an empty set of temperature
 *   thresholds.
 * - POWER_POLICY (1/0x77, v7, 4 bytes): the device power policy, all zero.
 * - COUNTRY_UPDATE (1/0xc8, v1, 28 bytes, answer v6): sent only when the
 *   firmware keeps its own regulatory domain; the driver asks for country
 *   "ZZ" (the world domain) with 0x10 as the source byte, and the answer
 *   lists the permitted channels.
 * - the scan setup of intel-wifi-protocol.h (1/0x0c, v5, 12 bytes): the
 *   transmit and receive chain masks at bytes 4 and 8.
 * - BEACON_FILTER (1/0xd2, v4, 60 bytes): beacon filtering, all zero, which
 *   leaves every beacon delivered to the host.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h for the opcodes of
 * family 1, drivers/net/wireless/intel/iwlwifi/fw/api/system.h for the
 * platform command, drivers/net/wireless/intel/iwlwifi/fw/api/phy.h for the
 * temperature thresholds, drivers/net/wireless/intel/iwlwifi/fw/api/coex.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/power.h and
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h for the payloads.
 */
#define INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_OPCODE 0x98U
#define INTEL_WIFI_RUNTIME_COEXISTENCE_OPCODE 0x9bU
#define INTEL_WIFI_RUNTIME_SOC_CONFIG_OPCODE 0x01U
#define INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_OPCODE 0xeeU
#define INTEL_WIFI_RUNTIME_TEMP_REPORT_OPCODE 0x04U
#define INTEL_WIFI_RUNTIME_POWER_POLICY_OPCODE 0x77U
#define INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_OPCODE 0xc8U
#define INTEL_WIFI_RUNTIME_BEACON_FILTER_OPCODE 0xd2U

#define INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_VERSION 1U
#define INTEL_WIFI_RUNTIME_COEXISTENCE_VERSION 6U
#define INTEL_WIFI_RUNTIME_SOC_CONFIG_VERSION 2U
#define INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_VERSION 3U
#define INTEL_WIFI_RUNTIME_TEMP_REPORT_VERSION 1U
#define INTEL_WIFI_RUNTIME_POWER_POLICY_VERSION 7U
#define INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_VERSION 1U
#define INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION 6U
/*
 * The country answer version of the core 107 images: the capability word is
 * 32 bits and the channel list starts at byte 24.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h
 * (struct iwl_mcc_update_resp_v8).
 */
#define INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION 10U
/*
 * The country answer version of the HR images: the layout of version 6,
 * with the capability word in the version-1 bit positions.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h
 * (struct iwl_mcc_update_resp_v4) and iwl-nvm-parse.c (iwl_get_reg_capa,
 * enum iwl_reg_capa_flags_v1).
 */
#define INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION 5U
#define INTEL_WIFI_RUNTIME_BEACON_FILTER_VERSION 4U

#define INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_SIZE 4U
#define INTEL_WIFI_RUNTIME_COEXISTENCE_SIZE 8U
#define INTEL_WIFI_RUNTIME_SOC_CONFIG_SIZE 8U
#define INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_SIZE 32U
#define INTEL_WIFI_RUNTIME_TEMP_REPORT_SIZE 20U
#define INTEL_WIFI_RUNTIME_POWER_POLICY_SIZE 4U
#define INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_SIZE 28U
#define INTEL_WIFI_RUNTIME_BEACON_FILTER_SIZE 60U

/*
 * The capability bits of the firmware image that the runtime depends on.
 *
 * The INTERFACE_FLAGS records of the image form a 128-bit set (API bits) and
 * the FEATURE_FLAGS records a 160-bit set (feature bits); bit n is bit n % 32
 * of word n / 32.  The pinned image must have:
 * - API 56 (the short scan setup command) and API 58 (the wider channel
 *   records of the scan request), because the scan commands are written in
 *   those forms;
 * - feature 9 (the firmware inserts the DS parameter element into probe
 *   requests) and feature 74 (the firmware stops the radio itself on
 *   overheating);
 * - and must not have feature 12 (dynamic queue allocation), whose queue
 *   model the driver does not implement; the pinned image has no such bit
 *   and no row for family 5 opcode 0 in its command table.
 * When the firmware keeps its own regulatory domain, API 9 or feature 29
 * (country updates) and feature 89 (country updates that include 802.11ax)
 * are also required.  Feature 50 means the firmware sets the PCI Express
 * latency tolerance itself, and the driver then skips its own command.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (enum iwl_ucode_tlv_api and enum iwl_ucode_tlv_capa).
 */
#define INTEL_WIFI_RUNTIME_API_BIT_COUNTRY_UPDATE 9U
#define INTEL_WIFI_RUNTIME_API_BIT_SHORT_SCAN_SETUP 56U
#define INTEL_WIFI_RUNTIME_API_BIT_WIDE_CHANNEL_RECORDS 58U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_PROBE_DS_ELEMENT 9U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_DYNAMIC_QUEUES 12U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_COUNTRY_LIST 29U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_SELF_LATENCY 50U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_FIRMWARE_THERMAL_STOP 74U
#define INTEL_WIFI_RUNTIME_FEATURE_BIT_COUNTRY_UPDATE_HE 89U

/*
 * The payload of the platform command.
 *
 * By that layout the flags 0x0a leave bit 0 (a discrete module) clear, set bit
 * 1 (low-latency crystal) and put 2 in the latency-tolerance delay field of
 * bits 3:2 (2500 us).  12000 is the crystal start-up latency in microseconds,
 * the value of the low-latency AX210-family configurations.  The
 * firmware accepts this pair on the test machines, whose AX211 is the CNVio2
 * part with its MAC in the platform.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/system.h (struct
 * iwl_soc_configuration_cmd and its flag bits) and
 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c (the crystal latencies of the
 * family).
 */
#define INTEL_WIFI_RUNTIME_SOC_CONFIG_FLAGS 0x0aU
#define INTEL_WIFI_RUNTIME_SOC_CONFIG_XTAL_LATENCY 12000U

/*
 * The bounds of the country answer.
 *
 * The answer has a 20-byte header (status at 0, country code at 4,
 * capabilities at 6, time at 8, geographic information at 10, channel count at
 * 16) and one 32-bit flag word per channel; there are at most 110 channels,
 * and every status from 0 to 8 still carries a usable channel list.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (struct
 * iwl_mcc_update_resp and enum iwl_mcc_update_status).
 */
#define INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT 110U
#define INTEL_WIFI_RUNTIME_COUNTRY_STATUS_MAX 8U

/*
 * The country update of the two-image devices and its version 3 answer.
 *
 * The request is the same 28 bytes in the classic group: the country code
 * (high byte first character) and the source byte.  "ZZ" asks for the
 * current country; the source is 0x10 (ask for the current one) when the
 * image can take a country from Wi-Fi or several countries, and 0 otherwise.
 * The answer has a 16-byte header (status at 0, country code at 4, one
 * capability byte at 6, the source at 7, time at 8, geographic information
 * at 10, channel count at 12) and one 32-bit flag word per channel, of which
 * the low 16 bits are used.  A country code of 0 means the world domain,
 * "00".
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (struct
 * iwl_mcc_update_cmd, struct iwl_mcc_update_resp_v3 and enum
 * iwl_mcc_source: MCC_SOURCE_OLD_FW, MCC_SOURCE_GET_CURRENT),
 * fw/file.h (IWL_UCODE_TLV_API_WIFI_MCC_UPDATE,
 * IWL_UCODE_TLV_CAPA_LAR_MULTI_MCC) and mvm/nvm.c (iwl_mvm_update_mcc: the
 * world-domain value 0x3030 for a country code of 0).
 */
#define INTEL_WIFI_RUNTIME_COUNTRY_LEGACY_HEADER 16U
#define INTEL_WIFI_RUNTIME_COUNTRY_SOURCE_OLD 0x00U
#define INTEL_WIFI_RUNTIME_COUNTRY_SOURCE_CURRENT 0x10U
#define INTEL_WIFI_RUNTIME_COUNTRY_WORLD 0x3030U

/* The results of the runtime codecs and of the runtime sequence. */
enum intel_wifi_runtime_result {
	INTEL_WIFI_RUNTIME_OK = 0,
	INTEL_WIFI_RUNTIME_INVALID = 1,
	INTEL_WIFI_RUNTIME_UNSUPPORTED = 2,
	INTEL_WIFI_RUNTIME_BUFFER_TOO_SMALL = 3,
	INTEL_WIFI_RUNTIME_STALE = 4,
	INTEL_WIFI_RUNTIME_DUPLICATE = 5,
	INTEL_WIFI_RUNTIME_OUT_OF_ORDER = 6,
	INTEL_WIFI_RUNTIME_TIMEOUT = 7,
	INTEL_WIFI_RUNTIME_COMPLETE = 8,
	INTEL_WIFI_RUNTIME_FAILED = 9,
	INTEL_WIFI_RUNTIME_TRUNCATED = 10,
	INTEL_WIFI_RUNTIME_OVERSIZED = 11
};

/* The steps of the runtime sequence, in the order they are sent. */
enum intel_wifi_runtime_step {
	INTEL_WIFI_RUNTIME_STEP_TRANSMIT_CHAINS = 0,
	INTEL_WIFI_RUNTIME_STEP_COEXISTENCE = 1,
	INTEL_WIFI_RUNTIME_STEP_SOC_CONFIG = 2,
	INTEL_WIFI_RUNTIME_STEP_LATENCY_TOLERANCE = 3,
	INTEL_WIFI_RUNTIME_STEP_TEMP_REPORT = 4,
	INTEL_WIFI_RUNTIME_STEP_POWER_POLICY = 5,
	INTEL_WIFI_RUNTIME_STEP_COUNTRY_UPDATE = 6,
	INTEL_WIFI_RUNTIME_STEP_SCAN_CONFIG = 7,
	INTEL_WIFI_RUNTIME_STEP_BEACON_FILTER = 8,
	INTEL_WIFI_RUNTIME_STEP_DONE = 9
};

/*
 * What the runtime sequence depends on: the chains and regulatory mode from the
 * NVM answer, whether LTR is enabled, and the image's capability bits.
 */
struct intel_wifi_runtime_profile {
	uint8_t tx_chain_mask;
	uint8_t rx_chain_mask;
	uint8_t firmware_regulatory;
	uint8_t ltr_enabled;
	uint32_t api_changes[4];
	uint32_t capabilities[5];

	/*
	 * The country answer version the image sends
	 * (INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION,
	 * INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION or
	 * INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION); 0 is read as
	 * INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION.  The profile check
	 * accepts these values, and drv_intel_wifi_runtime_command_encode()
	 * writes the value as the country update's response_version (5
	 * included).
	 */
	uint8_t country_response_version;
};

/* One encoded runtime command, ready for the command transaction. */
struct intel_wifi_runtime_command {
	uint8_t group;
	uint8_t opcode;
	uint8_t wire_version;
	uint8_t layout_version;
	uint8_t response_version;
	uint8_t payload[INTEL_WIFI_RUNTIME_PAYLOAD_MAX];
	size_t payload_length;
};

/* The decoded answer to the country update. */
struct intel_wifi_runtime_mcc {
	uint32_t status;
	uint16_t mcc;
	uint16_t capabilities;
	uint16_t time;
	uint16_t geographic_info;
	uint8_t source;
	uint32_t channel_count;
	uint32_t channel[INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT];

	/*
	 * The raw capability word as the answer carried it (16 bits in versions
	 * 5 and 6, 32 bits in version 10) and the answer's version.
	 * capabilities above always holds the bits in the version 6 positions.
	 */
	uint32_t capability_word;
	uint8_t answer_version;
};

/*
 * The runtime sequence of one firmware epoch.
 *
 * It is active while it waits on a step and terminal once it completed or
 * timed out; each step has its own deadline.
 */
struct intel_wifi_runtime_state {
	struct intel_wifi_runtime_profile profile;
	uint32_t generation;
	uint64_t deadline;
	enum intel_wifi_runtime_step step;
	uint8_t active;
	uint8_t terminal;
};

int
drv_intel_wifi_runtime_profile_from_manifest(
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_protocol_nvm *nvm,
	int ltr_enabled,
	struct intel_wifi_runtime_profile *profile);

/*
 * Checks that the image's runtime command layouts are ones the encoder
 * writes; the country answer layout may be 5, 6 or 10.
 *
 * Reports OK or UNSUPPORTED, and INVALID for a missing argument.
 */
int
drv_intel_wifi_runtime_validate(
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_runtime_profile *profile);

int
drv_intel_wifi_runtime_command_encode(
	enum intel_wifi_runtime_step step,
	const struct intel_wifi_runtime_profile *profile,
	struct intel_wifi_runtime_command *command);

/*
 * Decodes the answer to the country update, version 5, 6 or 10.
 *
 * Version 5 has the layout of version 6, but its 16-bit capability word uses
 * the version-1 bit positions; the decoder writes capabilities in the
 * version 6 positions the caps module reads: bit 3 (160 MHz) = word bit 2,
 * bit 4 (80 MHz) = word bit 3, bit 8 (40 MHz allowed) = NOT word bit 7 (40
 * MHz forbidden), bit 10 (11ax disabled) = word bit 10, every other bit 0.
 * capability_word is then the raw word and answer_version 5.
 *
 * Input: a message from the firmware (untrusted), the current firmware epoch.
 * Output: mcc with capabilities in the version 6 bit positions,
 * capability_word as carried and answer_version.  Reports INVALID for a
 * missing argument, STALE for an earlier epoch, UNSUPPORTED for another
 * message or version, FAILED for a status the firmware marked as failed,
 * and TRUNCATED or OVERSIZED for a length that disagrees with the channel
 * count.  A failure leaves mcc unchanged.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h
 * (struct iwl_mcc_update_resp_v8 and struct iwl_mcc_update_resp_v4) and
 * iwl-nvm-parse.c (iwl_get_reg_capa and the version-1 and version-2
 * capability flags).  Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/mvm/nvm.c (iwl_mvm_update_mcc, the
 * version-4 layout for answers below version 8 when the image has the 11ax
 * country-answer capability, which every HR image has).
 */
int
drv_intel_wifi_runtime_mcc_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_runtime_mcc *mcc);

/*
 * Decodes the version 3 answer to the country update of a two-image device
 * from its payload.
 *
 * Reports FAILED for a status beyond the documented ones, UNSUPPORTED for
 * an answer without channels, OVERSIZED for more channels than the record
 * holds or a payload longer than its list, and TRUNCATED for a payload
 * shorter than its header or its list.  A failure leaves mcc unchanged.
 */
int
drv_intel_wifi_runtime_mcc_decode_legacy(
	const uint8_t *payload,
	size_t length,
	struct intel_wifi_runtime_mcc *mcc);

int
drv_intel_wifi_runtime_begin(
	struct intel_wifi_runtime_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_runtime_profile *profile,
	uint32_t generation,
	uint64_t now_us);

int
drv_intel_wifi_runtime_current(
	const struct intel_wifi_runtime_state *state,
	uint64_t now_us,
	struct intel_wifi_runtime_command *command);

int
drv_intel_wifi_runtime_ack(
	struct intel_wifi_runtime_state *state,
	uint32_t generation,
	enum intel_wifi_runtime_step step,
	uint64_t now_us);

int
drv_intel_wifi_runtime_expire(
	struct intel_wifi_runtime_state *state,
	uint64_t now_us);

#endif
