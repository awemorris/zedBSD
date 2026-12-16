/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MT792x radio capabilities and station record values.
 *
 * Declared in mt792x-caps.h.  The radio description follows the chip row and
 * the firmware's answer: HT on both bands, VHT on 5 GHz and a modest HE
 * (no beamformee, no multi-user, no target wake time, no uplink OFDMA, no
 * PPE thresholds).  The 2.4 GHz band announces 20 MHz only, because the WLAN
 * layer keeps every 2.4 GHz link at 20 MHz and its coexistence rules never
 * apply.  Receive A-MSDU stays at the smallest size.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/net/wlan-link.h>

#include "mt792x-caps.h"

/*
 * The fields of the HT Capabilities element.
 *
 * HT Capabilities Information: LDPC coding (bit 0), the 20/40 MHz channel
 * width set (bit 1), SM power save in bits 2-3 (3: disabled), short guard
 * interval at 20 MHz (bit 5) and at 40 MHz (bit 6), transmit STBC (bit 7),
 * receive STBC in bits 8-9 (1: one spatial stream); bit 11 (maximum A-MSDU
 * 7935) stays clear.  A-MPDU Parameters: maximum A-MPDU length exponent in
 * bits 0-1 (3: 65535 bytes), minimum MPDU start spacing in bits 2-4 (0: no
 * restriction).  Supported MCS Set: bit 0 of the transmit parameters says
 * the transmit set is defined, bit 1 that it differs from the receive set,
 * and bits 2-3 hold the number of transmit streams minus one.
 *
 * Values referenced: IEEE Std 802.11-2020 (section numbers unverified)
 * (HT Capabilities element: HT Capabilities Information, A-MPDU Parameters
 * and Supported MCS Set fields).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mac80211.c (mt76_init_sband and
 * mt76_init_stream_cap: 20/40 MHz, short guard interval, receive STBC 1,
 * transmit STBC with more than one stream, A-MPDU factor 64K, MCS bitmask of
 * 0xff per stream).
 */
#define CAPS_HT_LDPC 0x0001U
#define CAPS_HT_WIDTH_40 0x0002U
#define CAPS_HT_SM_POWER_SAVE_DISABLED 0x000cU
#define CAPS_HT_SHORT_GI_20 0x0020U
#define CAPS_HT_SHORT_GI_40 0x0040U
#define CAPS_HT_TX_STBC 0x0080U
#define CAPS_HT_RX_STBC_ONE 0x0100U
#define CAPS_HT_AMPDU_EXPONENT_64K 0x03U
#define CAPS_HT_TX_MCS_DEFINED 0x01U
#define CAPS_HT_TX_MCS_DIFFERENT 0x02U
#define CAPS_HT_TX_STREAMS_SHIFT 2U

/*
 * The fields of the VHT Capabilities element.
 *
 * VHT Capabilities Information: maximum MPDU length in bits 0-1 (0: 3895,
 * 1: 7991, 2: 11454), supported channel width set in bits 2-3 (1: 160 MHz),
 * receive LDPC (bit 4), short guard interval at 80 MHz (bit 5) and at 160 MHz
 * (bit 6), transmit STBC (bit 7), receive STBC in bits 8-10 (1: one spatial
 * stream), maximum A-MPDU length exponent in bits 23-25, receive and
 * transmit antenna pattern consistency in bits 28 and 29.  The MCS map has
 * two bits per spatial stream: 2 for MCS 0-9, 3 for not supported.
 *
 * Values referenced: IEEE Std 802.11-2020 (section numbers unverified)
 * (VHT Capabilities element: VHT Capabilities Information and Supported
 * VHT-MCS and NSS Set fields).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mac80211.c (mt76_init_sband,
 * mt76_init_stream_cap) and mt7921/init.c (160 MHz and its short guard
 * interval; the largest A-MPDU exponent).
 */
#define CAPS_VHT_MPDU_7991 0x00000001U
#define CAPS_VHT_MPDU_11454 0x00000002U
#define CAPS_VHT_WIDTH_160 0x00000004U
#define CAPS_VHT_RX_LDPC 0x00000010U
#define CAPS_VHT_SHORT_GI_80 0x00000020U
#define CAPS_VHT_SHORT_GI_160 0x00000040U
#define CAPS_VHT_TX_STBC 0x00000080U
#define CAPS_VHT_RX_STBC_ONE 0x00000100U
#define CAPS_VHT_AMPDU_EXPONENT_SHIFT 23U
#define CAPS_VHT_AMPDU_EXPONENT_MAX 0x03800000U
#define CAPS_VHT_RX_ANTENNA_PATTERN 0x10000000U
#define CAPS_VHT_TX_ANTENNA_PATTERN 0x20000000U
#define CAPS_VHT_MCS_0_9 2U
#define CAPS_VHT_MCS_NONE 3U

/*
 * The MPDU lengths that choose the VHT maximum MPDU length code.
 *
 * Values referenced: IEEE Std 802.11-2020 (VHT Capabilities Information:
 * Maximum MPDU Length subfield).
 */
#define CAPS_MPDU_LENGTH_7991 7991U
#define CAPS_MPDU_LENGTH_11454 11454U

/*
 * The fields of the HE Capabilities element that this radio sets.  Every bit
 * not named here is clear.
 *   - MAC byte 0: HTC HE support.  Byte 1: trigger frame MAC padding of 16
 *     us.  Byte 3: operating mode indication control, maximum A-MPDU length
 *     exponent extension 3.  Byte 4: A-MSDU in A-MPDU.
 *   - PHY byte 0: channel width set (40 MHz in 2.4 GHz is not set because
 *     the 2.4 GHz band is 20 MHz; 40/80 MHz in 5 GHz; 160 MHz in 5 GHz) and
 *     the 242-tone RU mapping of the band.
 *   - PHY byte 1: device class A, LDPC coding in payload, HE-LTF and guard
 *     interval 0.8 us for HE PPDUs.  Byte 2: 4x LTF with 3.2 us guard
 *     interval, STBC transmit and receive under 80 MHz.  Byte 3: DCM
 *     constellation QPSK for transmit and receive.  Byte 6: partial
 *     bandwidth extended range.  Byte 7: 4x LTF and 0.8 us guard interval
 *     for SU and MU PPDUs.  Byte 8: 20 MHz in 40 MHz HE PPDU in 2.4 GHz;
 *     with 160 MHz, 20 MHz and 80 MHz in a 160 MHz PPDU; DCM maximum RU 484.
 *     Byte 9: 1024-QAM transmit and receive in less than 242-tone RUs,
 *     nominal packet padding 16 us (the PPE thresholds are not present).
 *
 * Values referenced: Linux 7.2 include/linux/ieee80211-he.h (the HE MAC and
 * PHY capability bit values; GPL-2.0-only, used as data) and Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/main.c (which bits the station
 * of this chip family sets); IEEE Std 802.11-2020 (HE Capabilities element,
 * section numbers unverified).
 */
#define CAPS_HE_MAC0_HTC_HE 0x01U
#define CAPS_HE_MAC1_TF_PAD_16US 0x08U
#define CAPS_HE_MAC3_OM_CONTROL 0x02U
#define CAPS_HE_MAC3_AMPDU_EXPONENT_EXT_3 0x18U
#define CAPS_HE_MAC4_AMSDU_IN_AMPDU 0x40U
#define CAPS_HE_PHY0_WIDTH_40_IN_2G 0x02U
#define CAPS_HE_PHY0_WIDTH_40_80_IN_5G 0x04U
#define CAPS_HE_PHY0_WIDTH_160_IN_5G 0x08U
#define CAPS_HE_PHY0_WIDTH_MASK 0x1eU
#define CAPS_HE_PHY0_RU_MAPPING_IN_2G 0x20U
#define CAPS_HE_PHY0_RU_MAPPING_IN_5G 0x40U
#define CAPS_HE_PHY1_DEVICE_CLASS_A 0x10U
#define CAPS_HE_PHY1_LDPC_IN_PAYLOAD 0x20U
#define CAPS_HE_PHY1_LTF_GI_0_8US 0x40U
#define CAPS_HE_PHY2_NDP_4X_LTF 0x02U
#define CAPS_HE_PHY2_STBC_TX_UNDER_80 0x04U
#define CAPS_HE_PHY2_STBC_RX_UNDER_80 0x08U
#define CAPS_HE_PHY3_DCM_TX_QPSK 0x02U
#define CAPS_HE_PHY3_DCM_RX_QPSK 0x10U
#define CAPS_HE_PHY6_PARTIAL_BW_EXT_RANGE 0x20U
#define CAPS_HE_PHY7_SU_MU_4X_LTF_0_8US 0x04U
#define CAPS_HE_PHY8_20MHZ_IN_40MHZ_IN_2G 0x02U
#define CAPS_HE_PHY8_20MHZ_IN_160MHZ 0x04U
#define CAPS_HE_PHY8_80MHZ_IN_160MHZ 0x08U
#define CAPS_HE_PHY8_DCM_MAX_RU_484 0x40U
#define CAPS_HE_PHY9_TX_1024_QAM 0x04U
#define CAPS_HE_PHY9_RX_1024_QAM 0x08U
#define CAPS_HE_PHY9_PADDING_16US 0x80U

/*
 * The HE MCS map: two bits per spatial stream, 2 for MCS 0-11 and 3 for not
 * supported.
 *
 * Values referenced: IEEE Std 802.11-2020 (HE-MCS Map field, section number
 * unverified) and Linux 7.2 include/linux/ieee80211-he.h
 * (IEEE80211_HE_MCS_SUPPORT_0_11, IEEE80211_HE_MCS_NOT_SUPPORTED).
 */
#define CAPS_HE_MCS_0_11 2U
#define CAPS_HE_MCS_NONE 3U

/* The largest reorder window this driver accepts in a receive session. */
#define CAPS_RX_BA_WINDOW 64U

/* The most spatial streams this driver describes. */
#define CAPS_STREAMS_MAX 2U

/* The numbers of the first and last 2.4 GHz channels, and the 5 GHz range. */
#define CAPS_CHANNEL_2GHZ_LAST 14U
#define CAPS_CHANNEL_5GHZ_FIRST 36U
#define CAPS_CHANNEL_5GHZ_LAST 177U

/* The legacy rate bits a station record carries (twelve rates). */
#define CAPS_LEGACY_RATES_MASK 0x0fffU

/* The number of spatial streams a map can name. */
#define CAPS_MAP_STREAMS 8U

static unsigned caps_stream_count(uint8_t streams);
static uint16_t caps_mcs_map(unsigned streams, unsigned supported_code, unsigned none_code);
static void caps_band_ht(struct wlan_radio_band_capabilities *band, unsigned band_index, const struct mt792x_device *row, unsigned rx_streams, unsigned tx_streams);
static void caps_band_vht(struct wlan_radio_band_capabilities *band, int wide, const struct mt792x_device *row, unsigned rx_streams, unsigned tx_streams);
static void caps_band_he(struct wlan_radio_band_capabilities *band, unsigned band_index, int wide, const struct mt792x_device *row, unsigned rx_streams, unsigned tx_streams);
static int caps_band_of_channel(uint8_t channel);

/*
 * Builds the radio description the driver registers.
 *
 * Streams are capped at two.  The 160 MHz width is described only when the
 * chip row allows it and the firmware reports it.
 */
int
drv_mt792x_caps_radio(
	const struct mt792x_device *row,
	const struct mt792x_nic_caps *nic,
	struct wlan_radio_capabilities *out)
{
	struct wlan_radio_capabilities built;
	unsigned rx_streams;
	unsigned tx_streams;
	int wide;

	/* Refuses missing arguments. */
	if (row == NULL)
		return EINVAL;
	if (nic == NULL)
		return EINVAL;
	if (out == NULL)
		return EINVAL;

	/* Refuses an answer without a stream in either direction. */
	rx_streams = caps_stream_count(nic->rx_streams);
	tx_streams = caps_stream_count(nic->tx_streams);
	if (rx_streams == 0U)
		return EINVAL;
	if (tx_streams == 0U)
		return EINVAL;

	/* Refuses an answer without a band. */
	if (nic->has_2ghz == 0 && nic->has_5ghz == 0)
		return EINVAL;

	/* 160 MHz needs both the chip row and the firmware. */
	wide = 0;
	if (row->max_width_code >= WLAN_LINK_WIDTH_160 && nic->has_160mhz != 0)
		wide = 1;

	/* Starts the description with the features of the whole radio. */
	kern_memset(&built, 0, sizeof(built));
	built.flags = WLAN_RADIO_CAP_WMM | WLAN_RADIO_CAP_TX_BA_HOST |
		      WLAN_RADIO_CAP_RX_BA | WLAN_RADIO_CAP_TX_DONE;

	/*
	 * Connac2 firmware watches the access point's beacons once the
	 * association sent the beacon filter (mt792x-radio.c) and reports the
	 * loss itself, so the WLAN layer does not time the beacons out.
	 * Connac3 has no such command here yet and keeps the host's watch.
	 */
	if (row->gen == MT792X_GEN_CONNAC2)
		built.flags |= WLAN_RADIO_CAP_BEACON_FILTER;
	built.rx_ba_window_max = CAPS_RX_BA_WINDOW;

	/* Describes the 2.4 GHz band: HT, and HE when the firmware has it. */
	if (nic->has_2ghz != 0) {
		caps_band_ht(&built.band[WLAN_BAND_2GHZ], WLAN_BAND_2GHZ, row, rx_streams, tx_streams);
		if (nic->has_he != 0)
			caps_band_he(&built.band[WLAN_BAND_2GHZ], WLAN_BAND_2GHZ, 0, row, rx_streams, tx_streams);
	}

	/* Describes the 5 GHz band: HT, VHT, and HE when the firmware has it. */
	if (nic->has_5ghz != 0) {
		caps_band_ht(&built.band[WLAN_BAND_5GHZ], WLAN_BAND_5GHZ, row, rx_streams, tx_streams);
		caps_band_vht(&built.band[WLAN_BAND_5GHZ], wide, row, rx_streams, tx_streams);
		if (nic->has_he != 0)
			caps_band_he(&built.band[WLAN_BAND_5GHZ], WLAN_BAND_5GHZ, wide, row, rx_streams, tx_streams);
	}

	/* Publishes the description. */
	*out = built;

	/* Succeeded: out describes the radio. */
	return 0;
}

/*
 * Derives the access point's station record values from an agreed link.
 *
 * The link carries what both ends support, so the capability words here
 * are rebuilt from it: they describe the access point to the firmware as
 * far as the link knows it.
 */
int
drv_mt792x_caps_sta(
	const struct mt792x_nic_caps *nic,
	const struct wlan_link_capabilities *link,
	struct mt792x_sta_caps *out)
{
	struct mt792x_sta_caps built;
	unsigned nss;
	int band;

	/* Refuses missing arguments. */
	if (nic == NULL)
		return EINVAL;
	if (link == NULL)
		return EINVAL;
	if (out == NULL)
		return EINVAL;

	/* Refuses a mode that is not one of the four. */
	if (link->mode < WLAN_LINK_LEGACY || link->mode > WLAN_LINK_HE)
		return EINVAL;

	/* Refuses a width this module does not know. */
	if (link->width_code > WLAN_LINK_WIDTH_160)
		return EINVAL;

	/* Finds the band of the primary channel and refuses a band the radio lacks. */
	band = caps_band_of_channel(link->primary_channel);
	if (band < 0)
		return EINVAL;
	if (band == WLAN_BAND_2GHZ && nic->has_2ghz == 0)
		return EINVAL;
	if (band == WLAN_BAND_5GHZ && nic->has_5ghz == 0)
		return EINVAL;

	/* VHT exists on 5 GHz only, and HE needs the radio to have it. */
	if (band == WLAN_BAND_2GHZ && link->mode == WLAN_LINK_VHT)
		return EINVAL;
	if (link->mode == WLAN_LINK_HE && nic->has_he == 0)
		return EINVAL;

	/* Takes the spatial streams of the link, at most what the radio transmits. */
	nss = link->tx_nss;
	if (link->mode != WLAN_LINK_LEGACY && nss == 0U)
		return EINVAL;
	if (nss == 0U)
		nss = 1U;
	if (nic->tx_streams != 0 && nss > nic->tx_streams)
		nss = nic->tx_streams;

	/* Starts the record from zero and copies what the link states. */
	kern_memset(&built, 0, sizeof(built));
	built.band = (uint8_t)band;
	built.width_code = link->width_code;
	built.nss = (uint8_t)nss;
	built.ampdu_exponent = (uint8_t)(link->ampdu_exponent & 0x07U);
	built.mpdu_density_code = (uint8_t)(link->mpdu_density_code & 0x07U);
	built.legacy_rates = (uint16_t)(link->legacy_rates & CAPS_LEGACY_RATES_MASK);
	if ((link->flags & WLAN_LINK_QOS) != 0U)
		built.qos = 1;
	if ((link->flags & WLAN_LINK_LDPC) != 0U)
		built.ldpc = 1;
	if ((link->flags & WLAN_LINK_TX_STBC) != 0U)
		built.stbc = 1;

	/* Names the PHY modes the amendment of the link enables. */
	built.phy_modes = MT792X_PHY_OFDM;
	if (band == WLAN_BAND_2GHZ)
		built.phy_modes |= MT792X_PHY_CCK;
	if (link->mode >= WLAN_LINK_HT)
		built.phy_modes |= MT792X_PHY_HT;
	if (link->mode >= WLAN_LINK_VHT && band == WLAN_BAND_5GHZ)
		built.phy_modes |= MT792X_PHY_VHT;
	if (link->mode == WLAN_LINK_HE)
		built.phy_modes |= MT792X_PHY_HE;

	/* Builds the HT capability word the access point is described with. */
	if (link->mode >= WLAN_LINK_HT) {
		built.ht_capability_info = CAPS_HT_SM_POWER_SAVE_DISABLED;
		if (built.ldpc != 0)
			built.ht_capability_info |= CAPS_HT_LDPC;
		if (link->width_code >= WLAN_LINK_WIDTH_40)
			built.ht_capability_info |= CAPS_HT_WIDTH_40;
		if ((link->flags & WLAN_LINK_SGI_20) != 0U)
			built.ht_capability_info |= CAPS_HT_SHORT_GI_20;
		if ((link->flags & WLAN_LINK_SGI_40) != 0U)
			built.ht_capability_info |= CAPS_HT_SHORT_GI_40;
		if (built.stbc != 0)
			built.ht_capability_info |= CAPS_HT_RX_STBC_ONE;
		built.ht_mcs[0] = link->ht_tx_mcs[0];
		built.ht_mcs[1] = link->ht_tx_mcs[1];
	}

	/* Builds the VHT capability word and MCS map. */
	if ((built.phy_modes & MT792X_PHY_VHT) != 0) {
		if (link->max_mpdu_length >= CAPS_MPDU_LENGTH_11454) {
			built.vht_capability_info |= CAPS_VHT_MPDU_11454;
		} else if (link->max_mpdu_length >= CAPS_MPDU_LENGTH_7991) {
			built.vht_capability_info |= CAPS_VHT_MPDU_7991;
		}
		if (link->width_code == WLAN_LINK_WIDTH_160)
			built.vht_capability_info |= CAPS_VHT_WIDTH_160;
		if (built.ldpc != 0)
			built.vht_capability_info |= CAPS_VHT_RX_LDPC;
		if ((link->flags & WLAN_LINK_SGI_80) != 0U)
			built.vht_capability_info |= CAPS_VHT_SHORT_GI_80;
		if ((link->flags & WLAN_LINK_SGI_160) != 0U)
			built.vht_capability_info |= CAPS_VHT_SHORT_GI_160;
		if (built.stbc != 0)
			built.vht_capability_info |= CAPS_VHT_RX_STBC_ONE;
		built.vht_capability_info |= (uint32_t)built.ampdu_exponent << CAPS_VHT_AMPDU_EXPONENT_SHIFT;
		built.vht_mcs_map = link->vht_tx_mcs_map;
	}

	/*
	 * Builds the HE capabilities of the access point: the MCS maps and the
	 * capability bytes of the link, with the channel width bits of PHY
	 * byte 0 replaced by those of the narrowed width so that the
	 * regulatory narrowing holds.
	 *
	 * Value(s) referenced: IEEE Std 802.11-2020 HE PHY Capabilities
	 * (Channel Width Set, bits 1 to 4 of byte 0).
	 */
	if ((built.phy_modes & MT792X_PHY_HE) != 0) {
		built.he_mcs_80 = link->he_tx_mcs_map_80;
		built.he_mcs_160 = link->he_tx_mcs_map_160;
		kern_memcpy(built.he_mac, link->he_mac_capabilities, sizeof(built.he_mac));
		kern_memcpy(built.he_phy, link->he_phy_capabilities, sizeof(built.he_phy));
		built.he_phy[0] &= (uint8_t)~CAPS_HE_PHY0_WIDTH_MASK;
		if (band == WLAN_BAND_2GHZ) {
			if (link->width_code >= WLAN_LINK_WIDTH_40)
				built.he_phy[0] |= CAPS_HE_PHY0_WIDTH_40_IN_2G;
		} else {
			if (link->width_code >= WLAN_LINK_WIDTH_40)
				built.he_phy[0] |= CAPS_HE_PHY0_WIDTH_40_80_IN_5G;
			if (link->width_code == WLAN_LINK_WIDTH_160)
				built.he_phy[0] |= CAPS_HE_PHY0_WIDTH_160_IN_5G;
		}
	}

	/* Publishes the record. */
	*out = built;

	/* Succeeded: out holds the record values of the link. */
	return 0;
}

/*
 * Builds the station record values of an association without a link.
 *
 * CCK exists on 2.4 GHz only; the rates are the access point's.
 */
int
drv_mt792x_caps_sta_legacy(
	uint8_t band,
	uint16_t legacy_rates,
	struct mt792x_sta_caps *out)
{
	/* Refuses a missing output and an unknown band. */
	if (out == NULL)
		return EINVAL;
	if (band != WLAN_BAND_2GHZ && band != WLAN_BAND_5GHZ)
		return EINVAL;

	/* Describes a record with OFDM, CCK too on 2.4 GHz, and the given rates. */
	kern_memset(out, 0, sizeof(*out));
	out->band = band;
	out->phy_modes = MT792X_PHY_OFDM;
	if (band == WLAN_BAND_2GHZ)
		out->phy_modes |= MT792X_PHY_CCK;
	out->width_code = WLAN_LINK_WIDTH_20;
	out->nss = 1;
	out->legacy_rates = (uint16_t)(legacy_rates & CAPS_LEGACY_RATES_MASK);

	/* Succeeded: out holds the legacy record values. */
	return 0;
}

/* Caps a stream count at what this driver describes. */
static unsigned
caps_stream_count(
	uint8_t streams)
{
	/* Reports at most the streams this driver describes. */
	if (streams > CAPS_STREAMS_MAX)
		return CAPS_STREAMS_MAX;

	/* Reports the count as it is. */
	return streams;
}

/*
 * Builds an MCS map: the supported code for each of the streams, the none
 * code for the rest of the eight.
 */
static uint16_t
caps_mcs_map(
	unsigned streams,
	unsigned supported_code,
	unsigned none_code)
{
	uint16_t map;
	unsigned stream;

	/* Writes the two bits of each of the eight stream counts. */
	map = 0U;
	for (stream = 0U; stream < CAPS_MAP_STREAMS; stream++) {
		if (stream < streams) {
			map |= (uint16_t)(supported_code << (stream * 2U));
		} else {
			map |= (uint16_t)(none_code << (stream * 2U));
		}
	}

	/* Reports the map. */
	return map;
}

/* Fills the HT fields of one band. */
static void
caps_band_ht(
	struct wlan_radio_band_capabilities *band,
	unsigned band_index,
	const struct mt792x_device *row,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint16_t info;

	/* Every band gets the short guard interval at 20 MHz and no power save. */
	info = CAPS_HT_SM_POWER_SAVE_DISABLED | CAPS_HT_SHORT_GI_20;

	/* The coding and receive STBC are what the chip row says. */
	if (row->ldpc != 0)
		info |= CAPS_HT_LDPC;
	if (row->rx_stbc != 0)
		info |= CAPS_HT_RX_STBC_ONE;

	/* Transmit STBC needs a second transmit stream. */
	if (tx_streams > 1U)
		info |= CAPS_HT_TX_STBC;

	/* Only the 5 GHz band offers 40 MHz and its short guard interval. */
	if (band_index == WLAN_BAND_5GHZ)
		info |= CAPS_HT_WIDTH_40 | CAPS_HT_SHORT_GI_40;

	/* Describes the coding, the aggregation limits and the receive MCS set. */
	band->flags |= WLAN_BAND_CAP_HT;
	band->ht_capability_info = info;
	band->ht_ampdu_parameters = CAPS_HT_AMPDU_EXPONENT_64K;
	band->ht_rx_mcs_bitmask[0] = 0xffU;
	if (rx_streams > 1U)
		band->ht_rx_mcs_bitmask[1] = 0xffU;

	/* Describes the transmit MCS set, and its streams when they differ. */
	band->ht_tx_mcs_parameters = CAPS_HT_TX_MCS_DEFINED;
	if (tx_streams != rx_streams) {
		band->ht_tx_mcs_parameters |= CAPS_HT_TX_MCS_DIFFERENT;
		band->ht_tx_mcs_parameters |= (uint8_t)((tx_streams - 1U) << CAPS_HT_TX_STREAMS_SHIFT);
	}
}

/* Fills the VHT fields of the 5 GHz band. */
static void
caps_band_vht(
	struct wlan_radio_band_capabilities *band,
	int wide,
	const struct mt792x_device *row,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint32_t info;

	/*
	 * Every VHT radio here gets the short guard interval at 80 MHz, the
	 * largest A-MPDU, and consistent antenna patterns.
	 */
	info = CAPS_VHT_SHORT_GI_80 | CAPS_VHT_AMPDU_EXPONENT_MAX |
	       CAPS_VHT_RX_ANTENNA_PATTERN | CAPS_VHT_TX_ANTENNA_PATTERN;

	/* The coding and receive STBC are what the chip row says. */
	if (row->ldpc != 0)
		info |= CAPS_VHT_RX_LDPC;
	if (row->rx_stbc != 0)
		info |= CAPS_VHT_RX_STBC_ONE;

	/* Transmit STBC needs a second transmit stream. */
	if (tx_streams > 1U)
		info |= CAPS_VHT_TX_STBC;

	/* A radio that supports 160 MHz announces it and its guard interval. */
	if (wide != 0)
		info |= CAPS_VHT_WIDTH_160 | CAPS_VHT_SHORT_GI_160;

	/* Describes the capabilities and the MCS maps of both directions. */
	band->flags |= WLAN_BAND_CAP_VHT;
	band->vht_capability_info = info;
	band->vht_rx_mcs_map = caps_mcs_map(rx_streams, CAPS_VHT_MCS_0_9, CAPS_VHT_MCS_NONE);
	band->vht_tx_mcs_map = caps_mcs_map(tx_streams, CAPS_VHT_MCS_0_9, CAPS_VHT_MCS_NONE);
}

/* Fills the HE fields of one band. */
static void
caps_band_he(
	struct wlan_radio_band_capabilities *band,
	unsigned band_index,
	int wide,
	const struct mt792x_device *row,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint16_t rx_map;
	uint16_t tx_map;

	/* Sets the MAC capabilities every band shares. */
	band->flags |= WLAN_BAND_CAP_HE;
	band->he_mac[0] = CAPS_HE_MAC0_HTC_HE;
	band->he_mac[1] = CAPS_HE_MAC1_TF_PAD_16US;
	band->he_mac[3] = CAPS_HE_MAC3_OM_CONTROL | CAPS_HE_MAC3_AMPDU_EXPONENT_EXT_3;
	band->he_mac[4] = CAPS_HE_MAC4_AMSDU_IN_AMPDU;

	/* Sets the PHY capabilities every band shares. */
	band->he_phy[1] = CAPS_HE_PHY1_DEVICE_CLASS_A | CAPS_HE_PHY1_LDPC_IN_PAYLOAD | CAPS_HE_PHY1_LTF_GI_0_8US;
	band->he_phy[2] = CAPS_HE_PHY2_NDP_4X_LTF;
	band->he_phy[3] = CAPS_HE_PHY3_DCM_TX_QPSK | CAPS_HE_PHY3_DCM_RX_QPSK;
	band->he_phy[6] = CAPS_HE_PHY6_PARTIAL_BW_EXT_RANGE;
	band->he_phy[7] = CAPS_HE_PHY7_SU_MU_4X_LTF_0_8US;
	band->he_phy[8] = CAPS_HE_PHY8_DCM_MAX_RU_484;
	band->he_phy[9] = CAPS_HE_PHY9_TX_1024_QAM | CAPS_HE_PHY9_RX_1024_QAM | CAPS_HE_PHY9_PADDING_16US;

	/* Transmit STBC needs a second transmit stream; receive STBC follows the chip row. */
	if (tx_streams > 1U)
		band->he_phy[2] |= CAPS_HE_PHY2_STBC_TX_UNDER_80;
	if (row->rx_stbc != 0)
		band->he_phy[2] |= CAPS_HE_PHY2_STBC_RX_UNDER_80;

	/* The 2.4 GHz band is 20 MHz: the RU mapping bit and the 40 MHz PPDU bit. */
	if (band_index == WLAN_BAND_2GHZ) {
		band->he_phy[0] = CAPS_HE_PHY0_RU_MAPPING_IN_2G;
		band->he_phy[8] |= CAPS_HE_PHY8_20MHZ_IN_40MHZ_IN_2G;
	} else {
		band->he_phy[0] = CAPS_HE_PHY0_WIDTH_40_80_IN_5G | CAPS_HE_PHY0_RU_MAPPING_IN_5G;
	}

	/* A 5 GHz radio that supports 160 MHz announces it and its sub-channel PPDUs. */
	if (band_index == WLAN_BAND_5GHZ && wide != 0) {
		band->he_phy[0] |= CAPS_HE_PHY0_WIDTH_160_IN_5G;
		band->he_phy[8] |= CAPS_HE_PHY8_20MHZ_IN_160MHZ | CAPS_HE_PHY8_80MHZ_IN_160MHZ;
	}

	/* Describes the MCS maps: receive and transmit up to 80 MHz, then at 160 MHz. */
	rx_map = caps_mcs_map(rx_streams, CAPS_HE_MCS_0_11, CAPS_HE_MCS_NONE);
	tx_map = caps_mcs_map(tx_streams, CAPS_HE_MCS_0_11, CAPS_HE_MCS_NONE);
	band->he_mcs[0] = rx_map;
	band->he_mcs[1] = tx_map;
	if (band_index == WLAN_BAND_5GHZ && wide != 0) {
		band->he_mcs[2] = rx_map;
		band->he_mcs[3] = tx_map;
	}
}

/*
 * Finds the band of a primary channel: 1..14 is 2.4 GHz, 36..177 is 5 GHz.
 *
 * Returns WLAN_BAND_2GHZ or WLAN_BAND_5GHZ, or -1 for any other number.
 */
static int
caps_band_of_channel(
	uint8_t channel)
{
	/* A 2.4 GHz channel number. */
	if (channel >= 1U && channel <= CAPS_CHANNEL_2GHZ_LAST)
		return (int)WLAN_BAND_2GHZ;

	/* A 5 GHz channel number. */
	if (channel >= CAPS_CHANNEL_5GHZ_FIRST && channel <= CAPS_CHANNEL_5GHZ_LAST)
		return (int)WLAN_BAND_5GHZ;

	/* Reports a number that is not a channel of either band. */
	return -1;
}
