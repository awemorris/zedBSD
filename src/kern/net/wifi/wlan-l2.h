/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IEEE 802.11 data frame encoding.
 *
 * These helpers convert between Ethernet frames and 802.11 data MPDUs,
 * including the QoS Control field of a QoS data frame, the LLC/SNAP header
 * and the CCMP header of a protected frame.  Receiving is split in two: the
 * parse checks everything but the replay counter and recovers the Ethernet
 * frame, and the replay check, made when the frame is finally delivered
 * (after reordering), compares and advances the packet number.  The
 * receive state keeps one pairwise replay counter per TID and one for
 * frames without a TID, and one per group key.
 */

#ifndef KERN_KERN_NET_WLAN_L2_H
#define KERN_KERN_NET_WLAN_L2_H

#include <stddef.h>
#include <stdint.h>

#include <kern/net/wlan-link.h>

#define WLAN_L2_ETHERNET_HEADER_SIZE 14U
#define WLAN_L2_DATA_HEADER_SIZE     24U
#define WLAN_L2_QOS_CONTROL_SIZE      2U
#define WLAN_L2_CCMP_HEADER_SIZE      8U
#define WLAN_L2_CCMP_MIC_SIZE         8U
#define WLAN_L2_LLC_SNAP_SIZE         8U
#define WLAN_L2_ETHERNET_MAX       1514U
#define WLAN_L2_MPDU_MAX \
	(WLAN_L2_DATA_HEADER_SIZE + WLAN_L2_QOS_CONTROL_SIZE + \
	WLAN_L2_CCMP_HEADER_SIZE + WLAN_L2_LLC_SNAP_SIZE + \
	WLAN_L2_ETHERNET_MAX - WLAN_L2_ETHERNET_HEADER_SIZE)

/*
 * The pairwise replay counters: one for each of the 16 TIDs a QoS data
 * frame can carry, and one more, at WLAN_L2_REPLAY_NO_TID, for individually
 * addressed frames without a TID.
 *
 * Value referenced: IEEE Std 802.11-2020, clause "CCMP decapsulation" (the
 * replay counter per TC for QoS data and the separate counter for other
 * frames); section number unverified.
 */
#define WLAN_L2_REPLAY_NO_TID 16U
#define WLAN_L2_REPLAY_COUNT 17U

/* The security report a driver attached to one received frame. */
struct wlan_l2_rx_security {
	uint64_t key_generation;
	uint64_t packet_number;
	uint8_t decrypted;
	uint8_t cipher_ccmp;
	uint8_t key_index;
	uint8_t reserved[5];
};

/*
 * The receive keys and replay counters of one connection.
 *
 * A key generation names the key a counter belongs to; installing,
 * activating or deleting a key resets the counters of that key.
 */
struct wlan_l2_rx_state {
	uint64_t pairwise_key_generation;
	uint64_t group_key_generation[4];
	uint64_t pairwise_packet_number[WLAN_L2_REPLAY_COUNT];
	uint64_t group_packet_number[4];
};

/*
 * What the parse learned about one received data frame, for the replay
 * check that follows and for the reorder buffer.
 *
 * tid is the TID of a QoS data frame and WLAN_TID_NONE otherwise; sequence
 * is the frame's sequence number.  A frame that is not protected carries a
 * zero packet number and key generation.
 */
struct wlan_l2_rx_frame_info {
	uint64_t key_generation;
	uint64_t packet_number;
	uint16_t sequence;
	uint8_t tid;
	uint8_t protected_frame;
	uint8_t group;
	uint8_t key_index;
	uint8_t reserved[2];
};

int
wlan_l2_build_data(
	const uint8_t station[6],
	const uint8_t bssid[6],
	const uint8_t *ethernet,
	size_t ethernet_length,
	int protected_frame,
	uint8_t key_index,
	uint64_t packet_number,
	uint8_t tid,
	uint16_t sequence,
	uint8_t *mpdu,
	size_t capacity,
	size_t *mpdu_length);

int
wlan_l2_parse_data(
	const uint8_t station[6],
	const uint8_t bssid[6],
	const uint8_t *mpdu,
	size_t mpdu_length,
	const struct wlan_l2_rx_security *security,
	const struct wlan_l2_rx_state *state,
	uint8_t *ethernet,
	size_t capacity,
	size_t *ethernet_length,
	struct wlan_l2_rx_frame_info *info);

int
wlan_l2_replay_accept(
	struct wlan_l2_rx_state *state,
	const struct wlan_l2_rx_frame_info *info);

void
wlan_l2_replay_floor(
	struct wlan_l2_rx_state *state,
	uint64_t packet_number,
	int raise_only);

uint64_t
wlan_l2_replay_highest(
	const struct wlan_l2_rx_state *state);

#endif
