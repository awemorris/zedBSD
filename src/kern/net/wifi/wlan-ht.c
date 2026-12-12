/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The high-throughput element codec and link negotiation of the station.
 *
 * Building: the association request carries HT Capabilities, VHT
 * Capabilities, HE Capabilities and WMM Information, in that order, after
 * the elements the WPA2 codec already writes.  Each is sent only when the
 * radio supports the amendment on the band and the chosen BSS announced it,
 * and none is sent to a BSS without WMM, because an HT station is a QoS
 * station.  A radio that describes nothing gets no element at all, so its
 * association request stays byte for byte what it was.
 *
 * Parsing: the access point's elements are found once in the frame body and
 * then parsed one by one.  An element of the wrong length is treated as
 * absent rather than refused, so a malformed amendment costs only that
 * amendment and the association goes on with what remains.
 *
 * Negotiation: the link takes the highest amendment both ends support
 * (HE, then VHT on 5 GHz, then HT, else legacy), the narrowest width either
 * end allows (2.4 GHz is kept at 20 MHz so the 20/40 MHz coexistence rules
 * never apply), the transmit MCS both ends support, and the access point's
 * aggregation limits and EDCA parameters.  Regulatory limits are the
 * driver's to apply afterwards.
 */

#include "kern/net/wifi/wlan-ht.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Finds the high-throughput elements of a frame body.
 *
 * body is the element list after the frame's fixed fields.  A truncated
 * element ends the walk; the elements found before it are kept.
 */
int
wlan_ht_elements_collect(
	const uint8_t *body,
	size_t length,
	struct wlan_ht_elements *elements)
{
	UNUSED_PARAMETER(body);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(elements);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Builds the HT Capabilities element of one band.
 *
 * Writes the whole element, header included, and reports EMSGSIZE when the
 * output is too small and EINVAL when the band has no HT.
 */
int
wlan_ht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Builds the VHT Capabilities element of one band.
 *
 * Writes the whole element, header included, and reports EMSGSIZE when the
 * output is too small and EINVAL when the band has no VHT.
 */
int
wlan_ht_vht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Builds the HE Capabilities element of one band.
 *
 * Writes the extension element with the MAC and PHY capabilities and the
 * HE-MCS maps the PHY capabilities announce, without PPE thresholds; reports
 * EMSGSIZE when the output is too small and EINVAL when the band has no HE.
 */
int
wlan_ht_he_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Builds the WMM Information element of a station without U-APSD.
 *
 * Reports EMSGSIZE when the output is too small.
 */
int
wlan_ht_wmm_information_build(
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Builds the high-throughput elements of an association request.
 *
 * Writes, in the frame body's order, every element the radio supports on the
 * band and the BSS announced; writes nothing (length 0, success) when the
 * radio lacks WMM or the BSS sent no WMM Parameter element.
 */
int
wlan_ht_association_elements_build(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *bss,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(radio);
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(bss);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's HT Capabilities element.
 *
 * Reports ENOENT for an absent element.
 */
int
wlan_ht_peer_ht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_ht *peer)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(peer);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's HT Operation element.
 *
 * Reports ENOENT for an absent element.
 */
int
wlan_ht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_operation *operation)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(operation);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's VHT Capabilities element.
 *
 * Reports ENOENT for an absent element.
 */
int
wlan_ht_peer_vht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_vht *peer)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(peer);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's VHT Operation element.
 *
 * Reports ENOENT for an absent element.
 */
int
wlan_ht_vht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_vht_operation *operation)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(operation);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's HE Capabilities element.
 *
 * Reports ENOENT for an absent element and EINVAL when the element is
 * shorter than the HE-MCS maps its PHY capabilities announce.
 */
int
wlan_ht_peer_he_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_he *peer)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(peer);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's HE Operation element.
 *
 * Reports ENOENT for an absent element and EINVAL when the element is
 * shorter than the optional fields its parameters announce.
 */
int
wlan_ht_he_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_he_operation *operation)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(operation);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses the access point's WMM Parameter element.
 *
 * Reports ENOENT for an absent element and EINVAL for a record of an
 * unknown access category or a category given twice.
 */
int
wlan_ht_wmm_parameter_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_wmm_parameter *parameter)
{
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(parameter);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Agrees the capabilities of one link with an access point.
 *
 * channel is the primary channel the association uses.  Always produces a
 * usable link: without WMM on both ends the mode is LEGACY with only the
 * legacy rates filled in.
 */
int
wlan_ht_link_negotiate(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *access_point,
	uint8_t channel,
	struct wlan_link_capabilities *link)
{
	UNUSED_PARAMETER(radio);
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(access_point);
	UNUSED_PARAMETER(channel);
	UNUSED_PARAMETER(link);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}
