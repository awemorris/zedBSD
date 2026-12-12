/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The high-throughput elements of the station: WMM, HT, VHT and HE.
 *
 * The codec builds the capability elements of an association request from
 * the radio's description, finds and parses the access point's capability,
 * operation and WMM Parameter elements, and intersects the two into the
 * capabilities of one link.  It is pure: it takes no lock, reads no clock,
 * allocates nothing and keeps no state between calls.
 */

#ifndef KERN_KERN_NET_WLAN_HT_H
#define KERN_KERN_NET_WLAN_HT_H

#include <stddef.h>
#include <stdint.h>

#include <kern/net/wlan-link.h>

/*
 * The identifiers and body lengths of the elements the codec handles.
 *
 * An HE element is an extension element: identifier 255, then an extension
 * identifier as the first body byte, which the lengths below include.  The
 * HE Capabilities body is variable: the extension identifier, 6 bytes of MAC
 * capabilities, 11 bytes of PHY capabilities, 4 bytes of HE-MCS maps for
 * channels up to 80 MHz, 4 more for each of 160 and 80+80 MHz when the PHY
 * capabilities announce them, and optional PPE thresholds.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Elements" (the Element
 * IDs table, HT Capabilities, HT Operation, VHT Capabilities and VHT
 * Operation elements; section numbers unverified); IEEE Std 802.11ax-2021,
 * clause "Elements" (HE Capabilities and HE Operation elements; section
 * numbers unverified).
 */
#define WLAN_HT_ELEMENT_SUPPORTED_RATES 1U
#define WLAN_HT_ELEMENT_HT_CAPABILITIES 45U
#define WLAN_HT_ELEMENT_EXTENDED_RATES 50U
#define WLAN_HT_ELEMENT_HT_OPERATION 61U
#define WLAN_HT_ELEMENT_VHT_CAPABILITIES 191U
#define WLAN_HT_ELEMENT_VHT_OPERATION 192U
#define WLAN_HT_ELEMENT_VENDOR 221U
#define WLAN_HT_ELEMENT_EXTENSION 255U
#define WLAN_HT_EXTENSION_HE_CAPABILITIES 35U
#define WLAN_HT_EXTENSION_HE_OPERATION 36U
#define WLAN_HT_HT_CAPABILITIES_LENGTH 26U
#define WLAN_HT_HT_OPERATION_LENGTH 22U
#define WLAN_HT_VHT_CAPABILITIES_LENGTH 12U
#define WLAN_HT_VHT_OPERATION_LENGTH 5U
#define WLAN_HT_HE_CAPABILITIES_MIN_LENGTH 22U
#define WLAN_HT_HE_OPERATION_MIN_LENGTH 7U

/*
 * The WMM elements: a vendor element of the Wi-Fi Alliance OUI 00-50-F2,
 * type 2, subtype 0 (Information, 7 body bytes) or 1 (Parameter, 24 body
 * bytes), version 1.
 *
 * Values referenced: Wi-Fi Alliance, WMM (Wi-Fi Multimedia) Technical
 * Specification (the WMM Information and WMM Parameter elements).
 */
#define WLAN_HT_WMM_OUI_0 0x00U
#define WLAN_HT_WMM_OUI_1 0x50U
#define WLAN_HT_WMM_OUI_2 0xf2U
#define WLAN_HT_WMM_TYPE 2U
#define WLAN_HT_WMM_SUBTYPE_INFORMATION 0U
#define WLAN_HT_WMM_SUBTYPE_PARAMETER 1U
#define WLAN_HT_WMM_VERSION 1U
#define WLAN_HT_WMM_INFORMATION_LENGTH 7U
#define WLAN_HT_WMM_PARAMETER_LENGTH 24U

/*
 * The most bytes the high-throughput elements of one association request
 * take: HT Capabilities, VHT Capabilities, HE Capabilities with the 160 MHz
 * maps and no PPE thresholds, and WMM Information, each with its 2-byte
 * element header.
 */
#define WLAN_HT_ASSOCIATION_ELEMENTS_MAX                                     \
	((2U + WLAN_HT_HT_CAPABILITIES_LENGTH) +                             \
	 (2U + WLAN_HT_VHT_CAPABILITIES_LENGTH) +                            \
	 (2U + WLAN_HT_HE_CAPABILITIES_MIN_LENGTH + 4U) +                    \
	 (2U + WLAN_HT_WMM_INFORMATION_LENGTH))

/*
 * Where one element sits in a caller's buffer.
 *
 * body points at the first byte after the element's length byte (for an
 * extension element, at the extension identifier), and length is the length
 * byte.  present is zero when the element was not found or was refused for
 * its length; body is then NULL.  The reference borrows the caller's buffer
 * and is valid only as long as that buffer.
 */
struct wlan_ht_element {
	const uint8_t *body;
	uint8_t length;
	uint8_t present;
};

/*
 * The elements of one frame body the high-throughput negotiation reads.
 *
 * wlan_ht_elements_collect() fills it from a beacon, a probe response or an
 * association response.  The first occurrence of each element wins; an
 * element whose length is wrong for its kind is left absent, so the link
 * falls back to the amendments that remain.
 */
struct wlan_ht_elements {
	struct wlan_ht_element supported_rates;
	struct wlan_ht_element extended_rates;
	struct wlan_ht_element ht_capabilities;
	struct wlan_ht_element ht_operation;
	struct wlan_ht_element vht_capabilities;
	struct wlan_ht_element vht_operation;
	struct wlan_ht_element he_capabilities;
	struct wlan_ht_element he_operation;
	struct wlan_ht_element wmm_parameter;
};

/*
 * The access point's HT Capabilities element, field by field.
 *
 * rx_mcs_bitmask holds the receive MCS bitmask of the Supported MCS Set
 * (MCS 0-76, bit n for MCS n), rx_highest_mbps its highest supported data
 * rate and tx_mcs_parameters its last byte.
 */
struct wlan_ht_peer_ht {
	uint16_t capability_info;
	uint8_t ampdu_parameters;
	uint8_t tx_mcs_parameters;
	uint8_t rx_mcs_bitmask[10];
	uint16_t rx_highest_mbps;
};

/*
 * The access point's HT Operation element, as far as the link needs it.
 *
 * secondary_offset is 0 (none), 1 (above) or 3 (below); wide_allowed is the
 * STA Channel Width bit (a channel wider than 20 MHz may be used); protection
 * is the HT Protection field.
 */
struct wlan_ht_operation {
	uint8_t primary_channel;
	uint8_t secondary_offset;
	uint8_t wide_allowed;
	uint8_t protection;
};

/* The access point's VHT Capabilities element, field by field. */
struct wlan_ht_peer_vht {
	uint32_t capability_info;
	uint16_t rx_mcs_map;
	uint16_t rx_highest_mbps;
	uint16_t tx_mcs_map;
	uint16_t tx_highest_mbps;
};

/*
 * The access point's VHT Operation element.
 *
 * channel_width is the Channel Width field (0: 20 or 40 MHz as HT Operation
 * says, 1: 80, 160 or 80+80 MHz as the two centre segments say); the centre
 * segments are channel numbers.
 */
struct wlan_ht_vht_operation {
	uint8_t channel_width;
	uint8_t center_segment_0;
	uint8_t center_segment_1;
	uint8_t reserved;
	uint16_t basic_mcs_map;
};

/*
 * The access point's HE Capabilities element.
 *
 * mcs holds the HE-MCS maps in the element's order (receive then transmit,
 * for channels up to 80 MHz, then 160 MHz, then 80+80 MHz); mcs_count says
 * how many of the six are present.
 */
struct wlan_ht_peer_he {
	uint8_t mac[6];
	uint8_t phy[11];
	uint8_t mcs_count;
	uint16_t mcs[6];
};

/*
 * The access point's HE Operation element, as far as the link needs it.
 *
 * parameters holds the 3-byte HE Operation Parameters field, bss_color the
 * BSS Color field of the BSS Color Information byte and color_disabled its
 * disabled bit; basic_mcs_map is the Basic HE-MCS And NSS Set.
 */
struct wlan_ht_he_operation {
	uint32_t parameters;
	uint16_t basic_mcs_map;
	uint8_t bss_color;
	uint8_t color_disabled;
};

/*
 * The access point's WMM Parameter element.
 *
 * qos_info is the QoS Info byte; edca is indexed by WLAN_LINK_AC_*, whatever
 * order the element listed the records in.
 */
struct wlan_ht_wmm_parameter {
	uint8_t qos_info;
	uint8_t reserved[3];
	struct wlan_link_edca edca[WLAN_LINK_AC_COUNT];
};

/*
 * A channel switch the access point announced.
 *
 * mode is the Channel Switch Mode (1 asks the stations to stop sending until
 * the switch), new_channel the channel it moves to and count the number of
 * beacon intervals until it does (0 meaning at any time).  An Extended
 * Channel Switch Announcement also names the operating class of the new
 * channel, which has_operating_class says is valid.  An instance is a value
 * the parser fills and the station copies.
 */
struct wlan_channel_switch {
	uint8_t mode;
	uint8_t new_channel;
	uint8_t count;
	uint8_t operating_class;
	uint8_t has_operating_class;
	uint8_t reserved[3];
};

/*
 * The width a Notify Channel Width or Operating Mode Notification frame
 * leaves the link.
 *
 * kind says which of the two frames it was, width_code the widest channel
 * the frame allows in the encoding of the link's width code, and rx_nss the
 * number of streams the access point receives when has_nss says the frame
 * names it (an Operating Mode Notification that does not describe
 * beamformed streams).
 */
struct wlan_ht_width_notice {
	uint8_t kind;
	uint8_t width_code;
	uint8_t rx_nss;
	uint8_t has_nss;
};

/* The frames a width notice can come from. */
#define WLAN_HT_NOTICE_NOTIFY_CHANNEL_WIDTH 1U
#define WLAN_HT_NOTICE_OPERATING_MODE 2U

/*
 * What the access point's present operation changes of a link: nothing, a
 * channel narrower than the link, or a different centre channel at the
 * link's width.
 */
#define WLAN_HT_CHANGE_NONE 0U
#define WLAN_HT_CHANGE_NARROWED 1U
#define WLAN_HT_CHANGE_CENTER 2U

/*
 * The verdict of comparing the access point's operation with a link: the
 * change, and the width code and centre channel the access point's
 * elements give at the link's width (the centre is 0 when they give none).
 */
struct wlan_ht_operation_change {
	uint8_t reason;
	uint8_t ap_width_code;
	uint8_t ap_center_channel;
	uint8_t reserved;
};

int
wlan_ht_elements_collect(
	const uint8_t *body,
	size_t length,
	struct wlan_ht_elements *elements);

int
wlan_ht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ht_vht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ht_he_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ht_wmm_information_build(
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ht_association_elements_build(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *bss,
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ht_peer_ht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_ht *peer);

int
wlan_ht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_operation *operation);

int
wlan_ht_peer_vht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_vht *peer);

int
wlan_ht_vht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_vht_operation *operation);

int
wlan_ht_peer_he_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_he *peer);

int
wlan_ht_he_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_he_operation *operation);

int
wlan_ht_wmm_parameter_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_wmm_parameter *parameter);

int
wlan_ht_link_negotiate(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *access_point,
	uint8_t channel,
	struct wlan_link_capabilities *link);

int
wlan_ht_channel_switch_find(
	const uint8_t *elements,
	size_t length,
	struct wlan_channel_switch *result);

int
wlan_ht_channel_switch_action_parse(
	const uint8_t *frame,
	size_t length,
	struct wlan_channel_switch *result);

int
wlan_ht_operating_class_band(
	uint8_t operating_class,
	unsigned *band);

int
wlan_ht_width_notice_parse(
	const uint8_t *frame,
	size_t length,
	struct wlan_ht_width_notice *notice);

int
wlan_ht_operation_compare(
	const struct wlan_link_capabilities *link,
	const struct wlan_ht_operation *ht_operation,
	const struct wlan_ht_vht_operation *vht_operation,
	struct wlan_ht_operation_change *change);

#endif
