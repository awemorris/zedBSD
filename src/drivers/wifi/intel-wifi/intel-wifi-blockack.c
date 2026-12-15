/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi block-ack firmware messages.
 *
 * Receive sessions of the newer images: the driver opens one per receive
 * block-ack session with the station mask, the TID, the starting sequence
 * and the window, and gets back the session number the firmware will put in
 * the reorder word of every frame of that session.  Closing names the
 * station mask and the TID again.
 *
 * Transmit acknowledgement: on the newer images the compressed notification
 * lists, per firmware queue, the ring slot before which every frame is done;
 * the driver retires those frames as acknowledged.  On the 8000 family the
 * older notification names the scheduler queue and its next sequence, and
 * the aggregate transmit response (more than one frame) carries the rate and
 * table colour the driver keeps for the notification that follows, and the
 * status of every frame, used to spot frames the firmware gave up on.
 *
 * Release: the newer images release held frames by session number, from
 * their own timer or from a block-ack request of the access point.
 *
 * The block-ack request frame is built for the 8000 family, which leaves it
 * to the driver to move the access point's window past frames it dropped:
 * compressed, with the TID, starting at the sequence after the last dropped
 * frame.
 *
 * Every decoder checks the message's group, opcode and length before it
 * reads a field, and every encoder checks the caller's capacity before it
 * writes one.
 */

#include "intel-wifi-blockack.h"
#include "intel-wifi-fwapi.h"
#include "intel-wifi-rate.h"
#include "intel-wifi-tx.h"
#include <drivers/kapi/kcrt.h>

#include <stdint.h>

/*
 * The layout of the receive session command (16 bytes).
 *
 * Bytes 0-3 are the action (0 opens a session, 2 closes one), 4-7 the mask of
 * stations (bit n for station n), byte 8 the TID, 9-11 reserved (0).  An
 * open command also carries the starting sequence in bytes 12-13 and the
 * window size in bytes 14-15; a close command leaves them 0.  The answer is
 * one 32-bit value, the session number.  Every multi-byte field is little
 * endian.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * datapath.h (struct iwl_rx_baid_cfg_cmd, struct iwl_rx_baid_cfg_cmd_alloc,
 * struct iwl_rx_baid_cfg_cmd_remove, enum iwl_rx_baid_action, struct
 * iwl_rx_baid_cfg_resp).
 */
#define BLOCKACK_SESSION_ACTION_OPEN 0UL
#define BLOCKACK_SESSION_ACTION_CLOSE 2UL
#define BLOCKACK_SESSION_ACTION_OFFSET 0U
#define BLOCKACK_SESSION_STATIONS_OFFSET 4U
#define BLOCKACK_SESSION_TID_OFFSET 8U
#define BLOCKACK_SESSION_SEQUENCE_OFFSET 12U
#define BLOCKACK_SESSION_WINDOW_OFFSET 14U
#define BLOCKACK_STATION_MAX 31U
#define BLOCKACK_TID_MAX 7U
#define BLOCKACK_SEQUENCE_MAX 4095U
#define BLOCKACK_WINDOW_MAX 64U

/*
 * The layout of the compressed block-ack notification.
 *
 * Bytes 0-3 are the flags, 4 the station, 5 the reduced power, 6 the rate
 * information, 7 the retry count, 8-11 the queried byte count, 12-13 the
 * queried frame count, 14-15 the number of frames sent, 16-17 the number
 * acknowledged, 18 the RTS retry count, 19 reserved, 20-23 the air time,
 * 24-27 the rate word, 28-29 the number of retire entries and 30-31 the
 * number of per-peer entries.  The retire entries follow from byte 32, 8
 * bytes each: queue (2 bytes), index (2), scheduler queue (1), TID (1) and 2
 * reserved.  The per-peer entries follow the retire entries; the driver does
 * not read them, so they are not counted in the length it requires.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_compressed_ba_notif, struct iwl_compressed_ba_tfd).
 */
#define BLOCKACK_NOTICE_FLAGS_OFFSET 0U
#define BLOCKACK_NOTICE_STATION_OFFSET 4U
#define BLOCKACK_NOTICE_REDUCED_POWER_OFFSET 5U
#define BLOCKACK_NOTICE_RATE_INFO_OFFSET 6U
#define BLOCKACK_NOTICE_RETRIES_OFFSET 7U
#define BLOCKACK_NOTICE_QUERY_BYTES_OFFSET 8U
#define BLOCKACK_NOTICE_QUERY_FRAMES_OFFSET 12U
#define BLOCKACK_NOTICE_SENT_OFFSET 14U
#define BLOCKACK_NOTICE_ACKNOWLEDGED_OFFSET 16U
#define BLOCKACK_NOTICE_RTS_RETRIES_OFFSET 18U
#define BLOCKACK_NOTICE_AIR_TIME_OFFSET 20U
#define BLOCKACK_NOTICE_RATE_OFFSET 24U
#define BLOCKACK_NOTICE_ENTRY_COUNT_OFFSET 28U
#define BLOCKACK_NOTICE_PEER_COUNT_OFFSET 30U
#define BLOCKACK_ENTRY_QUEUE_OFFSET 0U
#define BLOCKACK_ENTRY_INDEX_OFFSET 2U
#define BLOCKACK_ENTRY_SCHEDULER_QUEUE_OFFSET 4U
#define BLOCKACK_ENTRY_TID_OFFSET 5U

/*
 * The layout of the block-ack notification of the 8000 family (28 bytes).
 *
 * Bytes 0-5 are the peer address, 6-7 reserved, 8 the station, 9 the TID,
 * 10-11 the sequence control, 12-19 the bitmap, 20-21 the scheduler queue,
 * 22-23 the scheduler sequence, 24 the frames sent, 25 the frames
 * acknowledged, 26 the reduced power and 27 reserved.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_mvm_ba_notif).
 */
#define BLOCKACK_LEGACY_PEER_OFFSET 0U
#define BLOCKACK_LEGACY_STATION_OFFSET 8U
#define BLOCKACK_LEGACY_TID_OFFSET 9U
#define BLOCKACK_LEGACY_SEQUENCE_CONTROL_OFFSET 10U
#define BLOCKACK_LEGACY_BITMAP_OFFSET 12U
#define BLOCKACK_LEGACY_SCHEDULER_QUEUE_OFFSET 20U
#define BLOCKACK_LEGACY_SCHEDULER_SEQUENCE_OFFSET 22U
#define BLOCKACK_LEGACY_SENT_OFFSET 24U
#define BLOCKACK_LEGACY_ACKNOWLEDGED_OFFSET 25U
#define BLOCKACK_LEGACY_REDUCED_POWER_OFFSET 26U

/*
 * The layout of the aggregate transmit response of the 8000 family.
 *
 * Byte 0 is the number of frames, 4-7 the rate word the aggregate started
 * at, 28-29 the sequence control, 32 the rate table information (the colour
 * of the rate table in bits 4-6), 33 the receiver and TID (the TID in the
 * low four bits).  From byte 36 each frame has a 16-bit status and a 16-bit
 * sequence; after the last frame comes the scheduler's next sequence, 32
 * bits of which the low 12 are the sequence (the 8000 family; the newer
 * families use 16 bits but do not send this response).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_tx_resp_v3, struct agg_tx_status,
 * TX_RES_RATE_TABLE_COLOR_POS, TX_RES_RATE_TABLE_COLOR_MSK,
 * IWL_TX_RES_GET_TID) and drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_get_scd_ssn: the 12-bit mask below the 22000 family).
 */
#define BLOCKACK_AGGREGATE_FRAMES_OFFSET 0U
#define BLOCKACK_AGGREGATE_RATE_OFFSET 4U
#define BLOCKACK_AGGREGATE_SEQUENCE_CONTROL_OFFSET 28U
#define BLOCKACK_AGGREGATE_TABLE_INFO_OFFSET 32U
#define BLOCKACK_AGGREGATE_RECEIVER_TID_OFFSET 33U
#define BLOCKACK_AGGREGATE_COLOR_SHIFT 4U
#define BLOCKACK_AGGREGATE_COLOR_MASK 0x07U
#define BLOCKACK_AGGREGATE_TID_MASK 0x0fU
#define BLOCKACK_AGGREGATE_SEQUENCE_MASK 0x00000fffUL
#define BLOCKACK_AGGREGATE_TAIL_SIZE 4U

/*
 * The layout of the release notifications of the newer images.
 *
 * A timer release (4 bytes) has the session number in byte 0, a reserved
 * byte, and the next sequence in the low 12 bits of bytes 2-3.  A release a
 * block-ack request caused (8 bytes) has two 32-bit words: the first holds
 * the TID in bits 0-3 and the station in bits 4-8, the second the next
 * sequence in bits 0-11, the frame's sequence in bits 12-23 (not read) and
 * the session number in bits 24-29.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rx.h (struct iwl_frame_release, struct iwl_bar_frame_release, enum
 * iwl_bar_frame_release_sta_tid, enum iwl_bar_frame_release_ba_info).
 */
#define BLOCKACK_RELEASE_SESSION_OFFSET 0U
#define BLOCKACK_RELEASE_SEQUENCE_OFFSET 2U
#define BLOCKACK_RELEASE_SEQUENCE_MASK 0x0fffU
#define BLOCKACK_REQUEST_RELEASE_TID_MASK 0x0000000fUL
#define BLOCKACK_REQUEST_RELEASE_STATION_MASK 0x000001f0UL
#define BLOCKACK_REQUEST_RELEASE_STATION_SHIFT 4U
#define BLOCKACK_REQUEST_RELEASE_SEQUENCE_MASK 0x00000fffUL
#define BLOCKACK_REQUEST_RELEASE_SESSION_MASK 0x3f000000UL
#define BLOCKACK_REQUEST_RELEASE_SESSION_SHIFT 24U

/*
 * The layout of the reorder word of a received frame.
 *
 * Bits 0-11 are the next sequence the firmware expects, 12-23 the frame's
 * sequence, 24-30 the session number and bit 31 marks a frame older than
 * the firmware's window.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rx.h (enum iwl_rx_mpdu_reorder_data).
 */
#define BLOCKACK_REORDER_NEXT_MASK 0x00000fffUL
#define BLOCKACK_REORDER_SEQUENCE_MASK 0x00fff000UL
#define BLOCKACK_REORDER_SEQUENCE_SHIFT 12U
#define BLOCKACK_REORDER_SESSION_MASK 0x7f000000UL
#define BLOCKACK_REORDER_SESSION_SHIFT 24U
#define BLOCKACK_REORDER_OLD 0x80000000UL

/*
 * The layout of the block-ack request frame (compressed, 20 bytes).
 *
 * Bytes 0-1 are the frame control (type control, subtype block-ack
 * request: 0x0084), 2-3 the duration (0; the hardware fills it), 4-9 the
 * receiver, 10-15 the transmitter, 16-17 the request control (bit 2 marks
 * the compressed form, bits 12-15 hold the TID) and 18-19 the starting
 * sequence control (the sequence in bits 4-15).  Every 16-bit field is
 * little endian.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "BlockAckReq frame format"
 * (section number unverified), checked against Linux 7.2
 * include/linux/ieee80211-ht.h (struct ieee80211_bar,
 * IEEE80211_BAR_CTRL_CBMTID_COMPRESSED_BA, IEEE80211_BAR_CTRL_TID_INFO_SHIFT)
 * and include/linux/ieee80211.h (IEEE80211_FTYPE_CTL, IEEE80211_STYPE_BACK_REQ)
 * and FreeBSD 15.0 sys/net80211/ieee80211.h (struct ieee80211_frame_bar,
 * IEEE80211_BAR_COMP, IEEE80211_BAR_TID_S, IEEE80211_BAR_SEQ_START_S,
 * IEEE80211_FC0_SUBTYPE_BAR).
 */
#define BLOCKACK_FRAME_CONTROL 0x0084U
#define BLOCKACK_FRAME_RECEIVER_OFFSET 4U
#define BLOCKACK_FRAME_TRANSMITTER_OFFSET 10U
#define BLOCKACK_FRAME_CONTROL_OFFSET 16U
#define BLOCKACK_FRAME_SEQUENCE_OFFSET 18U
#define BLOCKACK_FRAME_COMPRESSED 0x0004U
#define BLOCKACK_FRAME_TID_SHIFT 12U
#define BLOCKACK_FRAME_SEQUENCE_SHIFT 4U
#define BLOCKACK_ADDRESS_SIZE 6U

/*
 * The fields of a received frame that decide whether it can belong to a
 * receive session: the type and subtype bits and the DS bits of the frame
 * control, the group bit of the receiver address (its first byte, at the
 * receiver offset above), and where the QoS control lies after a three- or
 * four-address header.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "Frame Control field",
 * "Data frame format" and "QoS Control field" (section numbers unverified).
 */
#define BLOCKACK_FRAME_ADDRESS_END 10U
#define BLOCKACK_FRAME_TYPE_MASK 0x000cU
#define BLOCKACK_FRAME_TYPE_DATA 0x0008U
#define BLOCKACK_FRAME_SUBTYPE_QOS 0x0080U
#define BLOCKACK_FRAME_SUBTYPE_NO_DATA 0x0040U
#define BLOCKACK_FRAME_DS_MASK 0x0300U
#define BLOCKACK_ADDRESS_GROUP 0x01U
#define BLOCKACK_FRAME_QOS_OFFSET 24U
#define BLOCKACK_FRAME_QOS_OFFSET_FOUR 30U
#define BLOCKACK_FRAME_QOS_TID_MASK 0x0fU

/* Checks a message's group, opcode and payload length before a field is read. */
static int blockack_message_check(const struct intel_wifi_protocol_message *message, uint8_t group, uint8_t opcode, size_t minimum);

/* Encodes the part both receive session commands share. */
static void blockack_session_encode_head(uint8_t *payload, uint32_t action, uint8_t station, uint8_t tid);

/* Reads a 16-bit little endian value. */
static uint16_t blockack_get_le16(const uint8_t *bytes);

/* Reads a 32-bit little endian value. */
static uint32_t blockack_get_le32(const uint8_t *bytes);

/* Stores a 16-bit little endian value. */
static void blockack_put_le16(uint8_t *bytes, uint16_t value);

/* Stores a 32-bit little endian value. */
static void blockack_put_le32(uint8_t *bytes, uint32_t value);

/*
 * Encodes the command that opens a receive session.
 *
 * Reports TRUNCATED when capacity is below INTEL_WIFI_BLOCKACK_SESSION_SIZE
 * and INVALID for a station above 31, a TID above 7, a sequence above 4095
 * or a window of 0 or above 64.
 */
int
drv_intel_wifi_blockack_session_open_encode(
	uint8_t station,
	uint8_t tid,
	uint16_t start_sequence,
	uint16_t window,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments. */
	if (payload == NULL || length == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a buffer too small, writing nothing. */
	if (capacity < INTEL_WIFI_BLOCKACK_SESSION_SIZE)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Refuses a station, TID, sequence or window the firmware cannot hold. */
	if (station > BLOCKACK_STATION_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (tid > BLOCKACK_TID_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (start_sequence > BLOCKACK_SEQUENCE_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (window == 0U || window > BLOCKACK_WINDOW_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Writes the action, the station mask and the TID. */
	blockack_session_encode_head(payload, (uint32_t)BLOCKACK_SESSION_ACTION_OPEN, station, tid);

	/* Writes the starting sequence and the window. */
	blockack_put_le16(payload + BLOCKACK_SESSION_SEQUENCE_OFFSET, start_sequence);
	blockack_put_le16(payload + BLOCKACK_SESSION_WINDOW_OFFSET, window);

	/* Succeeded: the command is 16 bytes long. */
	*length = INTEL_WIFI_BLOCKACK_SESSION_SIZE;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Encodes the command that closes a receive session.
 *
 * Reports TRUNCATED when capacity is below INTEL_WIFI_BLOCKACK_SESSION_SIZE
 * and INVALID for a station above 31 or a TID above 7.
 */
int
drv_intel_wifi_blockack_session_close_encode(
	uint8_t station,
	uint8_t tid,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments. */
	if (payload == NULL || length == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a buffer too small, writing nothing. */
	if (capacity < INTEL_WIFI_BLOCKACK_SESSION_SIZE)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Refuses a station or TID the firmware cannot hold. */
	if (station > BLOCKACK_STATION_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (tid > BLOCKACK_TID_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Writes the action, the station mask and the TID; the rest stays 0. */
	blockack_session_encode_head(payload, (uint32_t)BLOCKACK_SESSION_ACTION_CLOSE, station, tid);

	/* Succeeded: the command is 16 bytes long. */
	*length = INTEL_WIFI_BLOCKACK_SESSION_SIZE;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes the answer to the command that opens a receive session.
 *
 * Reports INVALID for a message of another group or opcode, TRUNCATED for a
 * payload shorter than INTEL_WIFI_BLOCKACK_SESSION_ANSWER_SIZE and
 * MALFORMED for a session number of INTEL_WIFI_BLOCKACK_SESSIONS or more.
 */
int
drv_intel_wifi_blockack_session_answer_decode(
	const struct intel_wifi_protocol_message *message,
	uint8_t *session)
{
	uint32_t number;
	int result;

	/* Refuses a missing destination. */
	if (session == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is the answer and is long enough. */
	result = blockack_message_check(message,
					INTEL_WIFI_BLOCKACK_SESSION_GROUP,
					INTEL_WIFI_BLOCKACK_SESSION_OPCODE,
					INTEL_WIFI_BLOCKACK_SESSION_ANSWER_SIZE);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Refuses a session number beyond the sessions the firmware keeps. */
	number = blockack_get_le32(message->payload);
	if (number >= INTEL_WIFI_BLOCKACK_SESSIONS)
		return INTEL_WIFI_BLOCKACK_MALFORMED;

	/* Succeeded: the session number the firmware allocated. */
	*session = (uint8_t)number;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes a compressed block-ack notification and its retire entries.
 *
 * Reports TRUNCATED when the payload is shorter than the entries it
 * announces and OVERSIZED when they exceed retire_capacity; nothing is
 * retired from a notice that fails.  When the message's version is
 * INTEL_WIFI_BLOCKACK_NOTICE_V7_VERSION the rate word is converted from
 * format 3 to format 2; any other version keeps the word as it is.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/
 * tx.h (struct iwl_compressed_ba_notif, tx_rate).
 */
int
drv_intel_wifi_blockack_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_notice *notice,
	struct intel_wifi_blockack_retire *retire,
	size_t retire_capacity)
{
	struct intel_wifi_blockack_notice decoded;
	const uint8_t *entry;
	size_t required;
	size_t index;
	int result;

	/* Refuses a missing destination. */
	if (notice == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is a block-ack notification with its fixed part. */
	result = blockack_message_check(message,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BLOCKACK_NOTICE_OPCODE,
					INTEL_WIFI_BLOCKACK_NOTICE_SIZE);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Reads the fixed part. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.flags = blockack_get_le32(message->payload + BLOCKACK_NOTICE_FLAGS_OFFSET);
	decoded.station = message->payload[BLOCKACK_NOTICE_STATION_OFFSET];
	decoded.reduced_power = message->payload[BLOCKACK_NOTICE_REDUCED_POWER_OFFSET];
	decoded.rate_info = message->payload[BLOCKACK_NOTICE_RATE_INFO_OFFSET];
	decoded.retries = message->payload[BLOCKACK_NOTICE_RETRIES_OFFSET];
	decoded.query_bytes = blockack_get_le32(message->payload + BLOCKACK_NOTICE_QUERY_BYTES_OFFSET);
	decoded.query_frames = blockack_get_le16(message->payload + BLOCKACK_NOTICE_QUERY_FRAMES_OFFSET);
	decoded.sent = blockack_get_le16(message->payload + BLOCKACK_NOTICE_SENT_OFFSET);
	decoded.acknowledged = blockack_get_le16(message->payload + BLOCKACK_NOTICE_ACKNOWLEDGED_OFFSET);
	decoded.rts_retries = message->payload[BLOCKACK_NOTICE_RTS_RETRIES_OFFSET];
	decoded.air_time = blockack_get_le32(message->payload + BLOCKACK_NOTICE_AIR_TIME_OFFSET);
	decoded.rate_word = blockack_get_le32(message->payload + BLOCKACK_NOTICE_RATE_OFFSET);

	/*
	 * Version 7 carries the rate in format 3; the callers read format 2,
	 * so the word is converted and the converted word is kept.  Any other
	 * version is read as it is.
	 */
	if (message->version == INTEL_WIFI_BLOCKACK_NOTICE_V7_VERSION) {
		decoded.rate_word = drv_intel_wifi_rate_to_v2(decoded.rate_word,
							      INTEL_WIFI_RATE_WORD_FORMAT_V3);
	}
	decoded.entry_count = blockack_get_le16(message->payload + BLOCKACK_NOTICE_ENTRY_COUNT_OFFSET);
	decoded.peer_tid_count = blockack_get_le16(message->payload + BLOCKACK_NOTICE_PEER_COUNT_OFFSET);

	/*
	 * Requires the payload to hold every retire entry it announces.  The
	 * per-peer entries after them are not read, so they are not counted.
	 */
	required = INTEL_WIFI_BLOCKACK_NOTICE_SIZE +
		   (size_t)decoded.entry_count * INTEL_WIFI_BLOCKACK_NOTICE_ENTRY_SIZE;
	if (message->payload_length < required)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Refuses more entries than the caller has room for. */
	if ((size_t)decoded.entry_count > retire_capacity)
		return INTEL_WIFI_BLOCKACK_OVERSIZED;

	/* Refuses to decode entries into a missing array. */
	if (decoded.entry_count != 0U && retire == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Reads the retire entries, now that every check has passed. */
	for (index = 0U; index < (size_t)decoded.entry_count; index++) {
		entry = message->payload +
			INTEL_WIFI_BLOCKACK_NOTICE_SIZE +
			index * INTEL_WIFI_BLOCKACK_NOTICE_ENTRY_SIZE;
		retire[index].queue = blockack_get_le16(entry + BLOCKACK_ENTRY_QUEUE_OFFSET);
		retire[index].index = blockack_get_le16(entry + BLOCKACK_ENTRY_INDEX_OFFSET);
		retire[index].scheduler_queue = entry[BLOCKACK_ENTRY_SCHEDULER_QUEUE_OFFSET];
		retire[index].tid = entry[BLOCKACK_ENTRY_TID_OFFSET];
		retire[index].reserved[0] = 0U;
		retire[index].reserved[1] = 0U;
	}

	/* Succeeded: the fixed part, with the retire entries in the array. */
	*notice = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes a block-ack notification of the 8000 family.
 *
 * Reports TRUNCATED for a payload shorter than
 * INTEL_WIFI_BLOCKACK_LEGACY_NOTICE_SIZE and MALFORMED for a TID above 7.
 */
int
drv_intel_wifi_blockack_legacy_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_legacy_notice *notice)
{
	struct intel_wifi_blockack_legacy_notice decoded;
	uint64_t low;
	uint64_t high;
	int result;

	/* Refuses a missing destination. */
	if (notice == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is a block-ack notification of 28 bytes or more. */
	result = blockack_message_check(message,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BLOCKACK_NOTICE_OPCODE,
					INTEL_WIFI_BLOCKACK_LEGACY_NOTICE_SIZE);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Refuses a TID no traffic identifier has. */
	if (message->payload[BLOCKACK_LEGACY_TID_OFFSET] > BLOCKACK_TID_MAX)
		return INTEL_WIFI_BLOCKACK_MALFORMED;

	/* Reads the fields. */
	kern_memset(&decoded, 0, sizeof(decoded));
	kern_memcpy(decoded.peer, message->payload + BLOCKACK_LEGACY_PEER_OFFSET, BLOCKACK_ADDRESS_SIZE);
	decoded.station = message->payload[BLOCKACK_LEGACY_STATION_OFFSET];
	decoded.tid = message->payload[BLOCKACK_LEGACY_TID_OFFSET];
	decoded.sequence_control = blockack_get_le16(message->payload + BLOCKACK_LEGACY_SEQUENCE_CONTROL_OFFSET);
	low = blockack_get_le32(message->payload + BLOCKACK_LEGACY_BITMAP_OFFSET);
	high = blockack_get_le32(message->payload + BLOCKACK_LEGACY_BITMAP_OFFSET + 4U);
	decoded.bitmap = low | (high << 32);
	decoded.scheduler_queue = blockack_get_le16(message->payload + BLOCKACK_LEGACY_SCHEDULER_QUEUE_OFFSET);
	decoded.scheduler_sequence = blockack_get_le16(message->payload + BLOCKACK_LEGACY_SCHEDULER_SEQUENCE_OFFSET);
	decoded.sent = message->payload[BLOCKACK_LEGACY_SENT_OFFSET];
	decoded.acknowledged = message->payload[BLOCKACK_LEGACY_ACKNOWLEDGED_OFFSET];
	decoded.reduced_power = message->payload[BLOCKACK_LEGACY_REDUCED_POWER_OFFSET];

	/* Succeeded: the notification. */
	*notice = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes an aggregate transmit response of the 8000 family.
 *
 * Reports INVALID for a response of one frame (the ordinary transmit
 * decoder takes those), OVERSIZED for more than
 * INTEL_WIFI_BLOCKACK_AGGREGATE_FRAMES_MAX frames and TRUNCATED for a
 * payload shorter than the frames it announces.
 */
int
drv_intel_wifi_blockack_aggregate_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_aggregate *aggregate)
{
	struct intel_wifi_blockack_aggregate decoded;
	const uint8_t *frame;
	size_t required;
	size_t count;
	size_t index;
	int result;

	/* Refuses a missing destination. */
	if (aggregate == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is a transmit response with at least its first byte. */
	result = blockack_message_check(message,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_TX_LEGACY_OPCODE,
					1U);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Takes the number of frames: one frame is not an aggregate. */
	count = message->payload[BLOCKACK_AGGREGATE_FRAMES_OFFSET];
	if (count < 2U)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (count > INTEL_WIFI_BLOCKACK_AGGREGATE_FRAMES_MAX)
		return INTEL_WIFI_BLOCKACK_OVERSIZED;

	/* Requires the head, every frame's status and the scheduler's sequence. */
	required = INTEL_WIFI_BLOCKACK_AGGREGATE_HEAD_SIZE +
		   count * INTEL_WIFI_BLOCKACK_AGGREGATE_ENTRY_SIZE +
		   BLOCKACK_AGGREGATE_TAIL_SIZE;
	if (message->payload_length < required)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Reads the head. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.frame_count = (uint8_t)count;
	decoded.initial_rate = blockack_get_le32(message->payload + BLOCKACK_AGGREGATE_RATE_OFFSET);
	decoded.sequence_control = blockack_get_le16(message->payload + BLOCKACK_AGGREGATE_SEQUENCE_CONTROL_OFFSET);
	decoded.table_color = (uint8_t)((message->payload[BLOCKACK_AGGREGATE_TABLE_INFO_OFFSET] >> BLOCKACK_AGGREGATE_COLOR_SHIFT) & BLOCKACK_AGGREGATE_COLOR_MASK);
	decoded.tid = (uint8_t)(message->payload[BLOCKACK_AGGREGATE_RECEIVER_TID_OFFSET] & BLOCKACK_AGGREGATE_TID_MASK);
	decoded.queue = message->queue;

	/* Reads the status and sequence of every frame. */
	for (index = 0U; index < count; index++) {
		frame = message->payload +
			INTEL_WIFI_BLOCKACK_AGGREGATE_HEAD_SIZE +
			index * INTEL_WIFI_BLOCKACK_AGGREGATE_ENTRY_SIZE;
		decoded.frame[index].status = blockack_get_le16(frame);
		decoded.frame[index].sequence = blockack_get_le16(frame + 2U);
	}

	/* Reads the scheduler's next sequence, which follows the last frame. */
	frame = message->payload +
		INTEL_WIFI_BLOCKACK_AGGREGATE_HEAD_SIZE +
		count * INTEL_WIFI_BLOCKACK_AGGREGATE_ENTRY_SIZE;
	decoded.scheduler_sequence = (uint16_t)(blockack_get_le32(frame) & BLOCKACK_AGGREGATE_SEQUENCE_MASK);

	/* Succeeded: the aggregate response. */
	*aggregate = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes a release the firmware's timer made.
 *
 * Reports TRUNCATED for a short payload and MALFORMED for a session number
 * of INTEL_WIFI_BLOCKACK_SESSIONS or more.
 */
int
drv_intel_wifi_blockack_release_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_release *release)
{
	struct intel_wifi_blockack_release decoded;
	int result;

	/* Refuses a missing destination. */
	if (release == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is a timer release of four bytes or more. */
	result = blockack_message_check(message,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BLOCKACK_RELEASE_OPCODE,
					INTEL_WIFI_BLOCKACK_RELEASE_SIZE);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Refuses a session number beyond the sessions the firmware keeps. */
	if (message->payload[BLOCKACK_RELEASE_SESSION_OFFSET] >= INTEL_WIFI_BLOCKACK_SESSIONS)
		return INTEL_WIFI_BLOCKACK_MALFORMED;

	/* Reads the session and the sequence before which frames may go. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.session = message->payload[BLOCKACK_RELEASE_SESSION_OFFSET];
	decoded.next_sequence = (uint16_t)(blockack_get_le16(message->payload + BLOCKACK_RELEASE_SEQUENCE_OFFSET) & BLOCKACK_RELEASE_SEQUENCE_MASK);

	/* Succeeded: the release. */
	*release = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes a release a block-ack request of the access point made.
 *
 * Reports TRUNCATED for a short payload and MALFORMED for a session number
 * of INTEL_WIFI_BLOCKACK_SESSIONS or more.
 */
int
drv_intel_wifi_blockack_request_release_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_release *release)
{
	struct intel_wifi_blockack_release decoded;
	uint32_t station_word;
	uint32_t sequence_word;
	uint32_t session;
	int result;

	/* Refuses a missing destination. */
	if (release == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Checks the message is a request release of eight bytes or more. */
	result = blockack_message_check(message,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BLOCKACK_REQUEST_RELEASE_OPCODE,
					INTEL_WIFI_BLOCKACK_REQUEST_RELEASE_SIZE);
	if (result != INTEL_WIFI_BLOCKACK_OK)
		return result;

	/* Reads the two words. */
	station_word = blockack_get_le32(message->payload);
	sequence_word = blockack_get_le32(message->payload + 4U);

	/* Refuses a session number beyond the sessions the firmware keeps. */
	session = (sequence_word & BLOCKACK_REQUEST_RELEASE_SESSION_MASK) >> BLOCKACK_REQUEST_RELEASE_SESSION_SHIFT;
	if (session >= INTEL_WIFI_BLOCKACK_SESSIONS)
		return INTEL_WIFI_BLOCKACK_MALFORMED;

	/* Takes the session, the sequence, and the station and TID the request named. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.session = (uint8_t)session;
	decoded.next_sequence = (uint16_t)(sequence_word & BLOCKACK_REQUEST_RELEASE_SEQUENCE_MASK);
	decoded.station = (uint8_t)((station_word & BLOCKACK_REQUEST_RELEASE_STATION_MASK) >> BLOCKACK_REQUEST_RELEASE_STATION_SHIFT);
	decoded.tid = (uint8_t)(station_word & BLOCKACK_REQUEST_RELEASE_TID_MASK);

	/* Succeeded: the release. */
	*release = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Decodes the reorder word of a received frame.
 *
 * Every word decodes; a session number of
 * INTEL_WIFI_BLOCKACK_NO_SESSION leaves in_session clear.
 */
int
drv_intel_wifi_blockack_reorder_decode(
	uint32_t word,
	struct intel_wifi_blockack_reorder *reorder)
{
	struct intel_wifi_blockack_reorder decoded;

	/* Refuses a missing destination. */
	if (reorder == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Splits the word into its fields. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.next_sequence = (uint16_t)(word & BLOCKACK_REORDER_NEXT_MASK);
	decoded.sequence = (uint16_t)((word & BLOCKACK_REORDER_SEQUENCE_MASK) >> BLOCKACK_REORDER_SEQUENCE_SHIFT);
	decoded.session = (uint8_t)((word & BLOCKACK_REORDER_SESSION_MASK) >> BLOCKACK_REORDER_SESSION_SHIFT);
	if (decoded.session != INTEL_WIFI_BLOCKACK_NO_SESSION)
		decoded.in_session = 1U;
	if ((word & BLOCKACK_REORDER_OLD) != 0U)
		decoded.old = 1U;

	/* Succeeded: the reorder fields. */
	*reorder = decoded;
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Tells whether a received 802.11 frame can belong to a receive block-ack
 * session, and of which TID: an individually addressed QoS data frame that
 * carries data (type 2, subtype bit 3 set and bit 2 clear), whose QoS
 * control follows the three-address header, or the four-address one when
 * both DS bits are set.  Reports UNSUPPORTED for any other frame and
 * TRUNCATED for one too short for its QoS control.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mld/
 * agg.c (iwl_mld_reorder: only QoS data that carries data, to this station
 * alone, is reordered).
 */
int
drv_intel_wifi_blockack_frame_tid(
	const uint8_t *frame,
	size_t length,
	uint8_t *tid)
{
	uint16_t frame_control;
	size_t qos_offset;

	/* Refuses missing arguments. */
	if (frame == NULL || tid == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a frame without its frame control and first address. */
	if (length < BLOCKACK_FRAME_ADDRESS_END)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Only QoS data that carries data, to this station alone. */
	frame_control = blockack_get_le16(frame);
	if ((frame_control & BLOCKACK_FRAME_TYPE_MASK) != BLOCKACK_FRAME_TYPE_DATA ||
	    (frame_control & BLOCKACK_FRAME_SUBTYPE_QOS) == 0U ||
	    (frame_control & BLOCKACK_FRAME_SUBTYPE_NO_DATA) != 0U ||
	    (frame[BLOCKACK_FRAME_RECEIVER_OFFSET] & BLOCKACK_ADDRESS_GROUP) != 0U)
		return INTEL_WIFI_BLOCKACK_UNSUPPORTED;

	/* Finds the QoS control after the header. */
	qos_offset = BLOCKACK_FRAME_QOS_OFFSET;
	if ((frame_control & BLOCKACK_FRAME_DS_MASK) == BLOCKACK_FRAME_DS_MASK)
		qos_offset = BLOCKACK_FRAME_QOS_OFFSET_FOUR;
	if (length < qos_offset + 2U)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Succeeded: the TID is the low four bits of the QoS control. */
	*tid = (uint8_t)(frame[qos_offset] & BLOCKACK_FRAME_QOS_TID_MASK);
	return INTEL_WIFI_BLOCKACK_OK;
}

/*
 * Builds a compressed block-ack request frame for one TID.
 *
 * Reports TRUNCATED when capacity is below
 * INTEL_WIFI_BLOCKACK_REQUEST_FRAME_SIZE and INVALID for a TID above 7 or a
 * sequence above 4095.
 */
int
drv_intel_wifi_blockack_request_frame_build(
	const uint8_t receiver[6],
	const uint8_t transmitter[6],
	uint8_t tid,
	uint16_t start_sequence,
	uint8_t *frame,
	size_t capacity,
	size_t *length)
{
	uint16_t request_control;

	/* Refuses missing arguments. */
	if (receiver == NULL || transmitter == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (frame == NULL || length == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a buffer too small, writing nothing. */
	if (capacity < INTEL_WIFI_BLOCKACK_REQUEST_FRAME_SIZE)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Refuses a TID or sequence the frame cannot hold. */
	if (tid > BLOCKACK_TID_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (start_sequence > BLOCKACK_SEQUENCE_MAX)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Writes the frame control and the duration, which the hardware fills. */
	kern_memset(frame, 0, INTEL_WIFI_BLOCKACK_REQUEST_FRAME_SIZE);
	blockack_put_le16(frame, BLOCKACK_FRAME_CONTROL);

	/* Writes the receiver and the transmitter. */
	kern_memcpy(frame + BLOCKACK_FRAME_RECEIVER_OFFSET, receiver, BLOCKACK_ADDRESS_SIZE);
	kern_memcpy(frame + BLOCKACK_FRAME_TRANSMITTER_OFFSET, transmitter, BLOCKACK_ADDRESS_SIZE);

	/* Writes the request control: the compressed form and the TID. */
	request_control = (uint16_t)(BLOCKACK_FRAME_COMPRESSED | ((unsigned)tid << BLOCKACK_FRAME_TID_SHIFT));
	blockack_put_le16(frame + BLOCKACK_FRAME_CONTROL_OFFSET, request_control);

	/* Writes the starting sequence control: the sequence above the fragment bits. */
	blockack_put_le16(frame + BLOCKACK_FRAME_SEQUENCE_OFFSET,
			  (uint16_t)((unsigned)start_sequence << BLOCKACK_FRAME_SEQUENCE_SHIFT));

	/* Succeeded: the frame is 20 bytes long. */
	*length = INTEL_WIFI_BLOCKACK_REQUEST_FRAME_SIZE;
	return INTEL_WIFI_BLOCKACK_OK;
}

/* Checks a message's group, opcode and payload length before a field is read. */
static int
blockack_message_check(
	const struct intel_wifi_protocol_message *message,
	uint8_t group,
	uint8_t opcode,
	size_t minimum)
{
	/* Refuses a missing message. */
	if (message == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a message of another family or opcode. */
	if (message->group != group)
		return INTEL_WIFI_BLOCKACK_INVALID;
	if (message->opcode != opcode)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a message without a payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_BLOCKACK_INVALID;

	/* Refuses a payload shorter than the fields to be read. */
	if (message->payload_length < minimum)
		return INTEL_WIFI_BLOCKACK_TRUNCATED;

	/* Succeeded: the payload holds the fixed part. */
	return INTEL_WIFI_BLOCKACK_OK;
}

/* Encodes the part both receive session commands share. */
static void
blockack_session_encode_head(
	uint8_t *payload,
	uint32_t action,
	uint8_t station,
	uint8_t tid)
{
	/* Clears the command so reserved bytes and unused fields are zero. */
	kern_memset(payload, 0, INTEL_WIFI_BLOCKACK_SESSION_SIZE);

	/* Writes the action, the mask with the station's bit, and the TID. */
	blockack_put_le32(payload + BLOCKACK_SESSION_ACTION_OFFSET, action);
	blockack_put_le32(payload + BLOCKACK_SESSION_STATIONS_OFFSET, (uint32_t)1U << station);
	payload[BLOCKACK_SESSION_TID_OFFSET] = tid;
}

/* Reads a 16-bit little endian value. */
static uint16_t
blockack_get_le16(
	const uint8_t *bytes)
{
	uint16_t value;

	value = (uint16_t)bytes[0];
	value = (uint16_t)(value | ((uint16_t)bytes[1] << 8));

	/* Reports the assembled value. */
	return value;
}

/* Reads a 32-bit little endian value. */
static uint32_t
blockack_get_le32(
	const uint8_t *bytes)
{
	uint32_t value;

	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the assembled value. */
	return value;
}

/* Stores a 16-bit little endian value. */
static void
blockack_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
}

/* Stores a 32-bit little endian value. */
static void
blockack_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
	bytes[2] = (uint8_t)((value >> 16) & 0xffU);
	bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}
