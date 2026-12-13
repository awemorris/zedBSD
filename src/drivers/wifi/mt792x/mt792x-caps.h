/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MT792x radio capabilities for the common WLAN layer, and the station
 * record values one association needs.
 *
 * The firmware reports what the radio can do (bands, streams, widths) in its
 * NIC capability answer.  This module turns that answer into the 802.11
 * field formats the WLAN layer advertises, and turns what an association
 * agreed into the values the station-record commands carry.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_CAPS_H
#define KERN_DRIVERS_MT792X_CAPS_H

#include <stdint.h>

#include <kern/net/wlan-link.h>

#include "mt792x-devices.h"

/*
 * What the firmware said about the radio (the NIC capability answer).
 *
 * Filled by drv_mt792x_cmd_nic_capability_parse(); zero means "not
 * reported".  tx_streams and rx_streams are 1..4; has_* are 0 or 1.
 */
struct mt792x_nic_caps {
	uint8_t mac_address[6];
	uint8_t has_mac_address;
	uint8_t has_2ghz;
	uint8_t has_5ghz;
	uint8_t has_6ghz;
	uint8_t tx_streams;
	uint8_t rx_streams;
	uint8_t has_160mhz;
	uint8_t has_he;
	uint8_t reserved[2];
	uint64_t chip_capabilities;
};

/* The PHY modes a station record enables, as bits of phy_modes. */
#define MT792X_PHY_CCK 0x01U
#define MT792X_PHY_OFDM 0x02U
#define MT792X_PHY_HT 0x04U
#define MT792X_PHY_VHT 0x08U
#define MT792X_PHY_HE 0x10U

/*
 * What the station record of the access point carries for one link.
 *
 * Built from the WLAN layer's link and the radio; read by the station-record
 * builder.  width_code uses WLAN_LINK_WIDTH_*; band WLAN_BAND_*.
 */
struct mt792x_sta_caps {
	uint8_t band;
	uint8_t phy_modes;
	uint8_t width_code;
	uint8_t nss;
	uint8_t ampdu_exponent;
	uint8_t mpdu_density_code;
	uint8_t ldpc;
	uint8_t stbc;
	uint16_t legacy_rates;
	uint16_t ht_capability_info;
	uint8_t ht_mcs[2];
	uint16_t vht_mcs_map;
	uint32_t vht_capability_info;
	uint16_t he_mcs_80;
	uint16_t he_mcs_160;
	uint8_t he_mac[6];
	uint8_t he_phy[11];
	uint8_t qos;
};

/*
 * Builds the radio description the driver registers before the station
 * opens.
 *
 * flags: WMM, TX_BA_HOST, RX_BA and TX_DONE; rx_ba_window_max 64.  Per band
 * the radio supports: HT on 2.4 and 5 GHz, VHT on 5 GHz, HE on both when
 * has_he; streams from the answer (capped at 2); 160 MHz only when the
 * row's max_width_code allows it and has_160mhz; LDPC and receive STBC as
 * the row says; the smallest A-MSDU; no beamformee, no MU, no TWT.
 * Returns 0 with *out written; EINVAL for NULL, zero streams or no band.
 */
int drv_mt792x_caps_radio(const struct mt792x_device *row,
	const struct mt792x_nic_caps *nic, struct wlan_radio_capabilities *out);

/*
 * Derives the access point's station record values from an agreed link.
 *
 * band is the link's band (from its primary channel: 1..14 is 2.4 GHz).
 * width_code is the link's after regulatory narrowing (the caller passes the
 * narrowed link).  The link does not carry the access point's HE capability
 * bytes, so for an HE link the HE MCS maps are copied, he_phy[0] gets the
 * channel width bits of width_code, he_phy[1] gets LDPC Coding In Payload
 * (0x20, IEEE Std 802.11-2020 HE PHY Capabilities) when the link has
 * WLAN_LINK_LDPC, and every other he_mac and he_phy byte is 0, so the
 * firmware uses no DCM, STBC or A-MPDU length extension toward the access
 * point.  Returns 0; EINVAL for NULL, an unknown mode or a band the radio
 * does not have.
 */
int drv_mt792x_caps_sta(const struct mt792x_nic_caps *nic,
	const struct wlan_link_capabilities *link, struct mt792x_sta_caps *out);

/*
 * The station record values of a legacy association (no link registered):
 * CCK and OFDM on 2.4 GHz, OFDM on 5 GHz, the given legacy rate bits.
 */
int drv_mt792x_caps_sta_legacy(uint8_t band, uint16_t legacy_rates,
	struct mt792x_sta_caps *out);

#endif
