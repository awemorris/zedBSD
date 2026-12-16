/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private API89 association-session contract.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_ASSOC_H
#define KERN_DRIVERS_INTEL_WIFI_ASSOC_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"

/*
 * zedBSD's bounds of the association session: one second per command, at
 * most 32 commands in one session, the largest payload (the 208-byte link
 * setup), the largest answer (the 16-byte answer of the older images' time
 * event), and a 20 MHz channel.  An answer the session does not read is
 * still bounded, to the 8 bytes of the newer images' queue answer.  EDCA
 * has four access categories.
 *
 * Value referenced: IEEE Std 802.11-2020 9.4.2.28 (the four access categories
 * of EDCA).
 */
#define INTEL_WIFI_ASSOC_COMMAND_TIMEOUT_US	1000000U

/*
 * The time of the older images' flush step: the command's own second and
 * the two seconds the transport may wait for the flushed queues to empty.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (IWL_FLUSH_WAIT_MS).
 */
#define INTEL_WIFI_ASSOC_FLUSH_TIMEOUT_US	3000000U
#define INTEL_WIFI_ASSOC_COMMAND_LIMIT		32U
#define INTEL_WIFI_ASSOC_PAYLOAD_MAX		208U
#define INTEL_WIFI_ASSOC_RESPONSE_MAX		16U
#define INTEL_WIFI_ASSOC_IGNORED_RESPONSE_MAX	8U
#define INTEL_WIFI_ASSOC_CHANNEL_WIDTH_MHZ	20U
#define INTEL_WIFI_ASSOC_EDCA_COUNT		4U

/*
 * The command families of the association commands.
 *
 * 0 is the classic opcode space, 1 the same space through the wide header, 3
 * the MAC configuration family (interfaces, links, stations and time
 * reservations), 5 the data path family (receive chains, transmit queues and
 * keys).
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (enum
 * iwl_mvm_command_groups).
 */
#define INTEL_WIFI_ASSOC_FAMILY_CLASSIC 0U
#define INTEL_WIFI_ASSOC_FAMILY_CLASSIC_WIDE 1U
#define INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP 3U
#define INTEL_WIFI_ASSOC_FAMILY_TRAFFIC 5U

/*
 * The association commands: opcodes, layout versions and payload sizes.
 *
 * Each command is named by family and opcode; opcode 8 means three different
 * commands in families 0, 3 and 5.  The versions are those the pinned API 89
 * image lists, and the API 89 check refuses an image that lists any of them
 * differently.
 *
 * - CHANNEL_CONTEXT (0/0x08, v4, 32 bytes) adds, widens or removes the
 *   channel the link runs on: action at byte 4, the primary channel number
 *   as a 32-bit word at 8, band at 12, width at 13 (0: 20, 1: 40, 2: 80,
 *   3: 160 MHz) and the primary channel's position at 14 (0-3: the first
 *   to fourth 20 MHz channel below the centre, 4-7: the first to fourth
 *   above it).  The LMAC number at byte 16 stays zero on this single-band
 *   radio.  It is the one association command with the narrow header.
 * - INTERFACE_SETUP (3/0x08, v2, 52 bytes) adds, modifies or removes the
 *   station interface: slot at 0, action at 4, interface kind at 8, own
 *   address at 12, receive filter at 20, the no-ACK flag at 32, associated
 *   flag at 36 and association id at 40.
 * - LINK_SETUP (3/0x09, v2, 208 bytes) describes the link: action at 0,
 *   link slot at 4, interface slot at 8, channel context at 12, own address
 *   at 16, then for a modification the change mask at 24, the active flag at
 *   28, ACK rates at 36 and 40, preamble at 44, slot time at 48, QoS at 56,
 *   the four EDCA entries from 60 (8 bytes each), beacon interval at 136 and
 *   DTIM interval at 140.
 * - LINK_SETUP's protection word at 52 sets bit 1 (HT protection) and bit
 *   2 (40 MHz protection) together, and its QoS word at 56 sets bit 0 (use
 *   the EDCA entries) and bit 1 (the link is HT).
 * - PEER_SETUP (3/0x0a, v1, 96 bytes) and PEER_REMOVE (3/0x0c, v1, 4 bytes)
 *   add and remove the access point's station entry: slot at 0, link at 4,
 *   its address at 8 and 16, kind at 24 and association id at 28.  After
 *   association PEER_SETUP also carries MIMO at 40 (the access point
 *   receives two streams), MIMO protection at 44, the minimum A-MPDU start
 *   spacing at 56 and the maximum A-MPDU length exponent at 60, both in the
 *   codes of the HT and VHT capabilities.
 * - RECEIVE_CHAINS (5/0x08, v2, 32 bytes) sets the receive chains: the chain
 *   mask shifted left by one, with bits 10 and 12, at byte 4.  Unlike the
 *   other wide commands, the API 89 firmware wants the layout version 2 in
 *   the version byte of the wide header as well; every other command of
 *   this file sends 0 there.
 * - QUEUE_SETUP (5/0x17, v3, 36 bytes; answer v2, 8 bytes) adds or removes
 *   a transmit queue: the management traffic's (TID 15) and, on a QoS
 *   link, the data traffic's (TID 0): operation at 0, station mask at 4,
 *   TID at 8, size code at 16, byte-count table address at 20 and
 *   descriptor ring address at 28.  The answer names the queue the
 *   firmware allocated.
 * - TIME_RESERVATION (3/0x05, v2, 24 bytes) asks the firmware to stay on the
 *   channel for the join: interface slot at 0, action at 4, the join
 *   configuration (0) at 8 and the duration at 12, nine beacon intervals.
 *   The firmware reports the end of the reservation with
 *   TIME_RESERVATION_NOTICE (3/0xfb, 16 bytes: interface, status, start
 *   flag, configuration); the image lists that notice as version 3 with the
 *   unchanged version 2 layout.
 * - MULTICAST_LIST (1/0xd0, v1, 12 bytes) is sent after association: byte 0
 *   set (filter on own frames), byte 3 set (pass all multicast), BSSID at
 *   byte 4.
 * - POWER_SAVE (1/0xa9, v1, 40 bytes) carries the interface slot at 0, the
 *   power flags at 4 (zero: power save off) and the keep-alive period in
 *   seconds at 6.  The period is three DTIM intervals rounded up to whole
 *   seconds, and at least 25 s.  The firmware may answer with no payload or
 *   with one 32-bit status word that must be zero.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/phy-ctxt.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/datapath.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/time-event.h,
 * drivers/net/wireless/intel/iwlwifi/fw/api/power.h and
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac.h (the numbers and layouts).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/phy-ctxt.h (the width and
 * primary position codes of struct iwl_fw_channel_info) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
 * iwl_link_config_cmd's protection and QoS words, enum
 * iwl_link_ctx_protection_flags, and struct iwl_sta_cfg_cmd_v1).
 */
#define INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_OPCODE 0x08U
#define INTEL_WIFI_ASSOC_INTERFACE_SETUP_OPCODE 0x08U
#define INTEL_WIFI_ASSOC_LINK_SETUP_OPCODE 0x09U
#define INTEL_WIFI_ASSOC_PEER_SETUP_OPCODE 0x0aU
#define INTEL_WIFI_ASSOC_PEER_REMOVE_OPCODE 0x0cU
#define INTEL_WIFI_ASSOC_RECEIVE_CHAINS_OPCODE 0x08U
#define INTEL_WIFI_ASSOC_QUEUE_SETUP_OPCODE 0x17U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_OPCODE 0x05U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_OPCODE 0xfbU
#define INTEL_WIFI_ASSOC_MULTICAST_LIST_OPCODE 0xd0U
#define INTEL_WIFI_ASSOC_POWER_SAVE_OPCODE 0xa9U

#define INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_VERSION 4U
#define INTEL_WIFI_ASSOC_INTERFACE_SETUP_VERSION 2U
#define INTEL_WIFI_ASSOC_LINK_SETUP_VERSION 2U
#define INTEL_WIFI_ASSOC_PEER_SETUP_VERSION 1U
#define INTEL_WIFI_ASSOC_PEER_REMOVE_VERSION 1U
#define INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION 2U
#define INTEL_WIFI_ASSOC_QUEUE_SETUP_VERSION 3U
#define INTEL_WIFI_ASSOC_QUEUE_RESPONSE_VERSION 2U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION 2U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_LAYOUT_VERSION 2U
/* API89 advertises notification version 3 for the unchanged v2 layout. */
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_API89_VERSION 3U
#define INTEL_WIFI_ASSOC_MULTICAST_LIST_VERSION 1U
#define INTEL_WIFI_ASSOC_POWER_SAVE_VERSION 1U

#define INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_SIZE 32U
#define INTEL_WIFI_ASSOC_INTERFACE_SETUP_SIZE 52U
#define INTEL_WIFI_ASSOC_LINK_SETUP_SIZE 208U
#define INTEL_WIFI_ASSOC_PEER_SETUP_SIZE 96U
#define INTEL_WIFI_ASSOC_PEER_REMOVE_SIZE 4U
#define INTEL_WIFI_ASSOC_RECEIVE_CHAINS_SIZE 32U
#define INTEL_WIFI_ASSOC_QUEUE_SETUP_SIZE 36U
#define INTEL_WIFI_ASSOC_QUEUE_RESPONSE_SIZE 8U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_SIZE 24U
#define INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_SIZE 16U
#define INTEL_WIFI_ASSOC_MULTICAST_LIST_SIZE 12U
#define INTEL_WIFI_ASSOC_POWER_SAVE_SIZE 40U
#define INTEL_WIFI_ASSOC_POWER_SAVE_RESPONSE_SIZE 4U
#define INTEL_WIFI_ASSOC_POWER_SAVE_KEEP_ALIVE_MIN_SECONDS 25U

/*
 * The later layouts of the connection commands, for the API 100 and core 107
 * images.
 *
 * - INTERFACE_SETUP (MAC config) version 3 has the 52-byte size of version 2
 *   and differs only in the station-generation support bytes (u8 HE at 24,
 *   u8 HE AP at 25, u8 EHT at 26, a byte at 27, a reserved word at 28);
 *   version 4 is 56 bytes.
 * - LINK_SETUP versions 7 and 8 share one 208-byte layout (versions 1 to 8
 *   in one structure).
 * - PEER_SETUP (STA config) version 2 is 104 bytes (version 1 plus eight
 *   bytes at 96 to 103), version 3 112.
 * - POWER_SAVE (MAC power) version 3 is 20 bytes; the buffer holds the
 *   40-byte version 1.
 * - CHANNEL_CONTEXT (PHY context) version 6 keeps the 32-byte size.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
 * iwl_mac_config_cmd_v3, struct iwl_mac_config_cmd, struct
 * iwl_mac_wifi_gen_support, struct iwl_link_config_cmd, struct
 * iwl_sta_cfg_cmd_v2 and struct iwl_sta_cfg_cmd), fw/api/power.h (struct
 * iwl_mac_power_cmd and struct iwl_mac_power_cmd_v2) and fw/api/phy-ctxt.h
 * (struct iwl_phy_context_cmd).
 */
#define INTEL_WIFI_ASSOC_INTERFACE_SETUP_V3_VERSION 3U
#define INTEL_WIFI_ASSOC_INTERFACE_SETUP_V4_SIZE 56U
#define INTEL_WIFI_ASSOC_LINK_SETUP_V7_VERSION 7U
#define INTEL_WIFI_ASSOC_LINK_SETUP_V8_SIZE 208U
#define INTEL_WIFI_ASSOC_PEER_SETUP_V2_SIZE 104U
#define INTEL_WIFI_ASSOC_PEER_SETUP_V3_SIZE 112U
#define INTEL_WIFI_ASSOC_POWER_SAVE_V3_SIZE 20U
#define INTEL_WIFI_ASSOC_POWER_SAVE_MAX 40U
#define INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_V6_VERSION 6U

/*
 * The firmware slots of the one interface, link and access point that the
 * driver uses; all three are slot 0.
 */
#define INTEL_WIFI_ASSOC_INTERFACE_SLOT 0U
#define INTEL_WIFI_ASSOC_LINK_SLOT 0U
#define INTEL_WIFI_ASSOC_PEER_SLOT 0U

/* The firmware slot of the one channel context the driver uses. */
#define INTEL_WIFI_ASSOC_PHY_CONTEXT_SLOT 0U

/* The results of the association session. */
enum intel_wifi_assoc_result {
	INTEL_WIFI_ASSOC_OK = 0,
	INTEL_WIFI_ASSOC_INVALID = 1,
	INTEL_WIFI_ASSOC_UNSUPPORTED = 2,
	INTEL_WIFI_ASSOC_PENDING = 3,
	INTEL_WIFI_ASSOC_AUTH_READY = 4,
	INTEL_WIFI_ASSOC_COMPLETE = 5,
	INTEL_WIFI_ASSOC_STALE = 6,
	INTEL_WIFI_ASSOC_DUPLICATE = 7,
	INTEL_WIFI_ASSOC_OUT_OF_ORDER = 8,
	INTEL_WIFI_ASSOC_TIMEOUT = 9,
	INTEL_WIFI_ASSOC_FIRMWARE = 10,
	INTEL_WIFI_ASSOC_IO = 11,
	INTEL_WIFI_ASSOC_ROLLED_BACK = 12,
	INTEL_WIFI_ASSOC_ROLLBACK_FAILED = 13,
	INTEL_WIFI_ASSOC_TRUNCATED = 14,
	INTEL_WIFI_ASSOC_OVERSIZED = 15,
	INTEL_WIFI_ASSOC_EVENT_IGNORED = 16,
	INTEL_WIFI_ASSOC_SESSION_EXPIRED = 17,
	INTEL_WIFI_ASSOC_BUFFER_TOO_SMALL = 18
};

/*
 * Where the session is: the authentication stage, its end, the association
 * stage, its end, the rollback, or a failed rollback.
 */
enum intel_wifi_assoc_phase {
	INTEL_WIFI_ASSOC_PHASE_IDLE = 0,
	INTEL_WIFI_ASSOC_PHASE_AUTH = 1,
	INTEL_WIFI_ASSOC_PHASE_AUTH_READY = 2,
	INTEL_WIFI_ASSOC_PHASE_ASSOCIATING = 3,
	INTEL_WIFI_ASSOC_PHASE_ASSOCIATED = 4,
	INTEL_WIFI_ASSOC_PHASE_ROLLBACK = 5,
	INTEL_WIFI_ASSOC_PHASE_FAILED = 6
};

/*
 * The commands of the session: the authentication stage, the association
 * stage, then the rollback's removals, which start with the interface's
 * disassociation when the association stage marked it associated.
 *
 * Steps 1 to 20 are those of images with the MAC, link and station command
 * set; steps 21 to 46 are those of the older images
 * (intel-wifi-assoc-legacy.h), in the same three parts.  Steps 47 to 49
 * belong to the newer images again and run only for an association that
 * agreed a link: the channel's widening at the start of the association
 * stage, the data queue at its end, and that queue's removal.  Step 50 is
 * the older images' widening of the channel context at the start of their
 * association stage, for a link wider than 20 MHz; it creates no object,
 * so the rollback has no step for it (the channel context's removal
 * removes it).  Step 51 ends the older images' association stage for a
 * QoS link: the scheduler's setup of the data queue again, now building
 * aggregates (the queue is still empty: the authentication stage sends on
 * the management queue only); the queue's disable in the rollback undoes
 * it.  Steps 52 to 54 belong to the older images' rollback and empty the
 * two transmit queues before they are disabled: the station is told to
 * drain its frames, the firmware to flush the two queues, and, once the
 * transport has seen them empty (the exchange of the flush waits for it),
 * the station to stop draining.  They create no object.
 */
enum intel_wifi_assoc_step {
	INTEL_WIFI_ASSOC_STEP_NONE = 0,
	INTEL_WIFI_ASSOC_STEP_MAC_ADD = 1,
	INTEL_WIFI_ASSOC_STEP_LINK_ADD = 2,
	INTEL_WIFI_ASSOC_STEP_PHY_ADD = 3,
	INTEL_WIFI_ASSOC_STEP_RECEIVE_CHAINS = 4,
	INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN = 5,
	INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE = 6,
	INTEL_WIFI_ASSOC_STEP_STATION_ADD = 7,
	INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE = 8,
	INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT = 9,
	INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE = 10,
	INTEL_WIFI_ASSOC_STEP_LINK_ASSOCIATE = 11,
	INTEL_WIFI_ASSOC_STEP_STATION_UPDATE = 12,
	INTEL_WIFI_ASSOC_STEP_SESSION_REMOVE = 13,
	INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE = 14,
	INTEL_WIFI_ASSOC_STEP_STATION_REMOVE = 15,
	INTEL_WIFI_ASSOC_STEP_LINK_DEACTIVATE = 16,
	INTEL_WIFI_ASSOC_STEP_LINK_REMOVE = 17,
	INTEL_WIFI_ASSOC_STEP_MAC_REMOVE = 18,
	INTEL_WIFI_ASSOC_STEP_PHY_REMOVE = 19,
	INTEL_WIFI_ASSOC_STEP_MAC_DISASSOCIATE = 20,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD = 21,
	INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_ADD = 22,
	INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD = 23,
	INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_IDLE = 24,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD = 25,
	INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_ENABLE = 26,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_ENABLE = 27,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_QUEUES = 28,
	INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_ADD = 29,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ASSOCIATE = 30,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE = 31,
	INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE = 32,
	INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL = 33,
	INTEL_WIFI_ASSOC_STEP_LEGACY_POWER = 34,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MULTICAST = 35,
	INTEL_WIFI_ASSOC_STEP_LEGACY_BEACON_FILTER = 36,
	INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_OFF = 37,
	INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_RELEASE = 38,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_DISASSOCIATE = 39,
	INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_REMOVE = 40,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_DISABLE = 41,
	INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_DISABLE = 42,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_REMOVE = 43,
	INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_REMOVE = 44,
	INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_REMOVE = 45,
	INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_REMOVE = 46,
	INTEL_WIFI_ASSOC_STEP_PHY_WIDEN = 47,
	INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE = 48,
	INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE = 49,
	INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN = 50,
	INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE = 51,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN = 52,
	INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH = 53,
	INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_UNDRAIN = 54
};

/* The first and the last step of the older images. */
#define INTEL_WIFI_ASSOC_STEP_LEGACY_FIRST INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD
#define INTEL_WIFI_ASSOC_STEP_LEGACY_LAST INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_REMOVE

/* The command header a command is sent with. */
enum intel_wifi_assoc_header {
	INTEL_WIFI_ASSOC_HEADER_LEGACY = 0,
	INTEL_WIFI_ASSOC_HEADER_WIDE = 1
};

/*
 * The kind of answer a command expects: none, one status word of zero, the
 * newer images' queue answer, an answer that is not read, one status word
 * whose low byte is 1 (the older images' station answer), or the older
 * images' time event answer, whose unique id the session keeps.
 */
enum intel_wifi_assoc_response_kind {
	INTEL_WIFI_ASSOC_RESPONSE_EMPTY = 0,
	INTEL_WIFI_ASSOC_RESPONSE_STATUS_ZERO = 1,
	INTEL_WIFI_ASSOC_RESPONSE_QUEUE = 2,
	INTEL_WIFI_ASSOC_RESPONSE_IGNORED = 3,
	INTEL_WIFI_ASSOC_RESPONSE_STATION = 4,
	INTEL_WIFI_ASSOC_RESPONSE_TIME_EVENT = 5
};

/*
 * One access category's parameters: the window exponents, AIFSN, and the TXOP
 * limit in units of 32 microseconds.
 */
struct intel_wifi_assoc_edca {
	uint8_t ecw_min;
	uint8_t ecw_max;
	uint8_t aifsn;
	uint16_t txop_32us;
};

/*
 * What the authentication stage needs: the addresses, the channel, the rates
 * and timing of the network, and the management queue's DMA addresses.
 *
 * The older images also need the valid transmit chains and the listen
 * interval (in beacon intervals) the association request announces, and
 * do not use the queue's DMA addresses: their transmit queues belong to the
 * host transport.  The newer images ignore those two fields.
 */
struct intel_wifi_assoc_profile {
	uint8_t station_address[6];
	uint8_t bssid[6];
	uint8_t channel;
	uint8_t channel_width_mhz;
	uint8_t rx_chain_mask;
	uint8_t tx_chain_mask;
	uint16_t listen_interval;
	uint8_t cck_ack_rates;
	uint8_t ofdm_ack_rates;
	uint8_t short_preamble;
	uint8_t short_slot;
	uint8_t qos;
	uint16_t beacon_interval_tu;
	uint8_t dtim_period;
	uint64_t queue_byte_count_address;
	uint64_t queue_descriptor_address;
	struct intel_wifi_assoc_edca edca[INTEL_WIFI_ASSOC_EDCA_COUNT];
};

/*
 * What an association that agreed a link with the access point adds to the
 * newer images' commands.
 *
 * valid is 0 when no link was agreed: the association stage then sends the
 * same commands as before links existed.  width_code and position are the
 * channel context's width and primary position codes; a width of 20 MHz
 * leaves the channel as the authentication stage set it.  qos asks for the
 * EDCA entries of edca (best effort, background, video, voice) and HT
 * marks an HT or wider link; protection asks for HT protection.  mimo says
 * the access point receives two streams, and ampdu_spacing and
 * ampdu_exponent are its A-MPDU limits.  data_queue asks for the queue of
 * TID 0 at the two addresses, which the QoS data of the link is sent on.
 *
 * he (0 or 1) marks an HE link of the newer images: the link command of
 * the association then carries the HE parameters (he_bss_color, 0 to 63,
 * and he_color_disabled, 0 or 1, from the access point's HE Operation) and
 * the station command the packet extension.  The older images take no HE
 * link (he 0).
 */
struct intel_wifi_assoc_link {
	uint8_t valid;
	uint8_t width_code;
	uint8_t position;
	uint8_t qos;
	uint8_t ht;
	uint8_t protection;
	uint8_t mimo;
	uint8_t ampdu_spacing;
	uint8_t ampdu_exponent;
	uint8_t data_queue;
	struct intel_wifi_assoc_edca edca[INTEL_WIFI_ASSOC_EDCA_COUNT];
	uint64_t data_queue_byte_count_address;
	uint64_t data_queue_descriptor_address;
	uint8_t he;
	uint8_t he_bss_color;
	uint8_t he_color_disabled;
};

/*
 * What the association stage adds from the access point's answer, and the
 * link the association agreed (zero when none).
 */
struct intel_wifi_assoc_update {
	uint16_t association_id;
	uint8_t dtim_period;
	uint8_t dtim_count;
	uint32_t beacon_arrive_time;
	uint64_t beacon_timestamp;
	struct intel_wifi_assoc_link link;
};

/*
 * common_generation identifies the host WLAN operation.  hardware_epoch
 * independently fences replies from a particular firmware boot.
 */
struct intel_wifi_assoc_command {
	enum intel_wifi_assoc_step step;
	enum intel_wifi_assoc_header header;
	enum intel_wifi_assoc_response_kind response_kind;
	uint8_t group;
	uint8_t opcode;
	uint8_t wire_version;
	uint8_t layout_version;
	uint8_t response_version;
	uint32_t sequence;
	uint64_t common_generation;
	uint32_t hardware_epoch;
	uint64_t deadline;
	uint8_t payload[INTEL_WIFI_ASSOC_PAYLOAD_MAX];
	size_t payload_length;
};

/* The firmware's answer to one command, as exchange reports it. */
struct intel_wifi_assoc_reply {
	enum intel_wifi_assoc_step step;
	uint8_t response_version;
	int32_t acknowledgement;
	uint32_t sequence;
	uint64_t common_generation;
	uint32_t hardware_epoch;
	uint8_t payload[INTEL_WIFI_ASSOC_RESPONSE_MAX];
	size_t payload_length;
};

/*
 * What a session of the older images keeps besides the common state: the
 * channel context layout, whether the time quota and the smart-FIFO state
 * are sent, the unique id of the time event once its answer came, the
 * first sequence number the transport gave each of the two transmit
 * queues, and which queues the transport has started (queue_started) and
 * stopped again in the rollback (queue_stopped), one bit per queue: bit 0
 * the data queue, bit 1 the management queue.  flush_stage is how far the
 * rollback's emptying of the queues got (INTEL_WIFI_ASSOC_LEGACY_FLUSH_*).
 */
struct intel_wifi_assoc_legacy_session {
	uint8_t phy_layout;
	uint8_t send_time_quota;
	uint8_t send_smart_fifo;
	uint8_t time_event_valid;
	uint32_t time_event_id;
	uint16_t queue_ssn[2];
	uint8_t queue_started;
	uint8_t queue_stopped;
	uint8_t flush_stage;
};

/*
 * How far the older images' rollback emptied the transmit queues: not
 * started, the station draining, the queues flushed, and done (the station
 * no longer draining).
 */
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_NONE	0U
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_DRAINING	1U
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_FLUSHED	2U
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_DONE	3U

/*
 * The command layouts of the selected firmware that the newer images'
 * session encodes by; begin copies them from the selected firmware
 * description.
 *
 * phy is the channel context layout (4 or 6), mac the interface setup layout
 * (2, 3 or 4), link the link setup layout (2, 7 or 8), peer the station
 * setup layout (1, 2 or 3; 0 is read as 1) and receive_chains the receive
 * chains layout (2 sends the version 2 command, 0 is read as 2, and
 * INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT skips the step).
 */
struct intel_wifi_assoc_layouts {
	uint8_t phy;
	uint8_t mac;
	uint8_t link;
	uint8_t peer;
	uint8_t receive_chains;
};

/*
 * One association session: the command set of the image, the current step
 * and its deadline, the firmware objects it has created, and the failure
 * that started a rollback.
 */
struct intel_wifi_assoc_state {
	struct intel_wifi_assoc_profile profile;
	struct intel_wifi_assoc_update update;
	uint64_t common_generation;
	uint32_t hardware_epoch;
	uint64_t last_common_generation;
	uint32_t next_sequence;
	uint32_t active_sequence;
	uint32_t last_completed_sequence;
	uint64_t deadline;
	uint32_t resources;
	enum intel_wifi_assoc_phase phase;
	enum intel_wifi_assoc_step step;
	int failure;
	uint8_t initialized;
	uint8_t update_valid;
	uint8_t session_ended;
	uint8_t station_api;
	struct intel_wifi_assoc_legacy_session legacy;
	struct intel_wifi_assoc_layouts layouts;
};

/*
 * exchange sends one descriptor and normalizes its command ACK and optional
 * response.  Any non-OK return is treated as uncertain and is never retried;
 * the state machine performs bounded reverse-order cleanup instead.
 *
 * queue_start and queue_stop are needed by the older images only, whose
 * transmit queues the host transport runs.  queue_start starts the
 * transport's queue before the firmware is told to enable it and reports
 * the first sequence number the queue starts at; when it fails, it leaves
 * the queue stopped.  queue_stop stops the transport's queue before the
 * firmware is told to disable it; it refuses (any other result than
 * INTEL_WIFI_ASSOC_OK, which fails the rollback) a queue that still holds
 * frames the firmware may read, since disabling or clearing such a queue
 * under a live firmware is what the rollback's flush avoids.  Both return
 * INTEL_WIFI_ASSOC_OK on success.
 *
 * For the older images' flush step, exchange also waits after the answer
 * until the transport has retired every frame of the two transmit queues,
 * or until the command's deadline is near; the step's deadline allows for
 * that wait (INTEL_WIFI_ASSOC_FLUSH_TIMEOUT_US).  Queues still holding
 * frames do not fail the exchange: queue_stop refuses them.
 */
struct intel_wifi_assoc_ops {
	uint64_t (*clock_us)(void *argument);
	int (*exchange)(void *argument, const struct intel_wifi_assoc_command *command, struct intel_wifi_assoc_reply *reply);
	int (*queue_start)(void *argument, uint8_t queue, uint16_t *ssn);
	int (*queue_stop)(void *argument, uint8_t queue);
};

/*
 * Zero-initialize state before first use; an IDLE rollback may be reused.
 *
 * The validation accepts the channel context layout 4 or 6, the interface
 * setup layout 2, 3 or 4 and the link setup layout 2, 7 or 8; the engine
 * encodes by the layouts of api (peer setup 1, 2 or 3, read with 0 as 1) and
 * skips the receive-chains step when receive_chains_layout is
 * INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT (0 is read as layout 2).
 */
int
drv_intel_wifi_assoc_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_assoc_mcast_filter_encode(
	const uint8_t bssid[6],
	uint8_t *output,
	size_t output_capacity);

/*
 * Encodes the MAC power command in layout 1 (40 bytes): the wrapper of
 * drv_intel_wifi_assoc_mac_power_encode_layout() for layout 1, returning
 * what it returns today.
 */
int
drv_intel_wifi_assoc_mac_power_encode(
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity);

/*
 * Encodes the MAC power command (1/0xa9) in a given layout.
 *
 * Input: layout is 1 (the 40-byte version 1) or 3 (the 20-byte version 3);
 * dtim_period (0 is taken as 1) and beacon_interval_ms (must not be 0) give
 * the keep-alive period, three DTIM intervals rounded up to whole seconds and
 * at least 25 s; output (must not be NULL) and output_capacity; length (must
 * not be NULL) receives the encoded length.
 * Output: OK with the command in output[0 .. *length) and *length 40 or 20:
 * the interface slot at 0, the power flags at 4 (0: power save off) and the
 * keep-alive period in seconds at 6, the rest 0.  Layout 1 gives the same
 * bytes as drv_intel_wifi_assoc_mac_power_encode().  On error output and
 * *length are not written.
 * Preconditions: none.  Pure apart from the outputs.
 * Errors: INTEL_WIFI_ASSOC_INVALID for NULL arguments or a beacon interval of
 * 0; INTEL_WIFI_ASSOC_UNSUPPORTED for another layout;
 * INTEL_WIFI_ASSOC_BUFFER_TOO_SMALL when output_capacity is below the
 * layout's size; INTEL_WIFI_ASSOC_OVERSIZED when the period does not fit in
 * 16 bits.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/power.h (struct
 * iwl_mac_power_cmd and struct iwl_mac_power_cmd_v2).
 * Untrusted input: the period is computed in 64 bits and checked before it
 * is stored.
 */
int
drv_intel_wifi_assoc_mac_power_encode_layout(
	uint8_t layout,
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity,
	size_t *length);

/*
 * Encodes the MAC power command (1/0xa9) in the layout the image speaks.
 *
 * Input: api (must not be NULL) whose mac_power_layout is 1 or 3 (0 is read
 * as 1); dtim_period, beacon_interval_ms, output and output_capacity as for
 * drv_intel_wifi_assoc_mac_power_encode_layout(); length and version (neither
 * may be NULL).
 * Output: OK with the command in output[0 .. *length) and the command's
 * version in *version (the layout): 40 bytes and 1 under layout 1, 20 bytes
 * and 3 under layout 3.  On error output, *length and *version are not
 * written.
 * Errors: those of drv_intel_wifi_assoc_mac_power_encode_layout(), and
 * INTEL_WIFI_ASSOC_INVALID for NULL arguments.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/mvm/power.c and
 * mld/power.c (the command version follows the firmware's version table).
 */
int
drv_intel_wifi_assoc_mac_power_request_build(
	const struct intel_wifi_fw_api *api,
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity,
	size_t *length,
	uint8_t *version);

int
drv_intel_wifi_assoc_mac_power_response_validate(
	const uint8_t *response,
	size_t response_length);

int
drv_intel_wifi_assoc_begin(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_assoc_profile *profile,
	uint64_t common_generation,
	uint32_t hardware_epoch,
	uint64_t now_us);

int
drv_intel_wifi_assoc_begin_update(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_update *update,
	uint64_t common_generation, uint32_t hardware_epoch, uint64_t now_us);
int drv_intel_wifi_assoc_current(const struct intel_wifi_assoc_state *state,
				  uint64_t now_us,
				  struct intel_wifi_assoc_command *command);
int drv_intel_wifi_assoc_accept(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_command *command,
	const struct intel_wifi_assoc_reply *reply, uint64_t now_us);
/*
 * Accepts only an unsolicited v2-layout SESSION_PROTECTION_NOTIF from the
 * current firmware epoch.  SESSION_EXPIRED means a successful ASSOC
 * protection end for this MAC cleared the private resource; EVENT_IGNORED
 * means another MAC/configuration, a start, or an unsuccessful notification
 * made no state change.
 *
 * A session of the older images takes their time event notice instead.
 * SESSION_EXPIRED means the notice reported the end of the session's time
 * event, or that the firmware could not schedule it, and the event needs no
 * removal; EVENT_IGNORED means another event or its start.  The session does
 * not wait for the start: it goes on once the event's answer came.
 */
int
drv_intel_wifi_assoc_session_event_accept(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t common_generation,
	uint32_t hardware_epoch);

int
drv_intel_wifi_assoc_expire(
	struct intel_wifi_assoc_state *state,
	uint64_t now_us);

int
drv_intel_wifi_assoc_cancel(
	struct intel_wifi_assoc_state *state,
	uint64_t common_generation,
	uint32_t hardware_epoch,
	uint64_t now_us);

int
drv_intel_wifi_assoc_drive(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_ops *ops,
	void *argument);

#endif
