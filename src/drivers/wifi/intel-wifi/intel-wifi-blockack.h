/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi block-ack firmware messages.
 *
 * The firmware reports what the access point acknowledged of an aggregate,
 * tells the driver when frames held for reordering may be released, and
 * keeps one receive session number per receive block-ack session of the
 * newer images.  This module encodes the commands that open and close a
 * receive session, decodes every block-ack notification of both firmware
 * generations and the aggregate transmit response of the older one, decodes
 * the reorder word of a received frame, tells which received frames can
 * belong to a receive session, and builds the block-ack request frame the
 * older images need the driver to send.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_BLOCKACK_H
#define KERN_DRIVERS_INTEL_WIFI_BLOCKACK_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-protocol.h"

/*
 * The receive session command of the newer images (group 5, opcode 0x16,
 * layout 2, 16 bytes; its answer is 4 bytes) and the number of sessions the
 * firmware keeps.  Action 0 opens a session and action 2 closes one.  A
 * received frame outside any session carries the session number 0x7f.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * datapath.h (RX_BAID_ALLOCATION_CONFIG_CMD, struct iwl_rx_baid_cfg_cmd,
 * enum iwl_rx_baid_action, struct iwl_rx_baid_cfg_resp, IWL_MAX_BAID) and
 * fw/api/rx.h (IWL_RX_REORDER_DATA_INVALID_BAID).
 */
#define INTEL_WIFI_BLOCKACK_SESSION_GROUP 0x05U
#define INTEL_WIFI_BLOCKACK_SESSION_OPCODE 0x16U
#define INTEL_WIFI_BLOCKACK_SESSION_LAYOUT 2U
#define INTEL_WIFI_BLOCKACK_SESSION_SIZE 16U
#define INTEL_WIFI_BLOCKACK_SESSION_ANSWER_SIZE 4U
#define INTEL_WIFI_BLOCKACK_SESSIONS 32U
#define INTEL_WIFI_BLOCKACK_NO_SESSION 0x7fU

/*
 * The block-ack notification (classic group, opcode 0xc5) in its two forms:
 * the compressed form of the newer images, 32 bytes and 8 bytes for each
 * queue entry, and the older form of the 8000 family, 28 bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (BA_NOTIF) and fw/api/tx.h (struct iwl_compressed_ba_notif,
 * struct iwl_compressed_ba_tfd, struct iwl_mvm_ba_notif).
 */
#define INTEL_WIFI_BLOCKACK_NOTICE_OPCODE 0xc5U
#define INTEL_WIFI_BLOCKACK_NOTICE_SIZE 32U
#define INTEL_WIFI_BLOCKACK_NOTICE_ENTRY_SIZE 8U
#define INTEL_WIFI_BLOCKACK_LEGACY_NOTICE_SIZE 28U

/*
 * The block-ack notice version of the core 107 images: the same layout, with
 * the rate word in format 3.  The notice decoder converts the rate when the
 * message's version is 7 and decodes any other version as today.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/tx.h
 * (struct iwl_compressed_ba_notif, version 7).
 */
#define INTEL_WIFI_BLOCKACK_NOTICE_V7_VERSION 7U

/*
 * The release notifications of the newer images (classic group): the
 * firmware's timer released a session up to a sequence number (opcode 0xc3,
 * 4 bytes), or a block-ack request of the access point did (opcode 0xc2,
 * 8 bytes).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (FRAME_RELEASE, BAR_FRAME_RELEASE) and fw/api/rx.h (struct
 * iwl_frame_release, struct iwl_bar_frame_release).
 */
#define INTEL_WIFI_BLOCKACK_RELEASE_OPCODE 0xc3U
#define INTEL_WIFI_BLOCKACK_RELEASE_SIZE 4U
#define INTEL_WIFI_BLOCKACK_REQUEST_RELEASE_OPCODE 0xc2U
#define INTEL_WIFI_BLOCKACK_REQUEST_RELEASE_SIZE 8U

/*
 * The aggregate transmit response of the 8000 family: the 36-byte head of
 * the transmit response, a status and sequence pair (4 bytes) for every
 * frame, then the scheduler's next sequence (4 bytes).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_tx_resp_v3, struct agg_tx_status).
 */
#define INTEL_WIFI_BLOCKACK_AGGREGATE_HEAD_SIZE 36U
#define INTEL_WIFI_BLOCKACK_AGGREGATE_ENTRY_SIZE 4U
#define INTEL_WIFI_BLOCKACK_AGGREGATE_FRAMES_MAX 64U

/*
 * The block-ack request frame: a control frame of 20 bytes (frame control,
 * duration, receiver, transmitter, BAR control, starting sequence control),
 * the FCS added by the hardware.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "BlockAckReq frame format"
 * (section number unverified).
 */
#define INTEL_WIFI_BLOCKACK_REQUEST_FRAME_SIZE 20U

/* The results of the block-ack module. */
enum intel_wifi_blockack_result {
	INTEL_WIFI_BLOCKACK_OK = 0,
	INTEL_WIFI_BLOCKACK_INVALID = 1,
	INTEL_WIFI_BLOCKACK_UNSUPPORTED = 2,
	INTEL_WIFI_BLOCKACK_TRUNCATED = 3,
	INTEL_WIFI_BLOCKACK_MALFORMED = 4,
	INTEL_WIFI_BLOCKACK_OVERSIZED = 5
};

/*
 * One queue position a compressed block-ack notification retires.
 *
 * queue is the firmware queue and index the 16-bit queue position before
 * which every frame of that queue is now done; scheduler_queue and tid are
 * what the firmware reported alongside.
 */
struct intel_wifi_blockack_retire {
	uint16_t queue;
	uint16_t index;
	uint8_t scheduler_queue;
	uint8_t tid;
	uint8_t reserved[2];
};

/*
 * The fixed part of a compressed block-ack notification.
 *
 * sent and acknowledged count the frames of the aggregate; rate_word is the
 * rate of the newer format the aggregate went out at; entry_count is how
 * many retire entries followed (they are decoded into the caller's array)
 * and peer_tid_count how many per-peer entries the firmware counted, which
 * the driver does not read.
 */
struct intel_wifi_blockack_notice {
	uint32_t flags;
	uint32_t query_bytes;
	uint32_t air_time;
	uint32_t rate_word;
	uint16_t query_frames;
	uint16_t sent;
	uint16_t acknowledged;
	uint16_t entry_count;
	uint16_t peer_tid_count;
	uint8_t station;
	uint8_t reduced_power;
	uint8_t rate_info;
	uint8_t retries;
	uint8_t rts_retries;
	uint8_t reserved;
};

/*
 * A block-ack notification of the 8000 family.
 *
 * The scheduler queue is retired up to scheduler_sequence.  sent and
 * acknowledged count the frames of the aggregate; this form names neither
 * the rate nor the table colour, which the driver keeps from the
 * aggregate's transmit response.
 */
struct intel_wifi_blockack_legacy_notice {
	uint64_t bitmap;
	uint16_t sequence_control;
	uint16_t scheduler_queue;
	uint16_t scheduler_sequence;
	uint8_t peer[6];
	uint8_t station;
	uint8_t tid;
	uint8_t sent;
	uint8_t acknowledged;
	uint8_t reduced_power;
	uint8_t reserved[3];
};

/* The status and sequence of one frame of an aggregate transmit response. */
struct intel_wifi_blockack_frame_status {
	uint16_t status;
	uint16_t sequence;
};

/*
 * An aggregate transmit response of the 8000 family (more than one frame).
 *
 * initial_rate is the rate word of the older format the aggregate started
 * at and table_color the colour of the rate table it used.  frame holds
 * frame_count status entries.  The response retires nothing by itself.
 */
struct intel_wifi_blockack_aggregate {
	struct intel_wifi_blockack_frame_status frame[INTEL_WIFI_BLOCKACK_AGGREGATE_FRAMES_MAX];
	uint32_t initial_rate;
	uint16_t scheduler_sequence;
	uint16_t sequence_control;
	uint8_t frame_count;
	uint8_t table_color;
	uint8_t queue;
	uint8_t tid;
};

/*
 * A release of held frames: every frame of the session before
 * next_sequence may be delivered.  station and tid are set only by a
 * release a block-ack request caused.
 */
struct intel_wifi_blockack_release {
	uint16_t next_sequence;
	uint8_t session;
	uint8_t station;
	uint8_t tid;
	uint8_t reserved[3];
};

/*
 * The reorder word of a received frame of the newer images.
 *
 * session is the receive session number (INTEL_WIFI_BLOCKACK_NO_SESSION
 * when the frame is in none, and in_session clear); sequence is the frame's
 * sequence number, next_sequence the next one the firmware expects, and
 * old marks a frame the firmware already released past.
 */
struct intel_wifi_blockack_reorder {
	uint16_t sequence;
	uint16_t next_sequence;
	uint8_t session;
	uint8_t in_session;
	uint8_t old;
	uint8_t reserved;
};

int
drv_intel_wifi_blockack_session_open_encode(
	uint8_t station,
	uint8_t tid,
	uint16_t start_sequence,
	uint16_t window,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

int
drv_intel_wifi_blockack_session_close_encode(
	uint8_t station,
	uint8_t tid,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

int
drv_intel_wifi_blockack_session_answer_decode(
	const struct intel_wifi_protocol_message *message,
	uint8_t *session);

int
drv_intel_wifi_blockack_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_notice *notice,
	struct intel_wifi_blockack_retire *retire,
	size_t retire_capacity);

int
drv_intel_wifi_blockack_legacy_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_legacy_notice *notice);

int
drv_intel_wifi_blockack_aggregate_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_aggregate *aggregate);

int
drv_intel_wifi_blockack_release_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_release *release);

int
drv_intel_wifi_blockack_request_release_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_release *release);

int
drv_intel_wifi_blockack_reorder_decode(
	uint32_t word,
	struct intel_wifi_blockack_reorder *reorder);

int
drv_intel_wifi_blockack_frame_tid(
	const uint8_t *frame,
	size_t length,
	uint8_t *tid);

int
drv_intel_wifi_blockack_request_frame_build(
	const uint8_t receiver[6],
	const uint8_t transmitter[6],
	uint8_t tid,
	uint16_t start_sequence,
	uint8_t *frame,
	size_t capacity,
	size_t *length);

#endif
