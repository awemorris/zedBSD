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
};

/*
 * Chooses the layouts of an image from its command-version table, its
 * interface and capability words and its scan-channel count, for one adapter.
 */
int drv_intel_wifi_fwapi_select(const struct intel_wifi_protocol_command_table *table, const struct intel_wifi_firmware_manifest *manifest, const struct intel_wifi_device *device, struct intel_wifi_fw_api *api);

#endif
