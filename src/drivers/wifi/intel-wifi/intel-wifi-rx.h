/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi receive notifications contract: the API 89 image's, the 9000
 * family's and the 8000 family's layouts.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RX_H
#define KERN_DRIVERS_INTEL_WIFI_RX_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"

/*
 * The received-frame notification.
 *
 * Every received 802.11 frame arrives as this notification: a 64-byte
 * descriptor, then the frame, at most 4032 bytes, as the descriptor's first
 * 16-bit word says.  The receive buffer may hold bytes after the frame; they
 * are not part of it.  Version 5 is the one the pinned API 89 image lists.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (opcode 0xc1 of family
 * 0) and drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (struct
 * iwl_rx_mpdu_desc).
 */
#define INTEL_WIFI_RX_FRAME_FAMILY 0U
#define INTEL_WIFI_RX_FRAME_OPCODE 0xc1U
#define INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION 5U

/*
 * The received-frame notification of the core 107 images (version 9), and
 * the band value of a delivery whose decoder does not read the band.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (struct iwl_rx_mpdu_desc,
 * the version-9 notification) and fw/api/phy-ctxt.h (PHY_BAND_5, PHY_BAND_24
 * and PHY_BAND_6).
 */
#define INTEL_WIFI_RX_FRAME_NOTIFICATION_V9_VERSION 9U
#define INTEL_WIFI_RX_BAND_UNKNOWN 0xffU
#define INTEL_WIFI_RX_FRAME_DESCRIPTOR_SIZE 64U
#define INTEL_WIFI_RX_FRAME_BODY_MAX 4032U

/*
 * The first-generation receive notifications.
 *
 * The 9000 family's frame notification has a 48-byte descriptor of the same
 * shape as the 64-byte one up to byte 20, with the energies, the channel, the
 * air clock and the TSF from byte 32 instead of 40.  The 8000 family sends a
 * PHY notification (opcode 0xc0, 68 bytes) before each frame notification;
 * the frame notification then carries a 4-byte head (the frame length and an
 * assist word), the frame and a 32-bit status word.  The PHY notification
 * holds the device clock at byte 4, the TSF at byte 8, the channel at byte 22
 * and the energies of antennas A and B at bytes 28 and 29.  The assist word
 * marks a frame of an aggregate with bit 14.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/rx.h
 * (struct iwl_rx_mpdu_desc with struct iwl_rx_mpdu_desc_v1, struct
 * iwl_rx_phy_info, IWL_RX_INFO_ENERGY_ANT_ABC_IDX, struct
 * iwl_rx_mpdu_res_start, enum iwl_csum_rx_assist_info) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (REPLY_RX_PHY_CMD,
 * REPLY_RX_MPDU_CMD).
 */
#define INTEL_WIFI_RX_FRAME_DESCRIPTOR_48_SIZE 48U
#define INTEL_WIFI_RX_PHY_OPCODE 0xc0U
#define INTEL_WIFI_RX_PHY_SIZE 68U
#define INTEL_WIFI_RX_PAIR_HEAD_SIZE 4U
#define INTEL_WIFI_RX_PAIR_STATUS_SIZE 4U

/*
 * The radio information of the last PHY notification of the 8000 family,
 * for the frame notification after it: the clocks, the signal, the channel,
 * and the PHY flags and rate word as the firmware gave them.  valid is set
 * once one was stored in the firmware epoch generation.
 */
struct intel_wifi_rx_phy {
	uint64_t tsf;
	uint32_t generation;
	uint32_t device_clock;
	uint32_t rate_flags;
	int32_t rssi_dbm;
	uint16_t phy_flags;
	uint8_t channel;
	uint8_t valid;
};

/* How a delivered frame was protected: zedBSD's own codes. */
#define INTEL_WIFI_RX_PROTECTION_NONE 0U
#define INTEL_WIFI_RX_PROTECTION_CCMP 1U

/* The results of the receive decoder. */
enum intel_wifi_rx_result {
	INTEL_WIFI_RX_OK = 0,
	INTEL_WIFI_RX_INVALID = 1,
	INTEL_WIFI_RX_UNSUPPORTED = 2,
	INTEL_WIFI_RX_TRUNCATED = 3,
	INTEL_WIFI_RX_OVERSIZED = 4,
	INTEL_WIFI_RX_FAILED = 5,
	INTEL_WIFI_RX_DUPLICATE = 6,
	INTEL_WIFI_RX_BUFFER_TOO_SMALL = 7,
	INTEL_WIFI_RX_STALE = 8
};

/*
 * One decoded received frame with its radio information and protection.
 *
 * The frame pointer refers to the caller-owned output buffer.  reorder is
 * the descriptor's reorder word (the receive block-ack session, the frame's
 * and the next expected sequence number) when reorder_valid is set; the
 * 8000 family's frame notification has none.
 */
struct intel_wifi_rx_delivery {
	const uint8_t *frame;
	size_t length;
	uint64_t packet_number;
	uint64_t tsf;
	uint32_t air_start_clock;
	uint32_t status;
	uint32_t reorder;
	int32_t rssi_dbm;
	uint8_t channel;
	uint8_t cipher;
	uint8_t decrypted;
	uint8_t key_index;
	uint8_t tsf_valid;
	uint8_t reorder_valid;

	/*
	 * The band the frame arrived on, bits 7:6 of the MAC, PHY and band
	 * byte: 0 is 5 GHz, 1 is 2.4 GHz, 2 is 6 GHz.
	 * INTEL_WIFI_RX_BAND_UNKNOWN when the decoder does not read it (every
	 * path that zero-fills a delivery sets it).
	 */
	uint8_t band;

	/*
	 * The rate word of the descriptor in format 2 (converted from format 3
	 * for notification version 6 and later), 0 for a decoder that does not
	 * read it (the pair decoder).
	 */
	uint32_t rate_flags;
};

/*
 * Accepts an image whose received-frame layout is 5 or 9; the decoders read
 * the rate word through drv_intel_wifi_rate_to_v2(), format 3 from version 6.
 */
int
drv_intel_wifi_rx_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_rx_mpdu_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu);

int
drv_intel_wifi_rx_mpdu_decode_48(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu);

int
drv_intel_wifi_rx_phy_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_rx_phy *phy);

int
drv_intel_wifi_rx_mpdu_decode_pair(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	const struct intel_wifi_rx_phy *phy,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu);

#endif
