/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi radio capabilities for the common WLAN layer.
 *
 * The driver describes its radio to the common layer once, before the
 * station opens: the amendments each band supports, in the 802.11 field
 * formats, and the features the firmware leaves to the host.  This module
 * builds that description from the module's NVM, the adapter's row and the
 * firmware's choices.  It takes no lock and allocates nothing.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_CAPS_H
#define KERN_DRIVERS_INTEL_WIFI_CAPS_H

#include <stdint.h>

#include <kern/net/wlan-link.h>

#include "intel-wifi-protocol.h"

/* The results of the capability builder. */
enum intel_wifi_caps_result {
	INTEL_WIFI_CAPS_OK = 0,
	INTEL_WIFI_CAPS_INVALID = 1,
	INTEL_WIFI_CAPS_UNSUPPORTED = 2
};

/*
 * What the capability builder needs to know.
 *
 * nvm is the decoded NVM (bands, amendments, chains, MIMO).  max_width_mhz
 * is the widest channel the adapter supports (80 or 160).
 * firmware_rate_control says the firmware chooses rates and starts transmit
 * block-ack sessions itself; host_tx_blockack says the host starts them;
 * firmware_reorder says received frames carry the firmware's reorder word;
 * tx_done says the driver reports every data frame's completion once.  The
 * input is borrowed for the call only.
 */
struct intel_wifi_caps_input {
	const struct intel_wifi_protocol_nvm *nvm;
	uint16_t max_width_mhz;
	uint8_t firmware_rate_control;
	uint8_t host_tx_blockack;
	uint8_t firmware_reorder;
	uint8_t tx_done;
	uint8_t reserved[2];
};

int
drv_intel_wifi_caps_build(
	const struct intel_wifi_caps_input *input,
	struct wlan_radio_capabilities *capabilities);

#endif
