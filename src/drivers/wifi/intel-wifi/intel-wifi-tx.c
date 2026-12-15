/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi transmit commands: the API 89 image's and the older (8000 and
 * 9000) images', with their responses.  The newer command sends every frame
 * at the band's lowest basic rate.  The older command sends the frames of the
 * key handshake, management frames and BlockAckReq frames at that rate too,
 * and a data frame from the station's rate table when the request says the
 * table is set up.
 */

#include "intel-wifi-tx.h"
#include "intel-wifi-rate.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The fields of the transmit command (version 10) that precede the frame.
 *
 * The 28-byte fixed part holds the frame length at byte 0 (without the CCMP
 * header, which the firmware inserts itself), the flags at 2, the
 * offload-assist word at 4 and the rate at 16; the MAC header follows from
 * byte 28, padded to four bytes.
 * - Flags: COMMAND_RATE (bit 0) makes the firmware use the rate in the
 *   command; ENCRYPT_DISABLE (bit 1) sends the frame unencrypted;
 *   HIGH_PRIORITY (bit 2) queues it ahead of normal traffic.  The driver
 *   sets bits 0 and 2 on every frame the firmware's rate control does not
 *   choose the rate of: management and EAPOL frames always, and data frames
 *   until rate control is configured for the connection, because the API 89
 *   firmware has no rate state before that.  It sets bit 1 on every frame it
 *   does not encrypt.
 * - Offload assist: bits 12:8 give the MAC header length in 16-bit words,
 *   and PADDING (bit 13) says two bytes of padding follow the header.
 * - Rate: 0 is 1 Mbit/s CCK and 0x0100 marks the legacy OFDM rate table,
 *   whose code 0 is 6 Mbit/s; ANTENNA_A (bit 14) transmits on the first
 *   antenna.  The driver sends at 1 Mbit/s on 2.4 GHz and at 6 Mbit/s on
 *   5 GHz, where CCK is not allowed.  A frame whose rate the firmware
 *   chooses carries neither flag and a zero rate word.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/tx.h (struct iwl_tx_cmd_gen3, enum
 * iwl_tx_cmd_flags and the offload-assist bits) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (the rate word).
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/tx.c (iwl_mvm_set_tx_params: with the
 * newer command a frame that is not management or EAPOL goes at the
 * firmware's rate).
 */
#define IWIFI_TX_FLAG_COMMAND_RATE 0x0001U
#define IWIFI_TX_FLAG_ENCRYPT_DISABLE 0x0002U
#define IWIFI_TX_FLAG_HIGH_PRIORITY 0x0004U

/* The offload-assist word: the MAC header length in words and the padding. */
#define IWIFI_TX_OFFLOAD_MAC_HEADER_SHIFT 8U
#define IWIFI_TX_OFFLOAD_MAC_HEADER_MASK 0x1fU
#define IWIFI_TX_OFFLOAD_PADDING 0x2000U

/* The rate word: the two basic rates and the first antenna. */
#define IWIFI_TX_RATE_1M_CCK 0U
#define IWIFI_TX_RATE_6M_OFDM 0x0100U
#define IWIFI_TX_RATE_ANTENNA_A 0x4000U
/*
 * The 802.11 frame control field and the CCMP header.
 *
 * The driver uses them to find the header length of a frame to send and to
 * check that a frame it is asked to encrypt carries a well-formed CCMP header.
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.4.1 (frame control) and 12.5.3.2
 * (the 8-byte CCMP header with the Ext IV bit, bit 5 of its fourth byte).
 */
#define IWIFI_TX_FRAME_TYPE_MASK 0x000cU
#define IWIFI_TX_FRAME_TYPE_MANAGEMENT 0x0000U
#define IWIFI_TX_FRAME_TYPE_CONTROL 0x0004U
#define IWIFI_TX_FRAME_TYPE_DATA 0x0008U
#define IWIFI_TX_FRAME_SUBTYPE_MASK 0x00f0U
#define IWIFI_TX_FRAME_SUBTYPE_QOS 0x0080U
#define IWIFI_TX_FRAME_SUBTYPE_NO_DATA 0x0040U
#define IWIFI_TX_TO_DS 0x0100U
#define IWIFI_TX_FROM_DS 0x0200U
#define IWIFI_TX_PROTECTED 0x4000U
#define IWIFI_TX_ORDER 0x8000U

/*
 * The BlockAckReq control frame: its frame control word (type control,
 * subtype 8, no flags), its MAC header (frame control, duration, receiver
 * address and transmitter address), its BAR control field (the TID in bits
 * 15:12) and its starting sequence control field.  A frame must hold the
 * header and the two fields.
 *
 * Values referenced: IEEE Std 802.11-2020 9.3.1.8 (BlockAckReq frame format;
 * section number unverified) and 9.2.4.1.3 (the control subtypes).
 */
#define IWIFI_TX_BLOCK_ACK_REQUEST_FRAME_CONTROL 0x0084U
#define IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE 16U
#define IWIFI_TX_BLOCK_ACK_REQUEST_LENGTH_MIN 20U
#define IWIFI_TX_BLOCK_ACK_REQUEST_TID_SHIFT 12U

/*
 * The Sequence Control field of a MAC header: at byte 22 of a QoS data
 * header, holding a 12-bit sequence number above a 4-bit fragment number.
 * A header with the Sequence Control field is at least 24 bytes.
 */
#define IWIFI_TX_SEQUENCE_CONTROL_OFFSET 22U
#define IWIFI_TX_SEQUENCE_HEADER_MIN 24U
#define IWIFI_TX_SEQUENCE_SHIFT 4U
#define IWIFI_TX_SEQUENCE_MAX 4095U

/* The CCMP header length and its Ext IV bit. */
#define IWIFI_TX_CCMP_HEADER_SIZE 8U
#define IWIFI_TX_CCMP_EXTENDED_IV 0x20U
/*
 * The transmit completion notification (versions 7 to 9 share one layout,
 * 48 bytes for one frame).
 *
 * Byte 0 is the number of frames reported and must be 1; bytes 2 and 3 are the
 * RTS and frame retry counts; bytes 4 to 7 the rate the frame was sent at;
 * byte 28 is the sequence control and byte 30 the byte count; byte 36 the
 * queue; byte 40 the status word, whose low byte is
 * the outcome; byte 44 the scheduler sequence number, which must be below
 * 65536.  Outcome 1 means the frame was delivered and acknowledged, 2 that it
 * was sent without waiting for an acknowledgment (as for a group-addressed
 * frame); the driver counts both as sent, and every other outcome as a
 * failure.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/tx.h (struct iwl_tx_resp and enum
 * iwl_tx_status); Linux v7.3 of the same file (struct iwl_tx_resp, versions
 * 6 to 9).
 */
#define IWIFI_TX_RESPONSE_SIZE 48U
#define IWIFI_TX_RESPONSE_RATE_OFFSET 4U
#define IWIFI_TX_RESPONSE_STATUS_OFFSET 40U
#define IWIFI_TX_RESPONSE_SSN_OFFSET 44U
#define IWIFI_TX_OUTCOME_MASK 0x000000ffU
#define IWIFI_TX_OUTCOME_DELIVERED 1U
#define IWIFI_TX_OUTCOME_SENT_WITHOUT_ACK 2U

/*
 * The first-generation transmit command (56 bytes after the 4-byte command
 * header) and its response.
 *
 * Command bytes: length (0, 16 bits, the whole frame with the CCMP header and
 * without the MIC), offload assist (2, 16 bits), flags (4, 32 bits), the
 * scratch field the device writes (8, 4 bytes), the rate (12, 32 bits), the
 * station (16), the security control (17), the key (20, 16 bytes), the
 * lifetime (40, 32 bits), the scratch field's device address (44, its low 32
 * bits; 48, its bits 35:32), the RTS and data retry limits (49, 50), the TID
 * (51) and the power-management frame timeout (52, 16 bits).  The MAC header
 * follows at 56.  The index of the first rate-table step is byte 18.
 * - Flags: ACK (bit 3) for a frame to one station; STA_RATE (bit 4) sends the
 *   frame from the station's rate table, starting at the step in byte 18,
 *   instead of at the rate word; BAR (bit 6) marks a BlockAckReq, which also
 *   sets ACK; SEQ_CTL (bit 13) lets the firmware number a frame without QoS
 *   control; MH_PAD (bit 20) marks the 2 bytes that align the MAC header.
 * - Offload assist: the MAC header length with the CCMP header in 16-bit
 *   words at bit 8, and bit 13 when the MAC header is padded.
 * - Rate (the first rate layout): the PLCP code in bits 7:0, CCK at bit 9,
 *   antenna A at bit 14; 1 Mbit/s CCK is code 10, 6 Mbit/s OFDM code 13.
 * - Security control 2 is CCMP with the key in the command.
 * - Lifetime 0xffffffff never expires; 60 RTS and 15 data retries, 3 for a
 *   probe response, 60 for a BlockAckReq; TID 8 for a management frame, 0 for
 *   data without QoS control, the TID of the BAR control field for a
 *   BlockAckReq; timeout 3 for an association request, 0 for an action frame,
 *   data or a BlockAckReq, 2 for any other management frame and for the key
 *   handshake.
 *
 * Response bytes: frame count (0, must be 1), RTS and frame failures (2, 3),
 * the rate word the frame was first sent at (4, 32 bits), sequence control
 * (28), byte count (30), the rate table byte (32: the table's colour in bits
 * 6:4, bit 7 set when the frame was not sent from the table), the frame
 * status (36, its low byte is the outcome: 1 delivered, 2 sent without an
 * acknowledgment), then the scheduler sequence number (40, its low 12 bits).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/tx.h
 * (struct iwl_tx_cmd_v6_params, enum iwl_tx_flags with TX_CMD_FLG_ACK,
 * TX_CMD_FLG_STA_RATE and TX_CMD_FLG_BAR, initial_rate_index,
 * IWL_BAR_DFAULT_RETRY_LIMIT, enum iwl_tx_pm_timeouts, enum
 * iwl_tx_cmd_sec_ctrl, the offload-assist bits, the retry limits,
 * IWL_TID_NON_QOS, IWL_MAX_TID_COUNT, struct iwl_tx_resp_v3 with
 * initial_rate and tlc_info, TX_RES_RATE_TABLE_COLOR_POS,
 * TX_RES_RATE_TABLE_COLOR_MSK, TX_RES_INV_RATE_INDEX_MSK, enum
 * iwl_tx_status) and drivers/net/wireless/intel/iwlwifi/fw/api/rs.h (the
 * PLCP codes, RATE_MCS_CCK_MSK_V1, RATE_MCS_ANT_POS).
 */
#define IWIFI_TX_LEGACY_LENGTH_OFFSET 0U
#define IWIFI_TX_LEGACY_OFFLOAD_OFFSET 2U
#define IWIFI_TX_LEGACY_FLAGS_OFFSET 4U
#define IWIFI_TX_LEGACY_SCRATCH_OFFSET 8U
#define IWIFI_TX_LEGACY_RATE_OFFSET 12U
#define IWIFI_TX_LEGACY_STATION_OFFSET 16U
#define IWIFI_TX_LEGACY_INITIAL_RATE_INDEX_OFFSET 18U
#define IWIFI_TX_LEGACY_SECURITY_OFFSET 17U
#define IWIFI_TX_LEGACY_KEY_OFFSET 20U
#define IWIFI_TX_LEGACY_LIFETIME_OFFSET 40U
#define IWIFI_TX_LEGACY_SCRATCH_LOW_OFFSET 44U
#define IWIFI_TX_LEGACY_SCRATCH_HIGH_OFFSET 48U
#define IWIFI_TX_LEGACY_RTS_RETRY_OFFSET 49U
#define IWIFI_TX_LEGACY_DATA_RETRY_OFFSET 50U
#define IWIFI_TX_LEGACY_TID_OFFSET 51U
#define IWIFI_TX_LEGACY_PM_TIMEOUT_OFFSET 52U

#define IWIFI_TX_LEGACY_FLAG_ACK 0x00000008U
#define IWIFI_TX_LEGACY_FLAG_STATION_RATE 0x00000010U
#define IWIFI_TX_LEGACY_FLAG_BLOCK_ACK_REQUEST 0x00000040U
#define IWIFI_TX_LEGACY_FLAG_SEQUENCE 0x00002000U
#define IWIFI_TX_LEGACY_FLAG_HEADER_PAD 0x00100000U
#define IWIFI_TX_LEGACY_OFFLOAD_PADDING 0x2000U
#define IWIFI_TX_LEGACY_RATE_1M_CCK 0x420aU
#define IWIFI_TX_LEGACY_RATE_6M_OFDM 0x400dU
#define IWIFI_TX_LEGACY_SECURITY_CCMP 0x02U
#define IWIFI_TX_LEGACY_LIFETIME_INFINITE 0xffffffffU
#define IWIFI_TX_LEGACY_RTS_RETRIES 60U
#define IWIFI_TX_LEGACY_DATA_RETRIES 15U
#define IWIFI_TX_LEGACY_BLOCK_ACK_REQUEST_RETRIES 60U
#define IWIFI_TX_LEGACY_PROBE_RESPONSE_RETRIES 3U
#define IWIFI_TX_LEGACY_TID_MANAGEMENT 8U
#define IWIFI_TX_LEGACY_TID_NON_QOS 0U
#define IWIFI_TX_LEGACY_PM_NONE 0U
#define IWIFI_TX_LEGACY_PM_MANAGEMENT 2U
#define IWIFI_TX_LEGACY_PM_ASSOCIATION 3U
#define IWIFI_TX_LEGACY_STATION_MAX 15U

#define IWIFI_TX_LEGACY_RESPONSE_INITIAL_RATE_OFFSET 4U
#define IWIFI_TX_LEGACY_RESPONSE_TABLE_BYTE_OFFSET 32U
#define IWIFI_TX_LEGACY_RESPONSE_COLOR_SHIFT 4U
#define IWIFI_TX_LEGACY_RESPONSE_COLOR_MASK 0x07U
#define IWIFI_TX_LEGACY_RESPONSE_RATE_INDEX_INVALID 0x80U
#define IWIFI_TX_LEGACY_RESPONSE_STATUS_OFFSET 36U
#define IWIFI_TX_LEGACY_RESPONSE_SSN_OFFSET 40U
#define IWIFI_TX_LEGACY_SSN_MASK 0x0fffU

/*
 * The management subtypes whose transmit fields differ, and the QoS TID.
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.4.1.3 (the subtypes of the
 * association and reassociation requests, the probe response and the action
 * frame) and 9.2.4.5.2 (the TID in bits 3:0 of the QoS control field).
 */
#define IWIFI_TX_SUBTYPE_ASSOCIATION_REQUEST 0x0000U
#define IWIFI_TX_SUBTYPE_REASSOCIATION_REQUEST 0x0020U
#define IWIFI_TX_SUBTYPE_PROBE_RESPONSE 0x0050U
#define IWIFI_TX_SUBTYPE_ACTION 0x00d0U
#define IWIFI_TX_QOS_TID_MASK 0x0fU

static int iwifi_tx_header_length(const uint8_t *frame, size_t length, size_t *header_length);
static uint16_t iwifi_tx_get_le16(const uint8_t *bytes);
static int iwifi_tx_request_validate(const struct intel_wifi_tx_request *request, size_t header_length);
static int iwifi_tx_ccmp_validate(const struct intel_wifi_tx_request *request, size_t header_length);
static void iwifi_tx_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_tx_put_le32(uint8_t *bytes, uint32_t value);
static uint32_t iwifi_tx_get_le32(const uint8_t *bytes);
static uint8_t iwifi_tx_legacy_tid(const struct intel_wifi_tx_request *request, size_t header_length, uint16_t frame_control);
static uint16_t iwifi_tx_legacy_pm_timeout(const struct intel_wifi_tx_request *request, uint16_t frame_control);
static int iwifi_tx_legacy_is_qos_data(const uint8_t *frame);
static int iwifi_tx_legacy_prepare_block_ack_request(const struct intel_wifi_tx_request *request, uint8_t station, struct intel_wifi_tx_legacy_prepared *prepared);

/*
 * Checks that the selected firmware layouts of the transmit command and its
 * completion are the ones used here.
 */
int
drv_intel_wifi_tx_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Refuses another transmit command layout. */
	if (api->tx_layout != INTEL_WIFI_TX_COMMAND_VERSION &&
	    api->tx_layout != INTEL_WIFI_TX_COMMAND_V12_VERSION) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/* Refuses another completion layout. */
	if (api->tx_response_layout != INTEL_WIFI_TX_NOTIFICATION_VERSION &&
	    api->tx_response_layout != INTEL_WIFI_TX_NOTIFICATION_V8_VERSION &&
	    api->tx_response_layout != INTEL_WIFI_TX_NOTIFICATION_V9_VERSION) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/* Succeeded: the image speaks the transmit command encoded here. */
	return INTEL_WIFI_TX_OK;
}

/*
 * Builds the transmit command that carries one frame.
 *
 * The command holds the fixed part and the MAC header; the rest of the frame
 * is sent from its own buffer, which payload_offset and payload_length name.
 */
int
drv_intel_wifi_tx_prepare(
	const struct intel_wifi_tx_request *request,
	struct intel_wifi_tx_prepared *prepared)
{
	struct intel_wifi_tx_prepared encoded;
	size_t header_length;
	size_t firmware_length;
	size_t padding;
	uint16_t flags;
	uint32_t offload;
	uint32_t rate;
	int result;

	/* Refuses missing arguments. */
	if (request == NULL || prepared == NULL || request->frame == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Finds the MAC header length of the frame. */
	result = iwifi_tx_header_length(request->frame, request->length,
					&header_length);
	if (result != INTEL_WIFI_TX_OK)
		return result;

	/* Refuses a request that is inconsistent with its frame. */
	result = iwifi_tx_request_validate(request, header_length);
	if (result != INTEL_WIFI_TX_OK)
		return result;

	/*
	 * The firmware inserts the CCMP header itself, so its length is left
	 * out.
	 */
	firmware_length = request->length;
	if (request->encrypted)
		firmware_length -= IWIFI_TX_CCMP_HEADER_SIZE;

	/* Refuses a length the 16-bit field cannot hold. */
	if (firmware_length > UINT16_MAX)
		return INTEL_WIFI_TX_OVERSIZED;

	/*
	 * Sends at 6 Mbit/s OFDM on 5 GHz, where CCK is not allowed, and at 1
	 * Mbit/s CCK otherwise.
	 */
	kern_memset(&encoded, 0, sizeof(encoded));
	flags = 0U;
	if (request->band_5ghz) {
		rate = IWIFI_TX_RATE_ANTENNA_A | IWIFI_TX_RATE_6M_OFDM;
	} else {
		rate = IWIFI_TX_RATE_ANTENNA_A | IWIFI_TX_RATE_1M_CCK;
	}

	/*
	 * Asks the firmware not to encrypt a frame that is sent in the clear.
	 */
	if (!request->encrypted)
		flags |= IWIFI_TX_FLAG_ENCRYPT_DISABLE;

	/*
	 * API 89 has no usable data-rate state until rate control is configured.
	 * A data frame of a connection whose rate control is configured goes at
	 * the firmware's rate; every other frame carries the conservative basic
	 * rate chosen above and is queued ahead of normal traffic.
	 */
	if (request->firmware_rate &&
	    request->frame_class == INTEL_WIFI_TX_FRAME_DATA) {
		rate = 0U;
	} else {
		flags |= IWIFI_TX_FLAG_COMMAND_RATE |
			 IWIFI_TX_FLAG_HIGH_PRIORITY;
	}

	/* Pads the MAC header to a multiple of four bytes. */
	padding = header_length & 3U;
	if (padding != 0U)
		padding = 4U - padding;

	/* Writes the header length in words, and marks the padding if any. */
	offload = (uint32_t)((header_length / 2U) &
			     IWIFI_TX_OFFLOAD_MAC_HEADER_MASK)
		  << IWIFI_TX_OFFLOAD_MAC_HEADER_SHIFT;
	if (padding != 0U)
		offload |= IWIFI_TX_OFFLOAD_PADDING;

	/* Refuses a header that does not fit the command buffer. */
	if (INTEL_WIFI_TX_COMMAND_FIXED_SIZE + header_length + padding >
	    sizeof(encoded.command)) {
		return INTEL_WIFI_TX_BUFFER_TOO_SMALL;
	}

	/* Builds the command that precedes the frame on the wire. */
	iwifi_tx_put_le16(encoded.command, (uint16_t)firmware_length);
	iwifi_tx_put_le16(encoded.command + 2U, flags);
	iwifi_tx_put_le32(encoded.command + 4U, offload);
	iwifi_tx_put_le32(encoded.command + 16U, rate);
	kern_memcpy(encoded.command + INTEL_WIFI_TX_COMMAND_FIXED_SIZE,
	       request->frame, header_length);
	encoded.command_length =
		INTEL_WIFI_TX_COMMAND_FIXED_SIZE + header_length + padding;

	/*
	 * The payload starts after the MAC header, and after the CCMP header
	 * too.
	 */
	encoded.payload_offset = header_length;
	if (request->encrypted)
		encoded.payload_offset += IWIFI_TX_CCMP_HEADER_SIZE;

	/* Records what the completion and the key checks need. */
	encoded.payload_length = request->length - encoded.payload_offset;
	encoded.connection_generation = request->connection_generation;
	encoded.cookie = request->cookie;
	encoded.key_generation = request->key_generation;
	encoded.packet_number = request->packet_number;
	encoded.frame_length = (uint16_t)firmware_length;
	encoded.encrypted = request->encrypted;
	encoded.key_index = request->key_index;

	/* Succeeded: publishes the prepared command. */
	*prepared = encoded;
	return INTEL_WIFI_TX_OK;
}

/*
 * Decodes the completion of one frame sent on a data queue.
 */
int
drv_intel_wifi_tx_completion_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t hardware_generation,
	uint16_t expected_queue,
	uint8_t expected_index,
	struct intel_wifi_tx_completion *completion)
{
	struct intel_wifi_tx_completion decoded;
	uint32_t scheduler_sequence;
	uint32_t status;
	uint16_t response_queue;

	/* Refuses missing arguments, unset epochs and a queue out of range. */
	if (message == NULL ||
	    completion == NULL ||
	    hardware_generation == 0U ||
	    message->generation == 0U ||
	    expected_queue < INTEL_WIFI_TX_QUEUE_MIN ||
	    expected_queue > INTEL_WIFI_TX_QUEUE_MAX) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != hardware_generation)
		return INTEL_WIFI_TX_STALE;

	/* Refuses a message other than the transmit completion. */
	if (message->group != INTEL_WIFI_TX_FAMILY ||
	    message->opcode != INTEL_WIFI_TX_OPCODE ||
	    (message->version != INTEL_WIFI_TX_NOTIFICATION_VERSION &&
	     message->version != INTEL_WIFI_TX_NOTIFICATION_V8_VERSION &&
	     message->version != INTEL_WIFI_TX_NOTIFICATION_V9_VERSION)) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/* Reports a completion the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_TX_FAILED;

	/* Refuses a completion of another ring slot. */
	if (message->queue != (uint8_t)(expected_queue & 0x1fU) ||
	    message->index != expected_index) {
		return INTEL_WIFI_TX_STALE;
	}

	/* Refuses a missing payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Refuses a payload shorter than one completion. */
	if (message->payload_length < IWIFI_TX_RESPONSE_SIZE)
		return INTEL_WIFI_TX_TRUNCATED;

	/* Refuses a payload longer than one completion. */
	if (message->payload_length > IWIFI_TX_RESPONSE_SIZE)
		return INTEL_WIFI_TX_OVERSIZED;

	/* Refuses a completion that reports more than one frame. */
	if (message->payload[0U] != 1U)
		return INTEL_WIFI_TX_UNSUPPORTED;

	/* Refuses a completion of another queue. */
	response_queue = iwifi_tx_get_le16(message->payload + 36U);
	if (response_queue != expected_queue)
		return INTEL_WIFI_TX_STALE;

	/* Refuses a scheduler sequence number out of range. */
	scheduler_sequence = iwifi_tx_get_le32(message->payload +
					       IWIFI_TX_RESPONSE_SSN_OFFSET);
	if (scheduler_sequence >= INTEL_WIFI_TX_SCHEDULER_SEQUENCE_LIMIT)
		return INTEL_WIFI_TX_FAILED;

	/* Takes the outcome of the frame. */
	status = iwifi_tx_get_le32(message->payload +
				   IWIFI_TX_RESPONSE_STATUS_OFFSET) &
		 IWIFI_TX_OUTCOME_MASK;

	/* Renders the notification as one completion record. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.hardware_generation = hardware_generation;
	decoded.scheduler_sequence = scheduler_sequence;
	decoded.queue = response_queue;
	decoded.sequence_control = iwifi_tx_get_le16(message->payload + 28U);
	decoded.byte_count = iwifi_tx_get_le16(message->payload + 30U);
	decoded.index = expected_index;
	decoded.rts_retries = message->payload[2U];

	/*
	 * Takes the rate the frame was sent at, converted to format 2 from
	 * version 9 on, where it is in format 3.
	 */
	decoded.initial_rate = iwifi_tx_get_le32(message->payload +
						 IWIFI_TX_RESPONSE_RATE_OFFSET);
	if (message->version == INTEL_WIFI_TX_NOTIFICATION_V9_VERSION) {
		decoded.initial_rate = drv_intel_wifi_rate_to_v2(
			decoded.initial_rate, INTEL_WIFI_RATE_WORD_FORMAT_V3);
	}
	decoded.frame_retries = message->payload[3U];

	/*
	 * Counts a delivered frame and one sent without acknowledgment as sent.
	 */
	decoded.acknowledged = 0;
	if (status == IWIFI_TX_OUTCOME_DELIVERED)
		decoded.acknowledged = 1;
	else if (status == IWIFI_TX_OUTCOME_SENT_WITHOUT_ACK)
		decoded.acknowledged = 1;

	/* Succeeded: publishes the completion. */
	*completion = decoded;
	return INTEL_WIFI_TX_OK;
}

/*
 * Checks that the selected firmware layouts are the first-generation transmit
 * command and response.
 */
int
drv_intel_wifi_tx_legacy_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Refuses another transmit command or response layout. */
	if (api->tx_layout != INTEL_WIFI_TX_LEGACY_COMMAND_VERSION ||
	    api->tx_response_layout != INTEL_WIFI_TX_LEGACY_RESPONSE_VERSION) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/* Succeeded. */
	return INTEL_WIFI_TX_OK;
}

/*
 * Builds the first-generation transmit command that carries one frame to a
 * station.
 *
 * The CCMP header of an encrypted frame stays in the frame: the common layer
 * wrote it with the packet number, and the firmware adds only the MIC.  A
 * data frame whose request asks for the station's rate table goes from the
 * table; on a QoS link every frame but QoS data carrying data goes on the
 * management queue; a BlockAckReq control frame is built by its own routine
 * and any other control frame is refused.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_set_tx_cmd, iwl_mvm_set_tx_cmd_rate (a data frame of a station
 * takes TX_CMD_FLG_STA_RATE with rate index 0), iwl_mvm_set_tx_cmd_crypto,
 * iwl_mvm_tx_csum: the fields each frame sets) and
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c (iwl_trans_pcie_tx:
 * the MAC header aligned to four bytes with MH_PAD).
 */
int
drv_intel_wifi_tx_legacy_prepare(
	const struct intel_wifi_tx_request *request,
	uint8_t station,
	struct intel_wifi_tx_legacy_prepared *prepared)
{
	struct intel_wifi_tx_legacy_prepared encoded;
	uint8_t *command;
	size_t header_length;
	size_t padding;
	size_t covered;
	uint16_t frame_control;
	uint16_t subtype;
	uint32_t flags;
	uint32_t offload;
	uint8_t retries;
	int use_station_rate;
	int result;

	/* Refuses missing arguments and a station beyond the 4-bit entry. */
	if (request == NULL || prepared == NULL || request->frame == NULL ||
	    station > IWIFI_TX_LEGACY_STATION_MAX) {
		return INTEL_WIFI_TX_INVALID;
	}

	/*
	 * Hands a control frame to the BlockAckReq builder.  The shared header
	 * rules do not describe control frames, so a BlockAckReq has its own
	 * rules and every other control frame is refused here.
	 */
	if (request->length >= 2U) {
		frame_control = iwifi_tx_get_le16(request->frame);
		if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) ==
		    IWIFI_TX_FRAME_TYPE_CONTROL) {
			if (frame_control == IWIFI_TX_BLOCK_ACK_REQUEST_FRAME_CONTROL) {
				return iwifi_tx_legacy_prepare_block_ack_request(
					request, station, prepared);
			}
			return INTEL_WIFI_TX_INVALID;
		}
	}

	/* Finds the MAC header length of the frame. */
	result = iwifi_tx_header_length(request->frame, request->length,
					&header_length);
	if (result != INTEL_WIFI_TX_OK)
		return result;

	/* Refuses a request that is inconsistent with its frame. */
	result = iwifi_tx_request_validate(request, header_length);
	if (result != INTEL_WIFI_TX_OK)
		return result;

	/* Refuses an encrypted frame without the key the command carries. */
	if (request->encrypted && request->key == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Pads the MAC header to a multiple of four bytes. */
	padding = header_length & 3U;
	if (padding != 0U)
		padding = 4U - padding;

	/* Flags: acknowledged unless group-addressed, numbered unless QoS. */
	frame_control = iwifi_tx_get_le16(request->frame);
	subtype = frame_control & IWIFI_TX_FRAME_SUBTYPE_MASK;
	flags = 0U;
	if ((request->frame[4U] & 0x01U) == 0U)
		flags |= IWIFI_TX_LEGACY_FLAG_ACK;
	if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) !=
		    IWIFI_TX_FRAME_TYPE_DATA ||
	    (subtype & IWIFI_TX_FRAME_SUBTYPE_QOS) == 0U) {
		flags |= IWIFI_TX_LEGACY_FLAG_SEQUENCE;
	}
	if (padding != 0U)
		flags |= IWIFI_TX_LEGACY_FLAG_HEADER_PAD;

	/* Offload assist: the MAC and CCMP headers in words, and the pad. */
	covered = header_length;
	if (request->encrypted)
		covered += IWIFI_TX_CCMP_HEADER_SIZE;
	offload = (uint32_t)((covered / 2U) & IWIFI_TX_OFFLOAD_MAC_HEADER_MASK)
		  << IWIFI_TX_OFFLOAD_MAC_HEADER_SHIFT;
	if (padding != 0U)
		offload |= IWIFI_TX_LEGACY_OFFLOAD_PADDING;

	/* A probe response gets fewer retries than any other frame. */
	retries = IWIFI_TX_LEGACY_DATA_RETRIES;
	if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) ==
		    IWIFI_TX_FRAME_TYPE_MANAGEMENT &&
	    subtype == IWIFI_TX_SUBTYPE_PROBE_RESPONSE) {
		retries = IWIFI_TX_LEGACY_PROBE_RESPONSE_RETRIES;
	}

	/*
	 * Sends a data frame from the station's rate table when the request
	 * asks for it.  Only a data request qualifies: a frame of the key
	 * handshake or a management frame keeps the fixed rate.
	 */
	use_station_rate = 0;
	if (request->frame_class == INTEL_WIFI_TX_FRAME_DATA &&
	    request->firmware_rate == 1U) {
		use_station_rate = 1;
		flags |= IWIFI_TX_LEGACY_FLAG_STATION_RATE;
	}

	/* Writes the command header; the slot gives the sequence later. */
	kern_memset(&encoded, 0, sizeof(encoded));
	encoded.command[0U] = INTEL_WIFI_TX_LEGACY_OPCODE;
	encoded.command[1U] = INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC;

	/* Writes the transmit command. */
	command = encoded.command + INTEL_WIFI_TX_LEGACY_HEADER_SIZE;
	iwifi_tx_put_le16(command + IWIFI_TX_LEGACY_LENGTH_OFFSET,
			  (uint16_t)request->length);
	iwifi_tx_put_le16(command + IWIFI_TX_LEGACY_OFFLOAD_OFFSET,
			  (uint16_t)offload);
	iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_FLAGS_OFFSET, flags);
	if (use_station_rate) {
		/* The table gives the rate: the rate word is unused, step 0. */
		iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_RATE_OFFSET, 0U);
		command[IWIFI_TX_LEGACY_INITIAL_RATE_INDEX_OFFSET] = 0U;
	} else if (request->band_5ghz) {
		iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_RATE_OFFSET,
				  IWIFI_TX_LEGACY_RATE_6M_OFDM);
	} else {
		iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_RATE_OFFSET,
				  IWIFI_TX_LEGACY_RATE_1M_CCK);
	}
	command[IWIFI_TX_LEGACY_STATION_OFFSET] = station;
	if (request->encrypted) {
		command[IWIFI_TX_LEGACY_SECURITY_OFFSET] =
			IWIFI_TX_LEGACY_SECURITY_CCMP;
		kern_memcpy(command + IWIFI_TX_LEGACY_KEY_OFFSET, request->key,
			    INTEL_WIFI_TX_LEGACY_KEY_BYTES);
	}
	iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_LIFETIME_OFFSET,
			  IWIFI_TX_LEGACY_LIFETIME_INFINITE);
	command[IWIFI_TX_LEGACY_RTS_RETRY_OFFSET] = IWIFI_TX_LEGACY_RTS_RETRIES;
	command[IWIFI_TX_LEGACY_DATA_RETRY_OFFSET] = retries;
	command[IWIFI_TX_LEGACY_TID_OFFSET] =
		iwifi_tx_legacy_tid(request, header_length, frame_control);
	iwifi_tx_put_le16(command + IWIFI_TX_LEGACY_PM_TIMEOUT_OFFSET,
			  iwifi_tx_legacy_pm_timeout(request, frame_control));

	/* Copies the MAC header after the command; the pad stays zero. */
	kern_memcpy(command + INTEL_WIFI_TX_LEGACY_COMMAND_SIZE, request->frame,
		    header_length);
	encoded.command_length = INTEL_WIFI_TX_LEGACY_HEADER_SIZE +
				 INTEL_WIFI_TX_LEGACY_COMMAND_SIZE +
				 header_length + padding;

	/* The rest of the frame, the CCMP header included, follows. */
	encoded.payload_offset = header_length;
	encoded.payload_length = request->length - header_length;
	encoded.frame_length = (uint16_t)request->length;
	encoded.ccmp = request->encrypted;
	if (request->frame_class == INTEL_WIFI_TX_FRAME_MANAGEMENT)
		encoded.queue = INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE;
	else
		encoded.queue = INTEL_WIFI_TX_LEGACY_DATA_QUEUE;

	/*
	 * Keeps the data queue for QoS data on a QoS link: every other frame
	 * goes on the management queue, its TID field unchanged.
	 */
	if (request->qos_link == 1U) {
		if (!iwifi_tx_legacy_is_qos_data(request->frame))
			encoded.queue = INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE;
	}

	/* Succeeded: publishes the command and clears the local copy. */
	*prepared = encoded;
	kern_memset(&encoded, 0, sizeof(encoded));
	return INTEL_WIFI_TX_OK;
}

/*
 * Gives the offset of the scratch field from the start of the command header.
 */
uint64_t
drv_intel_wifi_tx_legacy_scratch_offset(
	void)
{
	return INTEL_WIFI_TX_LEGACY_HEADER_SIZE + IWIFI_TX_LEGACY_SCRATCH_OFFSET;
}

/*
 * Writes the sequence number of a QoS data frame into the MAC header of a
 * prepared first-generation command (see the header for the contract).
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.4.4 (Sequence Control field:
 * fragment number in bits 3:0, sequence number in bits 15:4; section number
 * unverified).
 */
int
drv_intel_wifi_tx_legacy_sequence_set(
	struct intel_wifi_tx_legacy_prepared *prepared,
	uint16_t sequence)
{
	uint8_t *header;

	/* Refuses a missing command and a sequence number of more than 12 bits. */
	if (prepared == NULL || sequence > IWIFI_TX_SEQUENCE_MAX)
		return INTEL_WIFI_TX_INVALID;

	/* Refuses a command too short to hold the transmit command and a header. */
	if (prepared->command_length < INTEL_WIFI_TX_LEGACY_HEADER_SIZE +
					       INTEL_WIFI_TX_LEGACY_COMMAND_SIZE +
					       IWIFI_TX_SEQUENCE_HEADER_MIN) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Finds the copied MAC header, which follows the transmit command. */
	header = prepared->command + INTEL_WIFI_TX_LEGACY_HEADER_SIZE +
		 INTEL_WIFI_TX_LEGACY_COMMAND_SIZE;

	/* Refuses a header that is not QoS data carrying data. */
	if (!iwifi_tx_legacy_is_qos_data(header))
		return INTEL_WIFI_TX_INVALID;

	/* Writes the sequence number with fragment number 0. */
	iwifi_tx_put_le16(header + IWIFI_TX_SEQUENCE_CONTROL_OFFSET,
			  (uint16_t)(sequence << IWIFI_TX_SEQUENCE_SHIFT));

	/* Succeeded: only the Sequence Control field changed. */
	return INTEL_WIFI_TX_OK;
}

/*
 * Writes the slot's part of a built command: the sequence (queue << 8 |
 * index) and the device address of the command's scratch field.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c (iwl_trans_pcie_tx: the
 * sequence and the scratch address of the first TB).
 */
int
drv_intel_wifi_tx_legacy_place(
	struct intel_wifi_tx_legacy_prepared *prepared,
	unsigned queue,
	uint8_t index,
	uint64_t scratch_address)
{
	uint8_t *command;

	/* Refuses a missing command, a wide queue and a 36-bit overflow. */
	if (prepared == NULL || queue > 0x1fU ||
	    (scratch_address >> 36) != 0U ||
	    prepared->command_length < INTEL_WIFI_TX_LEGACY_HEADER_SIZE +
					       INTEL_WIFI_TX_LEGACY_COMMAND_SIZE) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* The sequence, then the address of the scratch field. */
	iwifi_tx_put_le16(prepared->command + 2U,
			  (uint16_t)(((uint16_t)queue << 8) | index));
	command = prepared->command + INTEL_WIFI_TX_LEGACY_HEADER_SIZE;
	iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_SCRATCH_LOW_OFFSET,
			  (uint32_t)scratch_address);
	command[IWIFI_TX_LEGACY_SCRATCH_HIGH_OFFSET] =
		(uint8_t)((scratch_address >> 32) & 0x0fU);
	return INTEL_WIFI_TX_OK;
}

/*
 * Decodes the first-generation response for one sent frame.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_rx_tx_cmd_single and iwl_mvm_get_scd_ssn: the queue and index of
 * the sequence, the outcome, and the scheduler sequence after the frame
 * statuses; TX_RES_RATE_TABLE_COL_GET reads the table's colour from tlc_info).
 */
int
drv_intel_wifi_tx_legacy_response_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_tx_legacy_response *response)
{
	struct intel_wifi_tx_legacy_response decoded;
	uint32_t status;
	uint8_t table_byte;

	/* Refuses missing arguments. */
	if (message == NULL || response == NULL)
		return INTEL_WIFI_TX_INVALID;

	/* Refuses a message other than the transmit response to the host. */
	if (message->group != INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC ||
	    message->opcode != INTEL_WIFI_TX_LEGACY_OPCODE ||
	    (message->queue & 0x80U) != 0U) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/* Refuses a missing or short payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_TX_INVALID;
	if (message->payload_length < INTEL_WIFI_TX_LEGACY_RESPONSE_SIZE)
		return INTEL_WIFI_TX_TRUNCATED;

	/* Refuses a response that reports other than one frame. */
	if (message->payload[0U] != 1U)
		return INTEL_WIFI_TX_UNSUPPORTED;

	/* Renders the response. */
	kern_memset(&decoded, 0, sizeof(decoded));
	status = iwifi_tx_get_le16(message->payload +
				   IWIFI_TX_LEGACY_RESPONSE_STATUS_OFFSET);
	decoded.status = (uint16_t)status;
	decoded.scheduler_sequence = (uint16_t)(iwifi_tx_get_le32(
		message->payload + IWIFI_TX_LEGACY_RESPONSE_SSN_OFFSET) &
		IWIFI_TX_LEGACY_SSN_MASK);
	decoded.sequence_control = iwifi_tx_get_le16(message->payload + 28U);
	decoded.byte_count = iwifi_tx_get_le16(message->payload + 30U);
	decoded.queue = (uint8_t)(message->queue & 0x1fU);
	decoded.index = message->index;
	decoded.rts_retries = message->payload[2U];
	decoded.frame_retries = message->payload[3U];

	/* Reads the rate the frame was first sent at and the table it used. */
	decoded.initial_rate = iwifi_tx_get_le32(
		message->payload + IWIFI_TX_LEGACY_RESPONSE_INITIAL_RATE_OFFSET);
	table_byte = message->payload[IWIFI_TX_LEGACY_RESPONSE_TABLE_BYTE_OFFSET];
	decoded.table_color = (uint8_t)((table_byte >>
					 IWIFI_TX_LEGACY_RESPONSE_COLOR_SHIFT) &
					IWIFI_TX_LEGACY_RESPONSE_COLOR_MASK);
	if ((table_byte & IWIFI_TX_LEGACY_RESPONSE_RATE_INDEX_INVALID) != 0U)
		decoded.rate_index_invalid = 1U;

	status &= IWIFI_TX_OUTCOME_MASK;
	if (status == IWIFI_TX_OUTCOME_DELIVERED ||
	    status == IWIFI_TX_OUTCOME_SENT_WITHOUT_ACK) {
		decoded.acknowledged = 1U;
	}

	/* Succeeded: a frame that was not delivered is reported as failed. */
	*response = decoded;
	if (!decoded.acknowledged)
		return INTEL_WIFI_TX_FAILED;
	return INTEL_WIFI_TX_OK;
}

/* Finds the length of the MAC header of a frame to send. */
static int
iwifi_tx_header_length(
	const uint8_t *frame,
	size_t length,
	size_t *header_length)
{
	uint16_t frame_control;
	uint16_t subtype;
	uint16_t type;
	size_t required;

	/* Refuses missing arguments and a frame without frame control. */
	if (frame == NULL || header_length == NULL || length < 2U)
		return INTEL_WIFI_TX_INVALID;

	/* Takes the type and the subtype of the frame. */
	frame_control = iwifi_tx_get_le16(frame);
	type = frame_control & IWIFI_TX_FRAME_TYPE_MASK;
	subtype = frame_control & IWIFI_TX_FRAME_SUBTYPE_MASK;

	/*
	 * Measures the header of a management or data frame; others are
	 * refused.
	 */
	if (type == IWIFI_TX_FRAME_TYPE_MANAGEMENT) {
		/* With +HTC/Order set the header carries HT control. */
		required = 24U;
		if ((frame_control & IWIFI_TX_ORDER) != 0U)
			required += 4U;
	} else if (type == IWIFI_TX_FRAME_TYPE_DATA) {
		/*
		 * A frame between two distribution systems has a fourth
		 * address.
		 */
		required = 24U;
		if ((frame_control & (IWIFI_TX_TO_DS | IWIFI_TX_FROM_DS)) ==
		    (IWIFI_TX_TO_DS | IWIFI_TX_FROM_DS))
			required += 6U;

		/* A QoS data frame carries the QoS control field. */
		if ((subtype & IWIFI_TX_FRAME_SUBTYPE_QOS) != 0U) {
			required += 2U;

			/* With +HTC/Order set it also carries HT control. */
			if ((frame_control & IWIFI_TX_ORDER) != 0U)
				required += 4U;
		}
	} else if (type == IWIFI_TX_FRAME_TYPE_CONTROL) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	} else {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Refuses a header longer than the command can carry. */
	if (required > INTEL_WIFI_TX_MAC_HEADER_MAX)
		return INTEL_WIFI_TX_OVERSIZED;

	/* Refuses a frame shorter than its header. */
	if (length < required)
		return INTEL_WIFI_TX_TRUNCATED;

	/* Succeeded: reports the header length. */
	*header_length = required;
	return INTEL_WIFI_TX_OK;
}

/* Reads a 16-bit little-endian value. */
static uint16_t
iwifi_tx_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)bytes[0U] | ((uint16_t)bytes[1U] << 8);
}

/* Checks that a transmit request is consistent with its frame. */
static int
iwifi_tx_request_validate(
	const struct intel_wifi_tx_request *request,
	size_t header_length)
{
	uint16_t frame_control;
	uint16_t expected_type;
	int result;

	/*
	 * Refuses unset identifiers, impossible lengths and out-of-range
	 * fields.
	 */
	if (request->connection_generation == 0U ||
	    request->cookie == 0U ||
	    request->length < header_length ||
	    request->length > INTEL_WIFI_TX_FRAME_MAX ||
	    (request->encrypted != 0U && request->encrypted != 1U) ||
	    (request->band_5ghz != 0U && request->band_5ghz != 1U) ||
	    request->key_index > 3U ||
	    (request->frame_class != INTEL_WIFI_TX_FRAME_MANAGEMENT &&
	     request->frame_class != INTEL_WIFI_TX_FRAME_EAPOL &&
	     request->frame_class != INTEL_WIFI_TX_FRAME_DATA)) {
		return INTEL_WIFI_TX_INVALID;
	}

	/*
	 * A management request carries a management frame, the others a data
	 * frame.
	 */
	frame_control = iwifi_tx_get_le16(request->frame);
	if (request->frame_class == INTEL_WIFI_TX_FRAME_MANAGEMENT) {
		expected_type = IWIFI_TX_FRAME_TYPE_MANAGEMENT;
	} else {
		expected_type = IWIFI_TX_FRAME_TYPE_DATA;
	}

	/* Refuses a frame of another type. */
	if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) != expected_type)
		return INTEL_WIFI_TX_INVALID;

	/* Management frames are not encrypted by this driver. */
	if (request->frame_class == INTEL_WIFI_TX_FRAME_MANAGEMENT &&
	    request->encrypted) {
		return INTEL_WIFI_TX_UNSUPPORTED;
	}

	/*
	 * Refuses a plain frame that carries key fields or is marked protected.
	 */
	if (!request->encrypted &&
	    (request->key_generation != 0U ||
	     request->packet_number != 0U ||
	     request->key_index != 0U ||
	     (frame_control & IWIFI_TX_PROTECTED) != 0U)) {
		return INTEL_WIFI_TX_INVALID;
	}

	/*
	 * Refuses an encrypted frame without a key, a usable packet number or
	 * the mark.
	 */
	if (request->encrypted &&
	    (request->key_generation == 0U ||
	     request->packet_number == 0U ||
	     request->packet_number > 0x0000ffffffffffffULL ||
	     (frame_control & IWIFI_TX_PROTECTED) == 0U)) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* A plain frame needs no CCMP header. */
	if (!request->encrypted)
		return INTEL_WIFI_TX_OK;

	/* Checks the CCMP header of an encrypted frame. */
	result = iwifi_tx_ccmp_validate(request, header_length);
	if (result != INTEL_WIFI_TX_OK)
		return result;

	/* Succeeded: the request is consistent. */
	return INTEL_WIFI_TX_OK;
}

/*
 * Checks that the CCMP header of a frame matches the request's key and packet
 * number.
 */
static int
iwifi_tx_ccmp_validate(
	const struct intel_wifi_tx_request *request,
	size_t header_length)
{
	const uint8_t *ccmp;
	uint64_t packet_number;

	/* Refuses a frame too short for the CCMP header. */
	if (header_length > request->length ||
	    request->length - header_length < IWIFI_TX_CCMP_HEADER_SIZE) {
		return INTEL_WIFI_TX_TRUNCATED;
	}

	/* Refuses a reserved byte, a missing Ext IV or another key index. */
	ccmp = request->frame + header_length;
	if (ccmp[2U] != 0U ||
	    (ccmp[3U] & 0x3fU) != IWIFI_TX_CCMP_EXTENDED_IV ||
	    (ccmp[3U] >> 6) != request->key_index) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Refuses a header whose packet number is not the request's. */
	packet_number = (uint64_t)ccmp[0U] | ((uint64_t)ccmp[1U] << 8) |
			((uint64_t)ccmp[4U] << 16) |
			((uint64_t)ccmp[5U] << 24) |
			((uint64_t)ccmp[6U] << 32) | ((uint64_t)ccmp[7U] << 40);
	if (packet_number != request->packet_number)
		return INTEL_WIFI_TX_STALE;

	/* Succeeded: the header matches. */
	return INTEL_WIFI_TX_OK;
}

/* Stores a 16-bit value in little-endian byte order. */
static void
iwifi_tx_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0U] = (uint8_t)value;
	bytes[1U] = (uint8_t)(value >> 8);
}

/* Stores a 32-bit value in little-endian byte order. */
static void
iwifi_tx_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0U] = (uint8_t)value;
	bytes[1U] = (uint8_t)(value >> 8);
	bytes[2U] = (uint8_t)(value >> 16);
	bytes[3U] = (uint8_t)(value >> 24);
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_tx_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0U] | ((uint32_t)bytes[1U] << 8) |
	       ((uint32_t)bytes[2U] << 16) | ((uint32_t)bytes[3U] << 24);
}

/* Chooses the TID field: the QoS TID, 0 for other data, 8 for management. */
static uint8_t
iwifi_tx_legacy_tid(
	const struct intel_wifi_tx_request *request,
	size_t header_length,
	uint16_t frame_control)
{
	size_t qos;

	/* A management frame has the management TID. */
	if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) !=
	    IWIFI_TX_FRAME_TYPE_DATA) {
		return IWIFI_TX_LEGACY_TID_MANAGEMENT;
	}

	/* Data without QoS control has TID 0. */
	if ((frame_control & IWIFI_TX_FRAME_SUBTYPE_QOS) == 0U)
		return IWIFI_TX_LEGACY_TID_NON_QOS;

	/* The QoS control field ends the header, before any HT control. */
	qos = header_length - 2U;
	if ((frame_control & IWIFI_TX_ORDER) != 0U)
		qos -= 4U;
	return (uint8_t)(request->frame[qos] & IWIFI_TX_QOS_TID_MASK);
}

/* Chooses the power-management frame timeout of a frame. */
static uint16_t
iwifi_tx_legacy_pm_timeout(
	const struct intel_wifi_tx_request *request,
	uint16_t frame_control)
{
	uint16_t subtype;

	/* The key handshake waits as a management frame; data does not. */
	if (request->frame_class == INTEL_WIFI_TX_FRAME_EAPOL)
		return IWIFI_TX_LEGACY_PM_MANAGEMENT;
	if (request->frame_class == INTEL_WIFI_TX_FRAME_DATA)
		return IWIFI_TX_LEGACY_PM_NONE;

	/* An association request waits longest, an action frame not at all. */
	subtype = frame_control & IWIFI_TX_FRAME_SUBTYPE_MASK;
	if (subtype == IWIFI_TX_SUBTYPE_ASSOCIATION_REQUEST ||
	    subtype == IWIFI_TX_SUBTYPE_REASSOCIATION_REQUEST) {
		return IWIFI_TX_LEGACY_PM_ASSOCIATION;
	}
	if (subtype == IWIFI_TX_SUBTYPE_ACTION)
		return IWIFI_TX_LEGACY_PM_NONE;
	return IWIFI_TX_LEGACY_PM_MANAGEMENT;
}

/*
 * Tells whether a frame is QoS data carrying data: type data, the QoS bit of
 * the subtype set and the No Data bit clear.  A QoS Null is not one.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_tx_mpdu: a QoS Null frame goes to the management queue, not to the
 * queue of QoS data).
 */
static int
iwifi_tx_legacy_is_qos_data(
	const uint8_t *frame)
{
	uint16_t frame_control;
	uint16_t subtype;

	/* Refuses a frame that is not a data frame. */
	frame_control = iwifi_tx_get_le16(frame);
	if ((frame_control & IWIFI_TX_FRAME_TYPE_MASK) !=
	    IWIFI_TX_FRAME_TYPE_DATA) {
		return 0;
	}

	/* Refuses data without QoS control. */
	subtype = frame_control & IWIFI_TX_FRAME_SUBTYPE_MASK;
	if ((subtype & IWIFI_TX_FRAME_SUBTYPE_QOS) == 0U)
		return 0;

	/* Refuses a frame that carries no data (a QoS Null). */
	if ((subtype & IWIFI_TX_FRAME_SUBTYPE_NO_DATA) != 0U)
		return 0;

	/* Succeeded: QoS data carrying data. */
	return 1;
}

/*
 * Builds the first-generation transmit command of a BlockAckReq control
 * frame.
 *
 * The command asks for an acknowledgment and marks the frame as a BlockAckReq
 * with its own retry limit, the TID of the BAR control field and the fixed
 * rate; the firmware does not number it.  The frame goes on the management
 * queue, so it never waits behind the data queue's aggregate.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_set_tx_cmd: TX_CMD_FLG_ACK and TX_CMD_FLG_BAR and the TID of the
 * BAR control field; iwl_mvm_set_tx_cmd_rate: the retry limit
 * IWL_BAR_DFAULT_RETRY_LIMIT and the rate in the command).
 */
static int
iwifi_tx_legacy_prepare_block_ack_request(
	const struct intel_wifi_tx_request *request,
	uint8_t station,
	struct intel_wifi_tx_legacy_prepared *prepared)
{
	struct intel_wifi_tx_legacy_prepared encoded;
	uint8_t *command;
	uint16_t bar_control;
	uint32_t offload;

	/* Refuses a frame too short for its header and its two fields. */
	if (request->length < IWIFI_TX_BLOCK_ACK_REQUEST_LENGTH_MIN ||
	    request->length > INTEL_WIFI_TX_FRAME_MAX) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Refuses a request that is not a plain management-class frame. */
	if (request->frame_class != INTEL_WIFI_TX_FRAME_MANAGEMENT ||
	    request->encrypted != 0U ||
	    (request->band_5ghz != 0U && request->band_5ghz != 1U)) {
		return INTEL_WIFI_TX_INVALID;
	}

	/* Offload assist: the 16-byte header in words; no pad, 16 % 4 == 0. */
	offload = (uint32_t)((IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE / 2U) &
			     IWIFI_TX_OFFLOAD_MAC_HEADER_MASK)
		  << IWIFI_TX_OFFLOAD_MAC_HEADER_SHIFT;

	/* Writes the command header; the slot gives the sequence later. */
	kern_memset(&encoded, 0, sizeof(encoded));
	encoded.command[0U] = INTEL_WIFI_TX_LEGACY_OPCODE;
	encoded.command[1U] = INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC;

	/* Writes the transmit command. */
	command = encoded.command + INTEL_WIFI_TX_LEGACY_HEADER_SIZE;
	iwifi_tx_put_le16(command + IWIFI_TX_LEGACY_LENGTH_OFFSET,
			  (uint16_t)request->length);
	iwifi_tx_put_le16(command + IWIFI_TX_LEGACY_OFFLOAD_OFFSET,
			  (uint16_t)offload);
	iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_FLAGS_OFFSET,
			  IWIFI_TX_LEGACY_FLAG_ACK |
				  IWIFI_TX_LEGACY_FLAG_BLOCK_ACK_REQUEST);
	if (request->band_5ghz) {
		iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_RATE_OFFSET,
				  IWIFI_TX_LEGACY_RATE_6M_OFDM);
	} else {
		iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_RATE_OFFSET,
				  IWIFI_TX_LEGACY_RATE_1M_CCK);
	}
	command[IWIFI_TX_LEGACY_STATION_OFFSET] = station;
	iwifi_tx_put_le32(command + IWIFI_TX_LEGACY_LIFETIME_OFFSET,
			  IWIFI_TX_LEGACY_LIFETIME_INFINITE);
	command[IWIFI_TX_LEGACY_RTS_RETRY_OFFSET] = IWIFI_TX_LEGACY_RTS_RETRIES;
	command[IWIFI_TX_LEGACY_DATA_RETRY_OFFSET] =
		IWIFI_TX_LEGACY_BLOCK_ACK_REQUEST_RETRIES;

	/* The TID comes from the BAR control field, after the 16-byte header. */
	bar_control = iwifi_tx_get_le16(request->frame +
					IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE);
	command[IWIFI_TX_LEGACY_TID_OFFSET] =
		(uint8_t)(bar_control >> IWIFI_TX_BLOCK_ACK_REQUEST_TID_SHIFT);

	/* Copies the MAC header after the command; the rest is the payload. */
	kern_memcpy(command + INTEL_WIFI_TX_LEGACY_COMMAND_SIZE, request->frame,
		    IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE);
	encoded.command_length = INTEL_WIFI_TX_LEGACY_HEADER_SIZE +
				 INTEL_WIFI_TX_LEGACY_COMMAND_SIZE +
				 IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE;
	encoded.payload_offset = IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE;
	encoded.payload_length =
		request->length - IWIFI_TX_BLOCK_ACK_REQUEST_HEADER_SIZE;
	encoded.frame_length = (uint16_t)request->length;
	encoded.queue = INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE;

	/* Succeeded: publishes the command and clears the local copy. */
	*prepared = encoded;
	kern_memset(&encoded, 0, sizeof(encoded));
	return INTEL_WIFI_TX_OK;
}
