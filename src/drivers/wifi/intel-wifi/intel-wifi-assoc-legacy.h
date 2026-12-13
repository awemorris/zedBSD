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
 * primary 20 MHz channel, the record layout of the image, the valid
 * transmit and receive chains (bit masks), the receive chain counts while
 * idle (static) and active (dynamic), and whether one-stream reception may
 * use both chains for diversity.
 *
 * width_code is the channel width (0: 20, 1: 40, 2: 80, 3: 160 MHz, the
 * WLAN_LINK_WIDTH_ codes) and control_position the primary channel's place
 * in it: its distance from the centre in 20 MHz channels, 0-3 below the
 * centre and 4-7 above it (0 for a 20 MHz channel).  Both are 0 for the
 * 20 MHz channel of the authentication stage.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * phy-ctxt.h (IWL_PHY_CHANNEL_MODE20 to IWL_PHY_CHANNEL_MODE160,
 * IWL_PHY_CTRL_POS_ABOVE and IWL_PHY_CTRL_POS_OFFS_MSK).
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
	uint8_t width_code;
	uint8_t control_position;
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

/*
 * The opcodes (classic group) and sizes of the binding, time quota,
 * station and time event commands, their answers and the time event
 * notice.
 *
 * The binding (24 bytes) ties up to three MAC contexts to one channel
 * context; an unused MAC slot holds the invalid context word.  The time
 * quota (64 bytes, the layout with a low-latency word) shares the
 * scheduler's 128 fragments among four bindings.  The station addition is
 * 48 bytes and the removal 4.  The binding and the station commands are
 * answered with one 32-bit status word: 0 for a binding that succeeded,
 * low byte 1 for a station that did.  The time event is 36 bytes; its
 * answer (16 bytes) carries the event's unique id, and its notice (24
 * bytes) reports the start (action bit 0) or the end (bit 1) of that event
 * with a status that is 0 when the firmware could not schedule it.  The
 * firmware keeps 16 stations; the auxiliary MAC index is 4.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (ADD_STA, REMOVE_STA, TIME_EVENT_CMD, TIME_EVENT_NOTIFICATION,
 * BINDING_CONTEXT_CMD, TIME_QUOTA_CMD), fw/api/binding.h (struct
 * iwl_binding_cmd_v1, struct iwl_time_quota_data, struct
 * iwl_time_quota_cmd, MAX_MACS_IN_BINDING, MAX_BINDINGS,
 * IWL_MVM_MAX_QUOTA), fw/api/context.h (FW_CTXT_INVALID), fw/api/sta.h
 * (struct iwl_mvm_add_sta_cmd, struct iwl_mvm_rm_sta_cmd, ADD_STA_SUCCESS,
 * IWL_ADD_STA_STATUS_MASK, enum iwl_sta_type), fw/api/time-event.h (struct
 * iwl_time_event_cmd, struct iwl_time_event_resp, struct
 * iwl_time_event_notif, TE_V2_NOTIF_HOST_EVENT_START,
 * TE_V2_NOTIF_HOST_EVENT_END, TE_BSS_STA_AGGRESSIVE_ASSOC) and
 * fw/api/mac.h (MAC_INDEX_AUX, IWL_STATION_COUNT_MAX).
 */
#define INTEL_WIFI_ASSOC_LEGACY_STA_OPCODE	0x18U
#define INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_OPCODE	0x19U
#define INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_OPCODE	0x29U
#define INTEL_WIFI_ASSOC_LEGACY_TIME_NOTICE_OPCODE	0x2aU
#define INTEL_WIFI_ASSOC_LEGACY_BINDING_OPCODE	0x2bU
#define INTEL_WIFI_ASSOC_LEGACY_QUOTA_OPCODE	0x2cU
#define INTEL_WIFI_ASSOC_LEGACY_BINDING_SIZE	24U
#define INTEL_WIFI_ASSOC_LEGACY_QUOTA_SIZE	64U
#define INTEL_WIFI_ASSOC_LEGACY_STA_SIZE	48U
#define INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_SIZE	4U
#define INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE	36U
#define INTEL_WIFI_ASSOC_LEGACY_STATUS_SIZE	4U
#define INTEL_WIFI_ASSOC_LEGACY_TIME_ANSWER_SIZE	16U
#define INTEL_WIFI_ASSOC_LEGACY_TIME_NOTICE_SIZE	24U
#define INTEL_WIFI_ASSOC_LEGACY_BINDING_MACS	3U
#define INTEL_WIFI_ASSOC_LEGACY_BINDINGS	4U
#define INTEL_WIFI_ASSOC_LEGACY_STATIONS	16U
#define INTEL_WIFI_ASSOC_LEGACY_STA_SUCCESS	1U
#define INTEL_WIFI_ASSOC_LEGACY_STA_STATUS_MASK	0xffU
#define INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_LINK	0U
#define INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_AUX	4U
#define INTEL_WIFI_ASSOC_LEGACY_AUX_MAC_ID	4U
#define INTEL_WIFI_ASSOC_LEGACY_EVENT_ASSOC	0U
#define INTEL_WIFI_ASSOC_LEGACY_NOTICE_START	0x01U
#define INTEL_WIFI_ASSOC_LEGACY_NOTICE_END	0x02U

/*
 * One binding command: the channel context (id and color) it binds to, the
 * action, and the MAC contexts bound to it (mac_count of them, at most
 * three).  Add and modify name at least one MAC context; remove names
 * none.
 */
struct intel_wifi_assoc_legacy_binding {
	uint8_t phy_id;
	uint8_t phy_color;
	uint8_t action;
	uint8_t mac_count;
	uint8_t mac_id[INTEL_WIFI_ASSOC_LEGACY_BINDING_MACS];
	uint8_t mac_color[INTEL_WIFI_ASSOC_LEGACY_BINDING_MACS];
};

/*
 * One time quota command: the bindings (binding_count of them, at most
 * four, each with its id and color) that have an active interface.  Each
 * binding serves one interface and receives an equal share of the
 * fragments; the remainder goes to the first.  No bindings means no
 * interface needs time.
 */
struct intel_wifi_assoc_legacy_quota {
	uint8_t binding_count;
	uint8_t binding_id[INTEL_WIFI_ASSOC_LEGACY_BINDINGS];
	uint8_t binding_color[INTEL_WIFI_ASSOC_LEGACY_BINDINGS];
};

/*
 * One station addition or modification.
 *
 * station_id is the firmware's station number; mac_id and mac_color name
 * the MAC context (the auxiliary station uses the auxiliary MAC index with
 * color 0).  station_type is the link station of an access point or the
 * auxiliary station of scanning.  modify is 0 to add and 1 to modify; a
 * modification carries the address and the queue mask only when
 * modify_queues asks for them.  tid_disable_tx bars TIDs from
 * transmission, queue_mask lists the transmit queues.  For a link
 * station: the spatial streams both ends receive (1 to 3), whether the
 * peer speaks HT (with its A-MPDU size exponent, 0 to 7: the HT exponent
 * 0 to 3 or the VHT one up to 7, and density, 0 to 7), whether it speaks
 * WMM, and the association id once associated.
 *
 * width_code is the link's width (0: 20, 1: 40, 2: 80, 3: 160 MHz, the
 * WLAN_LINK_WIDTH_ codes); it is written into the station flags of a link
 * station of an HT peer and must be 0 otherwise.
 *
 * The block-ack fields serve a modification (modify 1) of a link station:
 * modify_tid_disable asks the firmware to take tid_disable_tx (otherwise
 * the field is sent but not marked as changed); add_ba opens the receive
 * block-ack session of TID add_ba_tid (0-7) starting at sequence number
 * add_ba_ssn (0-4095) with a reorder window of rx_ba_window frames (1 to
 * 64); remove_ba closes the receive session of TID remove_ba_tid (0-7).
 * All are 0 for a command that changes no session.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * sta.h (struct iwl_mvm_add_sta_cmd, STA_FLG_FAT_EN_MSK and its widths,
 * STA_MODIFY_TID_DISABLE_TX, STA_MODIFY_ADD_BA_TID,
 * STA_MODIFY_REMOVE_BA_TID).
 */
struct intel_wifi_assoc_legacy_station {
	uint8_t station_id;
	uint8_t mac_id;
	uint8_t mac_color;
	uint8_t station_type;
	uint8_t modify;
	uint8_t modify_queues;
	uint8_t address[6];
	uint16_t tid_disable_tx;
	uint32_t queue_mask;
	uint8_t rx_streams;
	uint8_t ht;
	uint8_t ampdu_factor;
	uint8_t ampdu_density;
	uint8_t wme;
	uint16_t association_id;
	uint8_t width_code;
	uint8_t modify_tid_disable;
	uint8_t add_ba;
	uint8_t add_ba_tid;
	uint16_t add_ba_ssn;
	uint16_t rx_ba_window;
	uint8_t remove_ba;
	uint8_t remove_ba_tid;
};

/*
 * One time event to add: the MAC context (id and color), the event type,
 * the longest delay before it starts and its duration, both in time units
 * of 1024 microseconds.  The event starts at once, is not fragmented,
 * happens once and reports its start and end.
 */
struct intel_wifi_assoc_legacy_time_event {
	uint8_t mac_id;
	uint8_t mac_color;
	uint32_t event_type;
	uint32_t max_delay_tu;
	uint32_t duration_tu;
};

/*
 * The answer to a time event command: its status, the event type it
 * answers, the unique id the firmware gave the event, and the MAC context.
 */
struct intel_wifi_assoc_legacy_time_answer {
	uint32_t status;
	uint32_t event_type;
	uint32_t unique_id;
	uint8_t mac_id;
	uint8_t mac_color;
};

/*
 * A time event notice: the firmware's time stamp, the session and unique
 * ids, the MAC context, the action (start or end bits) and the status
 * (0 when the event could not be scheduled).
 */
struct intel_wifi_assoc_legacy_time_notice {
	uint32_t timestamp;
	uint32_t session_id;
	uint32_t unique_id;
	uint8_t mac_id;
	uint8_t mac_color;
	uint32_t action;
	uint32_t status;
};

/*
 * Encodes a binding command into payload.
 *
 * Reports INVALID for missing arguments, an unknown action or a MAC count
 * that does not fit the action, and OVERSIZED when the payload's capacity
 * is smaller than the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_binding_encode(
	const struct intel_wifi_assoc_legacy_binding *binding,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes a time quota command into payload.
 *
 * Reports INVALID for missing arguments, too many bindings or a binding id
 * out of range, and OVERSIZED when the payload's capacity is smaller than
 * the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_quota_encode(
	const struct intel_wifi_assoc_legacy_quota *quota,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes a station addition or modification into payload.
 *
 * Reports INVALID for missing arguments, a station number, MAC index or
 * station type out of range, an unusable link station address, or A-MPDU
 * parameters out of range, and OVERSIZED when the payload's capacity is
 * smaller than the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_station_encode(
	const struct intel_wifi_assoc_legacy_station *station,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the removal of station station_id into payload.
 *
 * Reports INVALID for missing arguments or a station number out of range,
 * and OVERSIZED when the payload's capacity is smaller than the command.
 * The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_station_remove_encode(
	uint8_t station_id,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the addition of a time event into payload.
 *
 * Reports INVALID for missing arguments, a MAC index out of range or a
 * zero duration, and OVERSIZED when the payload's capacity is smaller than
 * the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_time_event_encode(
	const struct intel_wifi_assoc_legacy_time_event *event,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the removal of the time event with unique_id of MAC context
 * mac_id and mac_color into payload.
 *
 * Reports INVALID for missing arguments or a MAC index out of range, and
 * OVERSIZED when the payload's capacity is smaller than the command.  The
 * length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_time_event_remove_encode(
	uint8_t mac_id,
	uint8_t mac_color,
	uint32_t unique_id,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Decodes the one-word status answer of a binding or station command.
 *
 * Reports INVALID for missing arguments and TRUNCATED for an answer of any
 * other length than one word.  The status is written on success only.
 */
int
drv_intel_wifi_assoc_legacy_status_decode(
	const uint8_t *answer,
	size_t length,
	uint32_t *status);

/*
 * Decodes the answer to a time event command.
 *
 * Reports INVALID for missing arguments and TRUNCATED for an answer of any
 * other length than the answer's.  The answer is written on success only.
 */
int
drv_intel_wifi_assoc_legacy_time_answer_decode(
	const uint8_t *answer,
	size_t length,
	struct intel_wifi_assoc_legacy_time_answer *decoded);

/*
 * Decodes a time event notice.
 *
 * Reports INVALID for missing arguments and TRUNCATED for a notice of any
 * other length than the notice's.  The notice is written on success only.
 */
int
drv_intel_wifi_assoc_legacy_time_notice_decode(
	const uint8_t *notice,
	size_t length,
	struct intel_wifi_assoc_legacy_time_notice *decoded);

/*
 * The transmit queue setup (classic group, 12 bytes) and the beacon filter
 * (44 bytes, the layout without the absolute thresholds' long form).
 *
 * The queue setup names the station, the TID and the scheduler queue, the
 * action (1 enable, 0 disable), the transmit FIFO, the aggregation window
 * and the first sequence number.  Queue 0 carries commands; the others
 * up to 31 can be set up.  TIDs 0 to 7 carry QoS data and TID 8 the rest.
 * The beacon filter is sent all zero: filtering off, so that every beacon
 * reaches the host.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (SCD_QUEUE_CFG, REPLY_BEACON_FILTERING_CMD), fw/api/tx.h
 * (struct iwl_scd_txq_cfg_cmd, SCD_CFG_ENABLE_QUEUE, SCD_CFG_DISABLE_QUEUE),
 * fw/api/power.h (struct iwl_beacon_filter_cmd) and iwl-trans.h
 * (IWL_MAX_HW_QUEUES, IWL_MAX_TID_COUNT).
 */
#define INTEL_WIFI_ASSOC_LEGACY_QUEUE_OPCODE	0x1dU
#define INTEL_WIFI_ASSOC_LEGACY_QUEUE_SIZE	12U
#define INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_OPCODE	0xd2U
#define INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_SIZE	44U
#define INTEL_WIFI_ASSOC_LEGACY_QUEUES	32U
#define INTEL_WIFI_ASSOC_LEGACY_TIDS	9U
#define INTEL_WIFI_ASSOC_LEGACY_FIFOS	8U

/*
 * One transmit queue setup: the scheduler queue, the station and TID it
 * serves, whether it is enabled, and for an enabled queue its transmit
 * FIFO, aggregation window and first sequence number (the transport's
 * start).  aggregate (0 or 1) asks the scheduler to build aggregates of
 * up to window frames from an enabled queue; it is written into byte 5 of
 * the command and must be 0 for a disabled queue.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_scd_txq_cfg_cmd).
 */
struct intel_wifi_assoc_legacy_queue {
	uint8_t queue;
	uint8_t station_id;
	uint8_t tid;
	uint8_t enable;
	uint8_t fifo;
	uint8_t window;
	uint16_t ssn;
	uint8_t aggregate;
};

/*
 * Encodes a transmit queue setup into payload.
 *
 * Reports INVALID for missing arguments or a queue, station, TID or FIFO
 * out of range, and OVERSIZED when the payload's capacity is smaller than
 * the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_queue_encode(
	const struct intel_wifi_assoc_legacy_queue *queue,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the beacon filter with filtering off into payload.
 *
 * Reports INVALID for missing arguments and OVERSIZED when the payload's
 * capacity is smaller than the command.  The length is returned on success
 * only.
 */
int
drv_intel_wifi_assoc_legacy_beacon_filter_encode(
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * The smart-FIFO configuration (classic group, 92 bytes) and the image
 * interface bit that says the firmware runs the smart FIFO itself.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (REPLY_SF_CFG_CMD), fw/api/sf.h (struct iwl_sf_cfg_cmd) and
 * fw/file.h (IWL_UCODE_TLV_API_SMART_FIFO_OFFLOAD).
 */
#define INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_OPCODE	0xd1U
#define INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_SIZE	92U
#define INTEL_WIFI_ASSOC_LEGACY_API_SMART_FIFO_OFFLOAD	68U

/*
 * Encodes the smart-FIFO configuration into payload: with associated 0 the
 * initial-off state of no bound interface, with associated 1 the full-on
 * state of one station associated with an access point that is not HT.
 *
 * Reports INVALID for missing arguments or associated above 1, and
 * OVERSIZED when the payload's capacity is smaller than the command.  The
 * length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_smart_fifo_encode(
	uint8_t associated,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * The commands that empty a station's transmit queues before they are
 * disabled: the station modification that sets or clears the drain-flow
 * flag (bit 12 of the station flags, with only that bit in the flag mask
 * and nothing else marked as changed), and the transmit path flush (classic
 * group, 8 bytes: the bit mask of the queues, then the flush control word,
 * whose bit 1 dumps the frames until the FIFO and the queues are empty).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (TXPATH_FLUSH), fw/api/sta.h (STA_FLG_DRAIN_FLOW,
 * STA_MODE_MODIFY), fw/api/tx.h (struct iwl_tx_path_flush_cmd_v1,
 * DUMP_TX_FIFO_FLUSH).
 */
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_OPCODE	0x1eU
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_SIZE	8U
#define INTEL_WIFI_ASSOC_LEGACY_FLUSH_DUMP_FIFO	0x0002U
#define INTEL_WIFI_ASSOC_LEGACY_STA_DRAIN_FLOW	0x00001000U

/*
 * Encodes the modification of station station_id of MAC context mac_id and
 * mac_color that sets (drain 1) or clears (drain 0) its drain-flow flag
 * into payload, changing nothing else.
 *
 * Reports INVALID for missing arguments, a station number or MAC index out
 * of range or drain above 1, and OVERSIZED when the payload's capacity is
 * smaller than the station command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_station_drain_encode(
	uint8_t station_id,
	uint8_t mac_id,
	uint8_t mac_color,
	uint8_t drain,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the flush of the transmit queues in queue_mask (bit n for queue
 * n, at least one of queues 1 to 31) into payload.
 *
 * Reports INVALID for missing arguments or a mask that names no queue the
 * host can set up, and OVERSIZED when the payload's capacity is smaller
 * than the command.  The length is returned on success only.
 */
int
drv_intel_wifi_assoc_legacy_flush_encode(
	uint32_t queue_mask,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * The steps of the session engine (intel-wifi-assoc.c) for the older
 * images.
 *
 * The engine keeps its order, deadlines, answers and rollback; these
 * functions give it the older images' commands.  The objects the session
 * creates are the MAC context (id 0, color 0), the channel context (id 0,
 * color 0), their binding (id 0), the access point's station (0), the data
 * queue (4, TID 0) and the management queue (5, TID 8), both on the best
 * effort FIFO, and the time event that protects the connection exchange.
 * TID 8 carries the frames without a QoS TID.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * txq.h (IWL_MVM_DQA_BSS_CLIENT_QUEUE, IWL_MVM_DQA_MIN_MGMT_QUEUE) and
 * iwl-trans.h (IWL_MAX_TID_COUNT).
 */
#define INTEL_WIFI_ASSOC_LEGACY_STATION_ID	0U
#define INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE	4U
#define INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_QUEUE	5U
#define INTEL_WIFI_ASSOC_LEGACY_DATA_TID	0U
#define INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_TID	8U

/*
 * Checks that api is an older image whose association commands are the
 * ones encoded here and, when session is not NULL, records in it the
 * channel context layout and whether the time quota and the smart-FIFO
 * state are sent.  Reports INVALID for a missing api and UNSUPPORTED for
 * another image.
 */
int
drv_intel_wifi_assoc_legacy_select(
	const struct intel_wifi_fw_api *api,
	struct intel_wifi_assoc_legacy_session *session);

/*
 * Reports whether the older images' commands can carry the link an
 * association agreed: 1 when they can, 0 when not.
 *
 * link: the association's link, not NULL.  A link with valid 0 is always
 * carried (1).  A valid link is carried when width_code is 0 to 2 (the
 * older images run 80 MHz at most); position is 0 at 20 MHz, 0 or 4 at
 * 40 MHz, and 0, 1, 4 or 5 at 80 MHz; qos, ht, protection and
 * mimo are 0 or 1; ampdu_spacing is 0 to 7 and ampdu_exponent 0 to 7 (an
 * HT exponent is 0 to 3, a VHT one up to 7, and the station command's
 * field takes both); data_queue is 0 (the older images' data queue
 * belongs to the transport); he is 0; and, for a QoS link, every EDCA entry
 * has window exponents of at most 15 with ecw_min not above ecw_max, an
 * AIFSN of at most 15 and a TXOP of at most 2047 units.
 * Untrusted input: reads only *link.
 */
int
drv_intel_wifi_assoc_legacy_link_valid(
	const struct intel_wifi_assoc_link *link);

/*
 * Reports whether the older images' commands can carry profile: 1 when
 * they can, 0 when not.  The engine has checked the common fields.
 */
int
drv_intel_wifi_assoc_legacy_profile_valid(
	const struct intel_wifi_assoc_profile *profile);

/*
 * Encodes the command of state's current step, which is one of the older
 * images' steps.  A queue enable needs the transport's start recorded and a
 * queue disable the transport's stop.  Reports INVALID for a step that is
 * not encodable now.
 */
int
drv_intel_wifi_assoc_legacy_step_encode(
	const struct intel_wifi_assoc_state *state,
	struct intel_wifi_assoc_command *command);

/*
 * Reports the step after state's current step in the authentication or
 * the association stage, or STEP_NONE when the stage ends with it.
 */
enum intel_wifi_assoc_step
drv_intel_wifi_assoc_legacy_step_next(
	const struct intel_wifi_assoc_state *state);

/*
 * Reports the removal of the newest object of state, or STEP_NONE when
 * nothing is left.  Before the first transmit queue is disabled it reports
 * the steps that empty the queues, in turn: the station's drain, the flush
 * of the two queues and the station's undrain.
 */
enum intel_wifi_assoc_step
drv_intel_wifi_assoc_legacy_rollback_step(
	const struct intel_wifi_assoc_state *state);

/*
 * Records the object step created or removed: certain 1 for an accepted
 * answer, 0 for a command without a clear answer, which may have created
 * its object but removed nothing.
 */
void
drv_intel_wifi_assoc_legacy_step_mark(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step step,
	int certain);

/*
 * Reports whether step enables (enable 1) or disables (enable 0) one of
 * the session's transmit queues: 1 with the queue number and its index in
 * the session's queue records (0 the data queue, 1 the management queue;
 * the queue's bit in queue_started and queue_stopped is 1 << index), 0 for
 * any other step.
 */
int
drv_intel_wifi_assoc_legacy_step_queue(
	enum intel_wifi_assoc_step step,
	uint8_t *queue,
	uint8_t *index,
	uint8_t *enable);

/*
 * Accepts a time event notice for state: SESSION_EXPIRED when it reports
 * the end of the session's time event, or that the firmware could not
 * schedule it; EVENT_IGNORED for another event or its start; DUPLICATE for
 * a second end; TRUNCATED for a notice of another length.
 */
int
drv_intel_wifi_assoc_legacy_notice_accept(
	struct intel_wifi_assoc_state *state,
	const uint8_t *notice,
	size_t length);

#endif
