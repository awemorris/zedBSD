/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi association commands of the two-image (8000 and 9000)
 * images.
 *
 * These images speak the older station interface: a channel context (the
 * PHY context), a MAC context per interface, a binding of the two, a
 * station entry for the access point and a time event that protects the
 * connection exchange.  This file encodes those commands from the same
 * association profile the newer images' session uses
 * (intel-wifi-assoc.h); the session engine sends them in its order.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_ASSOC_LEGACY_H
#define KERN_DRIVERS_INTEL_WIFI_ASSOC_LEGACY_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-assoc.h"

/*
 * The opcodes (classic group) and sizes of the channel context and MAC
 * context commands, and the context actions.
 *
 * The channel context is 36 bytes with the 4-byte channel record of images
 * that number channels in 8 bits (layout 1, the 8265) and 40 bytes with the
 * 8-byte record of images that number them in 32 bits (layout 2, the 9000
 * family).  The MAC context is 148 bytes in every action.  The actions are
 * add (1), modify (2) and remove (3).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (PHY_CONTEXT_CMD, MAC_CONTEXT_CMD), fw/api/phy-ctxt.h (struct
 * iwl_phy_context_cmd_v1, struct iwl_fw_channel_info_v1, struct
 * iwl_fw_channel_info, struct iwl_phy_context_cmd_tail), fw/api/mac.h
 * (struct iwl_mac_ctx_cmd) and fw/api/context.h (enum iwl_ctxt_action).
 */
#define INTEL_WIFI_ASSOC_LEGACY_PHY_OPCODE	0x08U
#define INTEL_WIFI_ASSOC_LEGACY_MAC_OPCODE	0x28U
#define INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_NARROW	1U
#define INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_WIDE	2U
#define INTEL_WIFI_ASSOC_LEGACY_PHY_SIZE_NARROW	36U
#define INTEL_WIFI_ASSOC_LEGACY_PHY_SIZE_WIDE	40U
#define INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE	148U
#define INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD	1U
#define INTEL_WIFI_ASSOC_LEGACY_ACTION_MODIFY	2U
#define INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE	3U

/*
 * One channel context command: the context's id and color, the action, the
 * 20 MHz channel, the record layout of the image, the valid transmit and
 * receive chains (bit masks), the receive chain counts while idle (static)
 * and active (dynamic), and whether one-stream reception may use both
 * chains for diversity.
 */
struct intel_wifi_assoc_legacy_phy {
	uint8_t id;
	uint8_t color;
	uint8_t action;
	uint8_t layout;
	uint8_t channel;
	uint8_t tx_chain_mask;
	uint8_t rx_chain_mask;
	uint8_t chains_static;
	uint8_t chains_dynamic;
	uint8_t rx_diversity;
};

/*
 * One MAC context command of a managed station: the context's id and color,
 * the action (add or modify), its time-sync function, the association
 * profile (addresses, acknowledgment rates, preamble, slot, QoS, beacon
 * interval and EDCA), the access point's association answer (NULL until the
 * station is associated), the protection the network asks for (CTS for
 * OFDM, and HT protection), whether HT is in use, whether the connection
 * exchange asks for coexistence priority, and the listen interval in
 * beacon intervals.
 */
struct intel_wifi_assoc_legacy_mac {
	uint8_t id;
	uint8_t color;
	uint8_t action;
	uint8_t tsf_id;
	const struct intel_wifi_assoc_profile *profile;
	const struct intel_wifi_assoc_update *update;
	uint8_t cts_protection;
	uint8_t ht_protection;
	uint8_t ht;
	uint8_t coex_high_priority;
	uint16_t listen_interval;
};

/*
 * Encodes a channel context command into payload.
 *
 * Reports INVALID for missing arguments, an action, layout, channel or
 * chain set out of range, and OVERSIZED when the payload's capacity is
 * smaller than the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_phy_encode(
	const struct intel_wifi_assoc_legacy_phy *phy,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the add or modify MAC context command of a managed station into
 * payload.
 *
 * Reports INVALID for missing arguments, another action, unusable addresses,
 * missing acknowledgment rates or out-of-range EDCA parameters, and
 * OVERSIZED when the payload's capacity is smaller than the command.  The
 * length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_mac_encode(
	const struct intel_wifi_assoc_legacy_mac *mac,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the remove MAC context command of context id and color into
 * payload: the command's full length with only the context and the action.
 *
 * Reports INVALID for missing arguments and OVERSIZED when the payload's
 * capacity is smaller than the command.  The length is returned on success
 * only.
 */
int
drv_intel_wifi_assoc_legacy_mac_remove_encode(
	uint8_t id,
	uint8_t color,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

#endif
