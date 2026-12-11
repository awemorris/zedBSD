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

/*
 * The capability bit that says the firmware speaks the MAC, link and station
 * configuration commands (the MLD command set).
 *
 * Values referenced: Linux v6.12.5
 * drivers/net/wireless/intel/iwlwifi/fw/file.h (enum iwl_ucode_tlv_capa,
 * IWL_UCODE_TLV_CAPA_MLD_API_SUPPORT).
 */
#define INTEL_WIFI_FWAPI_CAPABILITY_MLD 110U

/* The command set the firmware speaks for stations and links. */
enum intel_wifi_station_api {
	INTEL_WIFI_STATION_API_LEGACY = 1,
	INTEL_WIFI_STATION_API_MLD = 2
};

/*
 * The layouts the driver encodes, chosen once for one firmware image.
 *
 * Every field holds the version of one command or notification layout, or
 * zero when the image has no such command.  An instance is filled by
 * drv_intel_wifi_fwapi_select() and then only read; it lives as long as the
 * image it describes.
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
	uint32_t capability_words[5];
};

/*
 * Chooses the layouts of an image from its command-version table and its
 * capability words, for one adapter.
 */
int drv_intel_wifi_fwapi_select(const struct intel_wifi_protocol_command_table *table, const uint32_t capabilities[5], const struct intel_wifi_device *device, struct intel_wifi_fw_api *api);

#endif
