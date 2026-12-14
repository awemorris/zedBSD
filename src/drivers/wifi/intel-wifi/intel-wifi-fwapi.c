/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware API selection.
 */

#include "intel-wifi-fwapi.h"
#include "intel-wifi-assoc.h"
#include "intel-wifi-blockack.h"
#include "intel-wifi-internal.h"
#include "intel-wifi-init.h"
#include "intel-wifi-key.h"
#include "intel-wifi-protocol.h"
#include "intel-wifi-ratefw.h"
#include "intel-wifi-ratetable.h"
#include "intel-wifi-rx.h"
#include "intel-wifi-runtime.h"
#include "intel-wifi-scan.h"
#include "intel-wifi-tx-ring.h"
#include "intel-wifi-tx.h"

#include <kern/kcrt.h>

/* How an image must list a command: at one version, or not at all. */
enum iwifi_fwapi_presence {
	IWIFI_FWAPI_REQUIRED = 1,
	IWIFI_FWAPI_OPTIONAL = 2,
	IWIFI_FWAPI_ABSENT = 3
};

/*
 * One command or notification the driver encodes, and the versions the image
 * has to list for it.
 *
 * A row with a skip capability is not checked when the image has that
 * capability, because the driver does not send the command then.
 */
struct iwifi_fwapi_probe {
	uint8_t group;
	uint8_t opcode;
	uint8_t command_version;
	uint8_t notification_version;
	uint8_t presence;
	uint16_t skip_capability;
};

/* The value of a row's skip capability that means the row is always checked. */
#define IWIFI_FWAPI_NO_SKIP 0xffffU

/*
 * The capability bit of an image that sets its own latency tolerance.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_capa,
 * IWL_UCODE_TLV_CAPA_SET_LTR_GEN2).
 */
#define IWIFI_FWAPI_CAPABILITY_SELF_LATENCY INTEL_WIFI_RUNTIME_FEATURE_BIT_SELF_LATENCY

/*
 * The interface and capability bits that choose the layouts of a split image.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_api:
 * IWL_UCODE_TLV_API_TKIP_MIC_KEYS, _STA_TYPE, _ADAPTIVE_DWELL,
 * _ADAPTIVE_DWELL_V2, _BEACON_FILTER_V4, _REDUCED_SCAN_CONFIG; enum
 * iwl_ucode_tlv_capa: IWL_UCODE_TLV_CAPA_UMAC_SCAN, _DQA_SUPPORT,
 * _SOC_LATENCY_SUPPORT, _DYNAMIC_QUOTA, _ULTRA_HB_CHANNELS,
 * _SESSION_PROT_CMD, _MULTI_QUEUE_RX_SUPPORT, _MCC_UPDATE_11AX_SUPPORT).
 */
#define IWIFI_FWAPI_API_KEY_MIC_SPLIT 29U
#define IWIFI_FWAPI_API_STATION_TYPE 30U
#define IWIFI_FWAPI_API_ADAPTIVE_DWELL 32U
#define IWIFI_FWAPI_API_ADAPTIVE_DWELL_2 42U
#define IWIFI_FWAPI_API_BEACON_FILTER_LONG 47U
#define IWIFI_FWAPI_API_SHORT_SCAN_CONFIG 56U
#define IWIFI_FWAPI_CAPABILITY_UMAC_SCAN 2U
#define IWIFI_FWAPI_CAPABILITY_DYNAMIC_QUEUES 12U
#define IWIFI_FWAPI_CAPABILITY_SOC_LATENCY 37U
#define IWIFI_FWAPI_CAPABILITY_FIRMWARE_QUOTA 44U
#define IWIFI_FWAPI_CAPABILITY_WIDE_CHANNEL_NUMBER 48U
#define IWIFI_FWAPI_CAPABILITY_SESSION_COMMAND 54U
#define IWIFI_FWAPI_CAPABILITY_MULTI_QUEUE_RX 68U
#define IWIFI_FWAPI_CAPABILITY_MCC_RESPONSE_11AX 89U

/*
 * The opcodes of the classic commands whose version decides a split image's
 * layout, and the first station-command version of the newer station API.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (PHY_CONTEXT_CMD,
 * ADD_STA_KEY, ADD_STA, SCAN_REQ_UMAC, POWER_TABLE_CMD, MCC_UPDATE_CMD) and
 * drivers/net/wireless/intel/iwlwifi/mvm/mvm.h (the ADD_STA version 12 test
 * of iwl_mvm_has_new_station_api).
 */
#define IWIFI_FWAPI_OPCODE_CHANNEL_CONTEXT 0x08U
#define IWIFI_FWAPI_OPCODE_STATION_KEY 0x17U
#define IWIFI_FWAPI_OPCODE_PEER_ENTRY 0x18U
#define IWIFI_FWAPI_OPCODE_SCAN_REQUEST 0x0dU
#define IWIFI_FWAPI_OPCODE_DEVICE_POWER 0x77U
#define IWIFI_FWAPI_OPCODE_COUNTRY_UPDATE 0xc8U
#define IWIFI_FWAPI_NEW_STATION_VERSION 12U

/*
 * The table group a classic command is looked up in.
 *
 * Classic commands carry group 0 on the wire, but a version table lists them
 * under group 1; an entry under group 0 is not the command's.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/img.c (iwl_fw_lookup_cmd_ver).
 */
#define IWIFI_FWAPI_CLASSIC_TABLE_GROUP 1U

/*
 * One classic command of a split image and the newest version the driver
 * knows for it.
 *
 * The command may be missing from the table, or listed without a version;
 * the driver then uses the layout its bits select.
 */
struct iwifi_fwapi_known {
	uint8_t opcode;
	uint8_t newest_version;
};

/*
 * The versions the AX211 image lists for the commands the driver encodes.
 *
 * The commands come from the layouts the encoders implement: the runtime
 * start, the scan, the association, the key, the transmit and the receive
 * paths.  The initialization stage-select command, the initialization-done
 * notification and the dynamic queue enable are absent from this image and
 * the driver relies on that: it sends the first in its fixed layout and treats
 * the second as an unversioned notification.
 *
 * Values referenced: linux-firmware 20260410
 * intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode (the command version record, type
 * 48, read by zedBSD).
 */
static const struct iwifi_fwapi_probe iwifi_fwapi_unified_gen3_probes[] = {
	/* Runtime commands. */
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, 0x98U, 1U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, 0x9bU, 6U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_PLATFORM, 0x01U, 2U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_OPCODE, 3U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_CAPABILITY_SELF_LATENCY},
	{INTEL_WIFI_RUNTIME_FAMILY_RADIO, 0x04U, 1U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, 0x77U, 7U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, 0xc8U, 1U, 6U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE, 0xd2U, 4U, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},

	/* Scan commands. */
	{INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE, INTEL_WIFI_PROTOCOL_SCAN_SETUP_OPCODE, INTEL_WIFI_SCAN_CONFIG_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE, INTEL_WIFI_SCAN_REQUEST_OPCODE, INTEL_WIFI_SCAN_REQUEST_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE, INTEL_WIFI_SCAN_CANCEL_OPCODE, INTEL_WIFI_SCAN_CANCEL_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},

	/* Association commands. */
	{INTEL_WIFI_ASSOC_FAMILY_CLASSIC_WIDE, INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_OPCODE, INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_INTERFACE_SETUP_OPCODE, INTEL_WIFI_ASSOC_INTERFACE_SETUP_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_LINK_SETUP_OPCODE, INTEL_WIFI_ASSOC_LINK_SETUP_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_PEER_SETUP_OPCODE, INTEL_WIFI_ASSOC_PEER_SETUP_VERSION, 0U, IWIFI_FWAPI_OPTIONAL, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_PEER_REMOVE_OPCODE, INTEL_WIFI_ASSOC_PEER_REMOVE_VERSION, 0U, IWIFI_FWAPI_OPTIONAL, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_TRAFFIC, INTEL_WIFI_ASSOC_RECEIVE_CHAINS_OPCODE, INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_TRAFFIC, INTEL_WIFI_ASSOC_QUEUE_SETUP_OPCODE, INTEL_WIFI_ASSOC_QUEUE_SETUP_VERSION, INTEL_WIFI_ASSOC_QUEUE_RESPONSE_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_TIME_RESERVATION_OPCODE, INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP, INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_OPCODE, INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION, INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_API89_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_CLASSIC_WIDE, INTEL_WIFI_ASSOC_MULTICAST_LIST_OPCODE, INTEL_WIFI_ASSOC_MULTICAST_LIST_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_ASSOC_FAMILY_CLASSIC_WIDE, INTEL_WIFI_ASSOC_POWER_SAVE_OPCODE, INTEL_WIFI_ASSOC_POWER_SAVE_VERSION, 0U, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},

	/* Key, transmit and receive. */
	{INTEL_WIFI_KEY_FAMILY, INTEL_WIFI_KEY_OPCODE, INTEL_WIFI_KEY_COMMAND_VERSION, INTEL_WIFI_KEY_RESPONSE_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_TX_FAMILY, INTEL_WIFI_TX_OPCODE, INTEL_WIFI_TX_COMMAND_VERSION, INTEL_WIFI_TX_NOTIFICATION_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_TX_QUEUE_SETUP_FAMILY, INTEL_WIFI_TX_QUEUE_SETUP_OPCODE, INTEL_WIFI_TX_QUEUE_SETUP_COMMAND_VERSION, INTEL_WIFI_TX_QUEUE_SETUP_RESPONSE_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_RX_FRAME_FAMILY, INTEL_WIFI_RX_FRAME_OPCODE, INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION, INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION, IWIFI_FWAPI_REQUIRED, IWIFI_FWAPI_NO_SKIP},

	/* Commands the image must not list. */
	{INTEL_WIFI_INIT_FAMILY_PLATFORM, INTEL_WIFI_INIT_STAGE_SELECT_OPCODE, 0U, 0U, IWIFI_FWAPI_ABSENT, IWIFI_FWAPI_NO_SKIP},
	{INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC, INTEL_WIFI_PROTOCOL_INIT_FINISHED_OPCODE, 0U, 0U, IWIFI_FWAPI_ABSENT, IWIFI_FWAPI_NO_SKIP},
	{5U, 0x00U, 0U, 0U, IWIFI_FWAPI_ABSENT, IWIFI_FWAPI_NO_SKIP}
};

/*
 * The classic commands a split image may list, with the newest version each
 * layout of the driver matches.
 *
 * An image that lists a newer version than these speaks a layout the driver
 * does not encode and is refused.  The versions are the ones the 9260 image
 * lists; the 8265 image lists none of them under the classic group.
 *
 * Values referenced: linux-firmware 20260410
 * intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode and
 * intel/iwlwifi/iwlwifi-8265-36.ucode (the command version record, type 48,
 * read by zedBSD).
 */
static const struct iwifi_fwapi_known iwifi_fwapi_split_known[] = {
	/* Initialization and runtime commands. */
	{0x88U, 3U},
	{0x6aU, 2U},
	{0x4fU, 1U},
	{0xd1U, 3U},
	{0x98U, 1U},
	{0x9bU, 6U},
	{0xeeU, 2U},
	{IWIFI_FWAPI_OPCODE_DEVICE_POWER, 7U},
	{0xd2U, 4U},

	/* Station, link and queue commands. */
	{IWIFI_FWAPI_OPCODE_CHANNEL_CONTEXT, 2U},
	{0x28U, 4U},
	{0x2bU, 1U},
	{0x2cU, 2U},
	{IWIFI_FWAPI_OPCODE_PEER_ENTRY, 10U},
	{0x19U, 2U},
	{IWIFI_FWAPI_OPCODE_STATION_KEY, 1U},
	{0x29U, 2U},
	{0x1dU, 1U},
	{0xd0U, 1U},
	{0xa9U, 1U},

	/* Transmit. */
	{0x1cU, 6U}
};

static int iwifi_fwapi_bit(const uint32_t *words, unsigned int word_count, unsigned int bit);
static int iwifi_fwapi_command_version(const struct intel_wifi_protocol_command_table *table, uint8_t opcode, uint8_t fallback, uint8_t *version);
static int iwifi_fwapi_notification_version(const struct intel_wifi_protocol_command_table *table, uint8_t group, uint8_t opcode, uint8_t fallback, uint8_t *version);
static int iwifi_fwapi_select_mld(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_select_split(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_device *device, struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_split_scan(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_device *device, struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_split_station(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_split_data(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_device *device, struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_probe_check(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], const struct iwifi_fwapi_probe *probe);
static int iwifi_fwapi_rate_control_mld(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_rx_session_mld(const struct intel_wifi_protocol_command_table *table, struct intel_wifi_fw_api *selected);
static int iwifi_fwapi_rate_control_split(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], struct intel_wifi_fw_api *selected);

/*
 * Chooses the layouts of an image from its command-version table, its
 * interface and capability words and its scan-channel count, for one adapter.
 *
 * The unified image of the context-information transport speaks the MLD
 * command set; the split image of the 8000 and 9000 families speaks the
 * legacy one.  The result is complete or the image is refused: *api is
 * written only on success.
 */
int
drv_intel_wifi_fwapi_select(
	const struct intel_wifi_protocol_command_table *table,
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_device *device,
	struct intel_wifi_fw_api *api)
{
	struct intel_wifi_fw_api selected;
	uint32_t channels;
	int result;

	/* Refuses missing arguments. */
	if (table == NULL || manifest == NULL || device == NULL ||
	    api == NULL) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/* Takes the scan-channel count, or the default when not stated. */
	channels = manifest->scan_channels;
	if (channels == 0U)
		channels = INTEL_WIFI_FWAPI_DEFAULT_SCAN_CHANNELS;

	/* Refuses a count the scan request cannot carry. */
	if (channels > UINT16_MAX)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Chooses the layouts by the way the adapter boots its firmware. */
	kern_memset(&selected, 0, sizeof(selected));
	if (device->boot_flow == INTEL_WIFI_BOOT_UNIFIED_GEN3) {
		result = iwifi_fwapi_select_mld(table, manifest->capabilities,
						&selected);
	} else if (device->boot_flow == INTEL_WIFI_BOOT_SPLIT) {
		result = iwifi_fwapi_select_split(table, manifest, device,
						  &selected);
	} else {
		result = INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Keeps the words and the count the encoders read later. */
	selected.scan_channel_slots = (uint16_t)channels;
	kern_memcpy(selected.api_words, manifest->api_changes,
		    sizeof(selected.api_words));
	kern_memcpy(selected.capability_words, manifest->capabilities,
		    sizeof(selected.capability_words));

	/* Publishes the layouts. */
	*api = selected;

	/* Succeeded: the image speaks the layouts the encoders implement. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Maps the notification version the receive side pins for a message to the
 * version the running image uses.
 *
 * Not implemented yet: reports the pinned version, which is the running
 * image's for API 89.
 */
uint8_t
drv_intel_wifi_fwapi_notification_version(
	const struct intel_wifi_fw_api *api,
	uint8_t group,
	uint8_t opcode,
	uint8_t pinned)
{
	(void)api;
	(void)group;
	(void)opcode;

	/* Not implemented yet: every message keeps its pinned version. */
	return pinned;
}

/*
 * Converts a rate word of the image's format to the version-2 format.
 *
 * Not implemented yet: reports the word unchanged, which is right for
 * format 2.
 */
uint32_t
drv_intel_wifi_rate_to_v2(
	uint32_t word,
	uint8_t format)
{
	(void)format;

	/* Not implemented yet: every word is taken as format 2. */
	return word;
}

/*
 * Chooses the layouts of the unified image, which speaks the MLD command set.
 *
 * Only the pinned image is known: its table must list every command the
 * encoders implement at the encoders' versions.
 */
static int
iwifi_fwapi_select_mld(
	const struct intel_wifi_protocol_command_table *table,
	const uint32_t capabilities[5],
	struct intel_wifi_fw_api *selected)
{
	size_t count;
	size_t probe_index;
	int mld;
	int result;

	/* Refuses an image without the MLD command set. */
	mld = iwifi_fwapi_bit(capabilities, 5U,
			      INTEL_WIFI_FWAPI_CAPABILITY_MLD);
	if (!mld)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses a table that is not the pinned image's. */
	result = drv_intel_wifi_protocol_command_table_validate_api89(table);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Checks every command the driver encodes against the table. */
	count = sizeof(iwifi_fwapi_unified_gen3_probes) /
		sizeof(iwifi_fwapi_unified_gen3_probes[0]);
	for (probe_index = 0U; probe_index < count; probe_index++) {
		result = iwifi_fwapi_probe_check(
			table, capabilities,
			&iwifi_fwapi_unified_gen3_probes[probe_index]);
		if (result != INTEL_WIFI_PROTOCOL_OK)
			return result;
	}

	/* Records the layouts the table was found to list. */
	selected->station_api = INTEL_WIFI_STATION_API_MLD;
	selected->unified = 1U;
	selected->alive_layout = 6U;
	selected->scan_config_layout = INTEL_WIFI_SCAN_CONFIG_VERSION;
	selected->scan_request_layout = INTEL_WIFI_SCAN_REQUEST_VERSION;
	selected->phy_context_layout = INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_VERSION;
	selected->mac_config_layout = INTEL_WIFI_ASSOC_INTERFACE_SETUP_VERSION;
	selected->link_config_layout = INTEL_WIFI_ASSOC_LINK_SETUP_VERSION;
	selected->add_sta_layout = 0U;
	selected->key_layout = INTEL_WIFI_KEY_COMMAND_VERSION;
	selected->tx_layout = INTEL_WIFI_TX_COMMAND_VERSION;
	selected->tx_response_layout = INTEL_WIFI_TX_NOTIFICATION_VERSION;
	selected->rx_layout = INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION;
	selected->mcc_response_layout = 6U;
	selected->power_layout = 7U;
	selected->beacon_filter_layout = 4U;
	selected->session_layout = INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION;
	selected->send_soc_config = 1U;
	selected->send_time_quota = 0U;
	selected->send_dqa_enable = 0U;
	selected->uses_paging = 0U;

	/*
	 * Names the API 89 profile and the layouts of the commands the later
	 * profiles changed: the rate word format 2, the receive-chains command
	 * version 2, the station configuration version 1, the MAC power command
	 * version 1, the NVM answer version 4 and the block-ack notice version
	 * 5.
	 *
	 * Values referenced: linux-firmware 20260410 (commit
	 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
	 * intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode (the command-version
	 * record) and Linux v7.3 drivers/net/wireless/intel/iwlwifi/mvm/ops.c
	 * (the rate format rule).
	 */
	selected->profile = INTEL_WIFI_FWAPI_PROFILE_API89;
	selected->rate_format = 2U;
	selected->receive_chains_layout =
		INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION;
	selected->peer_setup_layout = INTEL_WIFI_ASSOC_PEER_SETUP_VERSION;
	selected->mac_power_layout = INTEL_WIFI_ASSOC_POWER_SAVE_VERSION;
	selected->nvm_info_layout = INTEL_WIFI_PROTOCOL_NVM_QUERY_VERSION;
	selected->ba_notice_layout = 5U;

	/* Chooses who picks the transmit rate. */
	result = iwifi_fwapi_rate_control_mld(table, capabilities, selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Chooses the layout of the receive block-ack session command. */
	result = iwifi_fwapi_rx_session_mld(table, selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the layouts of a split image of the 8000 or 9000 family, which
 * speaks the legacy command set.
 *
 * Most layouts of these images follow from the interface and capability bits
 * and the family, not from the version table: the 8265 image lists its
 * versions under a group the table is not searched in.  A version the table
 * does list must not be newer than the one the driver knows.
 */
static int
iwifi_fwapi_select_split(
	const struct intel_wifi_protocol_command_table *table,
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_device *device,
	struct intel_wifi_fw_api *selected)
{
	uint8_t version;
	size_t count;
	size_t known_index;
	int mld;
	int result;

	/* Refuses an adapter that is not of the 8000 or 9000 family. */
	if (device->family != INTEL_WIFI_FAMILY_8000 &&
	    device->family != INTEL_WIFI_FAMILY_9000) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Refuses an adapter that is not driven by the first transport. */
	if (device->transport != INTEL_WIFI_TRANS_GEN1)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses a file without both of its images. */
	if (manifest->init_count == 0U)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses an image with the MLD command set. */
	mld = iwifi_fwapi_bit(manifest->capabilities, 5U,
			      INTEL_WIFI_FWAPI_CAPABILITY_MLD);
	if (mld)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses a command listed newer than the driver knows. */
	count = sizeof(iwifi_fwapi_split_known) /
		sizeof(iwifi_fwapi_split_known[0]);
	for (known_index = 0U; known_index < count; known_index++) {
		result = iwifi_fwapi_command_version(
			table, iwifi_fwapi_split_known[known_index].opcode, 0U,
			&version);
		if (result != INTEL_WIFI_PROTOCOL_OK)
			return result;
		if (version > iwifi_fwapi_split_known[known_index].newest_version)
			return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* The image is split and speaks the legacy station commands. */
	selected->station_api = INTEL_WIFI_STATION_API_LEGACY;
	selected->unified = 0U;
	selected->alive_layout = INTEL_WIFI_FWAPI_ALIVE_BY_LENGTH;

	/*
	 * Names the split profile and its rate word format; the layouts added
	 * for the later unified profiles are not read under the legacy station
	 * commands and stay 0.
	 */
	selected->profile = INTEL_WIFI_FWAPI_PROFILE_SPLIT;
	selected->rate_format = 1U;

	/* Chooses the scan layouts. */
	result = iwifi_fwapi_split_scan(table, manifest, device, selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Chooses the station, link and key layouts. */
	result = iwifi_fwapi_split_station(table, manifest, selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Chooses the transmit, receive and power layouts. */
	result = iwifi_fwapi_split_data(table, manifest, device, selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/*
	 * Chooses the optional commands: the SoC configuration, the time
	 * quota when the firmware does not share the air time itself, the
	 * dynamic queue enable and the paging of the runtime image.
	 *
	 * Procedure referenced: Linux 7.2
	 * drivers/net/wireless/intel/iwlwifi/mvm/fw.c (iwl_mvm_up),
	 * drivers/net/wireless/intel/iwlwifi/mvm/quota.c
	 * (iwl_mvm_update_quotas) and
	 * drivers/net/wireless/intel/iwlwifi/fw/paging.c (iwl_init_paging).
	 */
	selected->send_soc_config = 0U;
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_SOC_LATENCY)) {
		selected->send_soc_config = 1U;
	}
	selected->send_time_quota = 1U;
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_FIRMWARE_QUOTA)) {
		selected->send_time_quota = 0U;
	}
	selected->send_dqa_enable = 0U;
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_DYNAMIC_QUEUES)) {
		selected->send_dqa_enable = 1U;
	}
	selected->uses_paging = 0U;
	if (manifest->paging_size != 0U)
		selected->uses_paging = 1U;

	/* Chooses who picks the transmit rate. */
	result = iwifi_fwapi_rate_control_split(table, manifest->capabilities,
						selected);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the scan configuration and request layouts of a split image.
 *
 * The configuration is the first, long layout below the 22000 family unless
 * the image asks for the short one.  The request is told by its listed
 * version only from version 12 on; below that the adaptive-dwell bits choose
 * version 8 or 7, and the driver encodes no older request.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/scan.c (iwl_mvm_config_scan,
 * iwl_mvm_scan_size, iwl_scan_req_umac_get_size).
 */
static int
iwifi_fwapi_split_scan(
	const struct intel_wifi_protocol_command_table *table,
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_device *device,
	struct intel_wifi_fw_api *selected)
{
	uint8_t version;
	int result;

	/* Refuses an image that scans without the upper CPU. */
	if (!iwifi_fwapi_bit(manifest->capabilities, 5U,
			     IWIFI_FWAPI_CAPABILITY_UMAC_SCAN)) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Refuses the short configuration, which the driver does not encode. */
	if (iwifi_fwapi_bit(manifest->api_changes, 4U,
			    IWIFI_FWAPI_API_SHORT_SCAN_CONFIG)) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* The 8000 and 9000 families take the first configuration layout. */
	if (device->family != INTEL_WIFI_FAMILY_8000 &&
	    device->family != INTEL_WIFI_FAMILY_9000) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}
	selected->scan_config_layout = 1U;

	/* Refuses a request the table names by a layout of version 12 on. */
	result = iwifi_fwapi_command_version(
		table, IWIFI_FWAPI_OPCODE_SCAN_REQUEST, 0U, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	if (version >= 12U)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Takes the request layout from the adaptive-dwell bits. */
	if (iwifi_fwapi_bit(manifest->api_changes, 4U,
			    IWIFI_FWAPI_API_ADAPTIVE_DWELL_2)) {
		selected->scan_request_layout = 8U;
	} else if (iwifi_fwapi_bit(manifest->api_changes, 4U,
				   IWIFI_FWAPI_API_ADAPTIVE_DWELL)) {
		selected->scan_request_layout = 7U;
	} else {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the station, link, key and session layouts of a split image.
 *
 * The channel context is the first layout, 40 bytes long when the image
 * numbers channels in 32 bits and 36 bytes otherwise.  The station entry is
 * the long layout when the image takes a station type.  The key is the first
 * layout unless the image asks for split MIC keys, and the session is the
 * time event unless the image has the session-protection command.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/phy-ctxt.c (iwl_mvm_phy_ctxt_apply),
 * drivers/net/wireless/intel/iwlwifi/mvm/mvm.h
 * (iwl_mvm_has_new_station_api, iwl_mvm_has_ultra_hb_channel),
 * drivers/net/wireless/intel/iwlwifi/mvm/sta.c (iwl_mvm_add_sta_cmd_size,
 * iwl_mvm_send_sta_key) and
 * drivers/net/wireless/intel/iwlwifi/mvm/time-event.c
 * (iwl_mvm_protect_session).
 */
static int
iwifi_fwapi_split_station(
	const struct intel_wifi_protocol_command_table *table,
	const struct intel_wifi_firmware_manifest *manifest,
	struct intel_wifi_fw_api *selected)
{
	uint8_t version;
	uint8_t fallback;
	int long_entry;
	int result;

	/* Refuses the newer station commands, which need the MLD path. */
	result = iwifi_fwapi_command_version(
		table, IWIFI_FWAPI_OPCODE_PEER_ENTRY, 0U, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	if (version >= IWIFI_FWAPI_NEW_STATION_VERSION)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Takes the long station entry; the short one is not encoded. */
	long_entry = iwifi_fwapi_bit(manifest->api_changes, 4U,
				     IWIFI_FWAPI_API_STATION_TYPE);
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_MULTI_QUEUE_RX)) {
		long_entry = 1;
	}
	if (!long_entry)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	selected->add_sta_layout = 48U;

	/* Refuses a channel context of the third layout on. */
	result = iwifi_fwapi_command_version(
		table, IWIFI_FWAPI_OPCODE_CHANNEL_CONTEXT, 1U, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	if (version >= 3U)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Takes the 40-byte context when channels are numbered in 32 bits. */
	selected->phy_context_layout = 1U;
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_WIDE_CHANNEL_NUMBER)) {
		selected->phy_context_layout = 2U;
	}

	/* Takes the key layout; only the first one is encoded. */
	fallback = 1U;
	if (iwifi_fwapi_bit(manifest->api_changes, 4U,
			    IWIFI_FWAPI_API_KEY_MIC_SPLIT)) {
		fallback = 2U;
	}
	result = iwifi_fwapi_command_version(
		table, IWIFI_FWAPI_OPCODE_STATION_KEY, fallback, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	if (version != 1U)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	selected->key_layout = 1U;

	/* Refuses the session-protection command; the time event is used. */
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_SESSION_COMMAND)) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}
	selected->session_layout = 2U;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the transmit, receive, country, power and beacon-filter layouts of
 * a split image.
 *
 * The first transport transmits with the long command of the first layout
 * and reports with the third response layout.  The 9000 family receives
 * through several queues with one 48-byte descriptor per frame; the 8000
 * family receives a PHY record and then the frame.  The country response is
 * the third layout unless the image reports the 802.11ax one or a newer
 * version, and the beacon filter is 60 bytes long only when the image asks.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/mvm.h (iwl_mvm_has_new_tx_api,
 * iwl_mvm_has_new_rx_api), drivers/net/wireless/intel/iwlwifi/mvm/nvm.c
 * (iwl_mvm_update_mcc), drivers/net/wireless/intel/iwlwifi/mvm/power.c
 * (iwl_mvm_beacon_filter_send_cmd, iwl_mvm_power_update_device).
 */
static int
iwifi_fwapi_split_data(
	const struct intel_wifi_protocol_command_table *table,
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_device *device,
	struct intel_wifi_fw_api *selected)
{
	uint8_t version;
	int multi_queue;
	int result;

	/* The first transport's transmit command and response. */
	selected->tx_layout = 6U;
	selected->tx_response_layout = 3U;

	/* Refuses an image whose receive path is not the adapter's. */
	multi_queue = iwifi_fwapi_bit(manifest->capabilities, 5U,
				      IWIFI_FWAPI_CAPABILITY_MULTI_QUEUE_RX);
	if (multi_queue) {
		if (device->rx_format != INTEL_WIFI_RX_MULTI_QUEUE)
			return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
		selected->rx_layout = INTEL_WIFI_FWAPI_RX_DESCRIPTOR_48;
	} else {
		if (device->rx_format != INTEL_WIFI_RX_SINGLE_QUEUE)
			return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
		selected->rx_layout = INTEL_WIFI_FWAPI_RX_PHY_PAIR;
	}

	/* Refuses a country response of a layout the driver does not decode. */
	result = iwifi_fwapi_notification_version(
		table, IWIFI_FWAPI_CLASSIC_TABLE_GROUP,
		IWIFI_FWAPI_OPCODE_COUNTRY_UPDATE, 0U, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	if (version >= 8U)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	if (iwifi_fwapi_bit(manifest->capabilities, 5U,
			    IWIFI_FWAPI_CAPABILITY_MCC_RESPONSE_11AX)) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}
	selected->mcc_response_layout = 3U;

	/* The device power command: the seventh layout only when listed. */
	result = iwifi_fwapi_command_version(
		table, IWIFI_FWAPI_OPCODE_DEVICE_POWER, 0U, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;
	selected->power_layout = 6U;
	if (version == 7U)
		selected->power_layout = 7U;

	/* The beacon filter: 60 bytes when asked, 44 bytes otherwise. */
	selected->beacon_filter_layout = 3U;
	if (iwifi_fwapi_bit(manifest->api_changes, 4U,
			    IWIFI_FWAPI_API_BEACON_FILTER_LONG)) {
		selected->beacon_filter_layout = 4U;
	}

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Finds the version a table lists for a classic command.
 *
 * A command the table does not list, or lists without a version, takes the
 * fallback.  A command listed twice makes the table ambiguous and is refused.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/img.c (iwl_fw_lookup_cmd_ver).
 */
static int
iwifi_fwapi_command_version(
	const struct intel_wifi_protocol_command_table *table,
	uint8_t opcode,
	uint8_t fallback,
	uint8_t *version)
{
	struct intel_wifi_protocol_command_version entry;
	int result;

	/* Looks the command up under the group the table lists it in. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, IWIFI_FWAPI_CLASSIC_TABLE_GROUP, opcode, &entry);

	/* An unlisted command takes the fallback. */
	if (result == INTEL_WIFI_PROTOCOL_MISSING) {
		*version = fallback;
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Refuses a table that cannot be read. */
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* A command listed without a version takes the fallback. */
	if (entry.command_version == INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION) {
		*version = fallback;
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Succeeded: reports the listed version. */
	*version = entry.command_version;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Finds the version a table lists for a notification of one group.
 *
 * The notification is looked up under its own group.  An unlisted one, or one
 * listed without a version, takes the fallback.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/img.c (iwl_fw_lookup_notif_ver).
 */
static int
iwifi_fwapi_notification_version(
	const struct intel_wifi_protocol_command_table *table,
	uint8_t group,
	uint8_t opcode,
	uint8_t fallback,
	uint8_t *version)
{
	struct intel_wifi_protocol_command_version entry;
	int result;

	/* Looks the notification up. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, group, opcode, &entry);

	/* An unlisted notification takes the fallback. */
	if (result == INTEL_WIFI_PROTOCOL_MISSING) {
		*version = fallback;
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Refuses a table that cannot be read. */
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* A notification listed without a version takes the fallback. */
	if (entry.notification_version == INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION) {
		*version = fallback;
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Succeeded: reports the listed version. */
	*version = entry.notification_version;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Reports whether a bit of an image's flag words is set: 1 when it is, 0 when
 * not.  Bit n is bit n % 32 of word n / 32.
 */
static int
iwifi_fwapi_bit(
	const uint32_t *words,
	unsigned int word_count,
	unsigned int bit)
{
	uint32_t mask;
	unsigned int word;

	/* A bit past the last word is not set. */
	word = bit / 32U;
	if (word >= word_count)
		return 0;

	/* Tests the bit in its word. */
	mask = UINT32_C(1) << (bit % 32U);
	if ((words[word] & mask) == 0U)
		return 0;

	/* The bit is set. */
	return 1;
}

/*
 * Checks one command of the image against the versions the driver encodes.
 *
 * Returns INTEL_WIFI_PROTOCOL_OK when the image lists the command as required,
 * leaves an optional one unlisted or at its version, or leaves a forbidden
 * one out.
 */
static int
iwifi_fwapi_probe_check(
	const struct intel_wifi_protocol_command_table *table,
	const uint32_t capabilities[5],
	const struct iwifi_fwapi_probe *probe)
{
	struct intel_wifi_protocol_command_version version;
	int skip;
	int result;

	/* Skips a command the driver does not send with this image. */
	if (probe->skip_capability != IWIFI_FWAPI_NO_SKIP) {
		skip = iwifi_fwapi_bit(capabilities, 5U,
				       probe->skip_capability);
		if (skip)
			return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Looks up the versions the image lists for the command. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, probe->group, probe->opcode, &version);

	/* A forbidden command must not be listed. */
	if (probe->presence == IWIFI_FWAPI_ABSENT) {
		if (result != INTEL_WIFI_PROTOCOL_MISSING)
			return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* An optional command may be left out. */
	if (probe->presence == IWIFI_FWAPI_OPTIONAL &&
	    result == INTEL_WIFI_PROTOCOL_MISSING) {
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Refuses a command that cannot be read from the table. */
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses other versions. */
	if (version.command_version != probe->command_version ||
	    version.notification_version != probe->notification_version) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* The image lists the command at the versions the driver encodes. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the rate control of an image that speaks the MLD command set.
 *
 * The firmware picks the rate when the image has the rate control capability
 * and lists the configuration command and its notification at the layouts
 * the driver encodes; otherwise the image keeps the fixed basic rate.  Only a
 * table that cannot be read is refused.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/mvm.h (iwl_mvm_has_tlc_offload).
 */
static int
iwifi_fwapi_rate_control_mld(
	const struct intel_wifi_protocol_command_table *table,
	const uint32_t capabilities[5],
	struct intel_wifi_fw_api *selected)
{
	struct intel_wifi_protocol_command_version config;
	struct intel_wifi_protocol_command_version notice;
	int offload;
	int result;

	/* Starts from no rate control. */
	selected->rate_control = INTEL_WIFI_RATE_CONTROL_NONE;
	selected->ratefw_config_layout = 0U;
	selected->ratefw_notice_layout = 0U;
	selected->ratetable_layout = 0U;

	/* An image without the capability keeps the fixed rate. */
	offload = iwifi_fwapi_bit(capabilities, 5U,
				  INTEL_WIFI_FWAPI_CAPABILITY_RATE_CONTROL);
	if (!offload)
		return INTEL_WIFI_PROTOCOL_OK;

	/* Looks up the configuration command. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, INTEL_WIFI_RATEFW_GROUP, INTEL_WIFI_RATEFW_CONFIG_OPCODE,
		&config);
	if (result == INTEL_WIFI_PROTOCOL_MISSING)
		return INTEL_WIFI_PROTOCOL_OK;
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Looks up the rate-change notification. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, INTEL_WIFI_RATEFW_GROUP, INTEL_WIFI_RATEFW_NOTICE_OPCODE,
		&notice);
	if (result == INTEL_WIFI_PROTOCOL_MISSING)
		return INTEL_WIFI_PROTOCOL_OK;
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Another layout of either keeps the fixed rate. */
	if (config.command_version != INTEL_WIFI_RATEFW_CONFIG_LAYOUT)
		return INTEL_WIFI_PROTOCOL_OK;
	if (notice.notification_version != INTEL_WIFI_RATEFW_NOTICE_LAYOUT)
		return INTEL_WIFI_PROTOCOL_OK;

	/* Succeeded: the firmware picks the rate. */
	selected->rate_control = INTEL_WIFI_RATE_CONTROL_FIRMWARE;
	selected->ratefw_config_layout = INTEL_WIFI_RATEFW_CONFIG_LAYOUT;
	selected->ratefw_notice_layout = INTEL_WIFI_RATEFW_NOTICE_LAYOUT;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the layout of the receive block-ack session command of an image
 * that speaks the MLD command set.
 *
 * The image takes receive sessions only when its table lists the command at
 * the layout the driver encodes; without it, or at another layout, the image
 * takes none and every aggregate the access point offers is declined.  Only
 * a table that cannot be read is refused.
 */
static int
iwifi_fwapi_rx_session_mld(
	const struct intel_wifi_protocol_command_table *table,
	struct intel_wifi_fw_api *selected)
{
	struct intel_wifi_protocol_command_version session;
	int result;

	/* Starts from no receive session. */
	selected->rx_session_layout = 0U;

	/* Looks up the session command. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, INTEL_WIFI_BLOCKACK_SESSION_GROUP,
		INTEL_WIFI_BLOCKACK_SESSION_OPCODE, &session);
	if (result == INTEL_WIFI_PROTOCOL_MISSING)
		return INTEL_WIFI_PROTOCOL_OK;
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Another layout takes no receive session. */
	if (session.command_version != INTEL_WIFI_BLOCKACK_SESSION_LAYOUT)
		return INTEL_WIFI_PROTOCOL_OK;

	/* Succeeded: the image takes receive sessions. */
	selected->rx_session_layout = INTEL_WIFI_BLOCKACK_SESSION_LAYOUT;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Chooses the rate control of a split image.
 *
 * These images leave the rate to the host, through the rate table command.
 * The table is read under the classic group, where the 8265 image lists
 * nothing; a command not found there takes the one layout the driver
 * encodes.  An image that claims the rate control capability, or lists
 * another layout, keeps the fixed basic rate.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (the rate table command is
 * sent in one layout whatever the table lists).
 */
static int
iwifi_fwapi_rate_control_split(
	const struct intel_wifi_protocol_command_table *table,
	const uint32_t capabilities[5],
	struct intel_wifi_fw_api *selected)
{
	uint8_t version;
	int offload;
	int result;

	/* Starts from no rate control. */
	selected->rate_control = INTEL_WIFI_RATE_CONTROL_NONE;
	selected->ratefw_config_layout = 0U;
	selected->ratefw_notice_layout = 0U;
	selected->ratetable_layout = 0U;

	/* An image whose firmware would pick the rate is not driven here. */
	offload = iwifi_fwapi_bit(capabilities, 5U,
				  INTEL_WIFI_FWAPI_CAPABILITY_RATE_CONTROL);
	if (offload)
		return INTEL_WIFI_PROTOCOL_OK;

	/* Looks up the rate table command. */
	result = iwifi_fwapi_command_version(table, INTEL_WIFI_RATETABLE_OPCODE,
					     INTEL_WIFI_RATETABLE_LAYOUT,
					     &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Another layout keeps the fixed rate. */
	if (version != INTEL_WIFI_RATETABLE_LAYOUT)
		return INTEL_WIFI_PROTOCOL_OK;

	/* Succeeded: the host picks the rate. */
	selected->rate_control = INTEL_WIFI_RATE_CONTROL_HOST;
	selected->ratetable_layout = INTEL_WIFI_RATETABLE_LAYOUT;
	return INTEL_WIFI_PROTOCOL_OK;
}
