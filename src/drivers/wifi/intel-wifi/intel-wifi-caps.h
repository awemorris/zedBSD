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

#include <drivers/kapi/net/wlan-link.h>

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
 * tx_done says the driver reports every data frame's completion once.
 * describe_he (0 or 1) asks for the HE capabilities of the 5 GHz band (and
 * of the 2.4 GHz band, at 20 MHz) when the NVM allows 802.11ax; the driver
 * sets it only when it sets up HE links and the regulatory domain does not
 * forbid 802.11ax.  The input is borrowed for the call only.
 */
struct intel_wifi_caps_input {
	const struct intel_wifi_protocol_nvm *nvm;
	uint16_t max_width_mhz;
	uint8_t firmware_rate_control;
	uint8_t host_tx_blockack;
	uint8_t firmware_reorder;
	uint8_t tx_done;
	uint8_t describe_he;
	uint8_t reserved;
};

int
drv_intel_wifi_caps_build(
	const struct intel_wifi_caps_input *input,
	struct wlan_radio_capabilities *capabilities);

/* Why a 20 MHz sub-channel does not let a link run at the width asked. */
enum intel_wifi_caps_regulatory_reason {
	INTEL_WIFI_CAPS_REGULATORY_NONE = 0,
	INTEL_WIFI_CAPS_REGULATORY_ABSENT = 1,
	INTEL_WIFI_CAPS_REGULATORY_UNUSABLE = 2,
	INTEL_WIFI_CAPS_REGULATORY_WIDTH_BIT = 3,
	INTEL_WIFI_CAPS_REGULATORY_DOMAIN = 4
};

/*
 * What the regulatory width decision needs to know.
 *
 * channels and words are parallel arrays of count entries: the 5 GHz
 * channels in the order of the regulatory words, and their channel words
 * (the country answer's under the firmware's regulatory domain, else the
 * NVM's).  domain_valid says whether domain_capability, the capability word
 * of the country answer (version 6 layout), applies; without it the domain
 * allows every width.  primary_channel, center_channel and width_code (a
 * WLAN_LINK_WIDTH_ code) describe the link the association agreed.  The
 * input is borrowed for the call only.
 */
struct intel_wifi_caps_regulatory_input {
	const struct intel_wifi_protocol_channel *channels;
	const uint32_t *words;
	size_t count;
	uint16_t domain_capability;
	uint8_t domain_valid;
	uint8_t primary_channel;
	uint8_t center_channel;
	uint8_t width_code;
	uint8_t reserved[2];
};

/*
 * The widest link the regulatory words allow, and the first 20 MHz
 * sub-channel that stopped the width asked (0 and NONE when nothing did)
 * with its reason.
 */
struct intel_wifi_caps_regulatory_output {
	uint8_t width_code;
	uint8_t center_channel;
	uint8_t limit_channel;
	uint8_t limit_reason;
};

/*
 * How many usable 5 GHz channels carry each of the flags a log reports:
 * those that allow active scanning (the others are passive, no initiating
 * radiation), those that need radar detection and those for indoor use.
 */
struct intel_wifi_caps_regulatory_summary {
	uint16_t usable;
	uint16_t active;
	uint16_t passive;
	uint16_t radar;
	uint16_t indoor;
	uint16_t reserved;
};

int
drv_intel_wifi_caps_regulatory_width(
	const struct intel_wifi_caps_regulatory_input *input,
	struct intel_wifi_caps_regulatory_output *output);

int
drv_intel_wifi_caps_regulatory_summarize(
	const uint32_t *words,
	size_t count,
	struct intel_wifi_caps_regulatory_summary *summary);

#endif
