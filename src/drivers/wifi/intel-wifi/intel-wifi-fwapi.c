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
#include "intel-wifi-init.h"
#include "intel-wifi-key.h"
#include "intel-wifi-protocol.h"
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
 * Values referenced: Linux v6.12.5
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_capa).
 */
#define IWIFI_FWAPI_CAPABILITY_SELF_LATENCY INTEL_WIFI_RUNTIME_FEATURE_BIT_SELF_LATENCY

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

static int iwifi_fwapi_capability(const uint32_t capabilities[5], unsigned int bit);
static int iwifi_fwapi_probe_check(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], const struct iwifi_fwapi_probe *probe);

/*
 * Chooses the layouts of an image from its command-version table and its
 * capability words, for one adapter.
 *
 * Only the unified, MLD image of the context-information transport is known
 * so far.  The result is complete or the image is refused: *api is written
 * only on success.
 */
int
drv_intel_wifi_fwapi_select(
	const struct intel_wifi_protocol_command_table *table,
	const uint32_t capabilities[5],
	const struct intel_wifi_device *device,
	struct intel_wifi_fw_api *api)
{
	struct intel_wifi_fw_api selected;
	size_t count;
	size_t probe_index;
	int mld;
	int result;

	/* Refuses missing arguments. */
	if (table == NULL || capabilities == NULL || device == NULL ||
	    api == NULL) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/* Refuses an adapter whose firmware is not the one unified image. */
	if (device->boot_flow != INTEL_WIFI_BOOT_UNIFIED_GEN3)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses an image without the MLD command set. */
	mld = iwifi_fwapi_capability(capabilities,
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
	kern_memset(&selected, 0, sizeof(selected));
	selected.station_api = INTEL_WIFI_STATION_API_MLD;
	selected.unified = 1U;
	selected.alive_layout = 6U;
	selected.scan_config_layout = INTEL_WIFI_SCAN_CONFIG_VERSION;
	selected.scan_request_layout = INTEL_WIFI_SCAN_REQUEST_VERSION;
	selected.phy_context_layout = INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_VERSION;
	selected.mac_config_layout = INTEL_WIFI_ASSOC_INTERFACE_SETUP_VERSION;
	selected.link_config_layout = INTEL_WIFI_ASSOC_LINK_SETUP_VERSION;
	selected.key_layout = INTEL_WIFI_KEY_COMMAND_VERSION;
	selected.tx_layout = INTEL_WIFI_TX_COMMAND_VERSION;
	selected.tx_response_layout = INTEL_WIFI_TX_NOTIFICATION_VERSION;
	selected.rx_layout = INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION;
	selected.mcc_response_layout = 6U;
	selected.power_layout = 7U;
	selected.beacon_filter_layout = 4U;
	selected.session_layout = INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION;
	selected.send_soc_config = 1U;
	selected.send_time_quota = 0U;
	selected.send_dqa_enable = 0U;
	selected.uses_paging = 0U;
	kern_memcpy(selected.capability_words, capabilities,
		    sizeof(selected.capability_words));

	/* Publishes the layouts. */
	*api = selected;

	/* Succeeded: the image speaks the layouts the encoders implement. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/* Reports whether a capability bit is set: 1 when it is, 0 when not. */
static int
iwifi_fwapi_capability(
	const uint32_t capabilities[5],
	unsigned int bit)
{
	uint32_t mask;
	unsigned int word;

	/* A bit past the last word is not set. */
	word = bit / 32U;
	if (word >= 5U)
		return 0;

	/* Bit n is bit n % 32 of word n / 32. */
	mask = UINT32_C(1) << (bit % 32U);
	if ((capabilities[word] & mask) == 0U)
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
		skip = iwifi_fwapi_capability(capabilities,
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
