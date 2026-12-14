/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi transmit commands contract: the API 89 image's and the older
 * (8000 and 9000) images'.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TX_H
#define KERN_DRIVERS_INTEL_WIFI_TX_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"

/*
 * The transmit command and the limits of a frame and of a data queue.
 *
 * The command is opcode 0x1c, sent in family 1 on the data queue, not on the
 * command ring.  The pinned API 89 image lists command version 10 and
 * completion version 7.  Its fixed part is 28 bytes and the MAC header after
 * it at most 36 bytes, with up to 2 bytes of padding.  A frame body may not
 * exceed 2304 bytes (the 802.11 MSDU limit).  A data queue has 256
 * descriptors; the firmware's queue numbers run from 1 to 511; its scheduler
 * sequence numbers are 16 bits wide.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (TX_CMD) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/tx.h (the transmit command).
 */
#define INTEL_WIFI_TX_FAMILY 1U
#define INTEL_WIFI_TX_OPCODE 0x1cU
#define INTEL_WIFI_TX_COMMAND_VERSION 10U
#define INTEL_WIFI_TX_NOTIFICATION_VERSION 7U

/*
 * The later transmit layouts: the command version 12 (the version-10 layout
 * the encoder writes) and the response versions 8 and 9 (one layout with
 * version 7; version 9 carries the rate word in format 3).
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/tx.h (struct iwl_tx_cmd and
 * struct iwl_tx_resp, versions 6 to 9).
 */
#define INTEL_WIFI_TX_COMMAND_V12_VERSION 12U
#define INTEL_WIFI_TX_NOTIFICATION_V8_VERSION 8U
#define INTEL_WIFI_TX_NOTIFICATION_V9_VERSION 9U

#define INTEL_WIFI_TX_COMMAND_FIXED_SIZE 28U
#define INTEL_WIFI_TX_MAC_HEADER_MAX 36U
#define INTEL_WIFI_TX_COMMAND_BUFFER_SIZE                                     \
	(INTEL_WIFI_TX_COMMAND_FIXED_SIZE + INTEL_WIFI_TX_MAC_HEADER_MAX + 2U)
#define INTEL_WIFI_TX_FRAME_MAX 2304U
#define INTEL_WIFI_TX_QUEUE_SLOTS 256U
#define INTEL_WIFI_TX_QUEUE_MIN 1U
#define INTEL_WIFI_TX_QUEUE_MAX 511U
#define INTEL_WIFI_TX_SCHEDULER_SEQUENCE_LIMIT 65536U

/* The results of the transmit codecs. */
enum intel_wifi_tx_result {
	INTEL_WIFI_TX_OK = 0,
	INTEL_WIFI_TX_INVALID = 1,
	INTEL_WIFI_TX_UNSUPPORTED = 2,
	INTEL_WIFI_TX_TRUNCATED = 3,
	INTEL_WIFI_TX_OVERSIZED = 4,
	INTEL_WIFI_TX_STALE = 5,
	INTEL_WIFI_TX_FAILED = 6,
	INTEL_WIFI_TX_BUFFER_TOO_SMALL = 7
};

/*
 * The kinds of frame a caller may send: a management frame, an EAPOL frame
 * of the key handshake, or a data frame.
 */
enum intel_wifi_tx_frame_class {
	INTEL_WIFI_TX_FRAME_MANAGEMENT = 1,
	INTEL_WIFI_TX_FRAME_EAPOL = 2,
	INTEL_WIFI_TX_FRAME_DATA = 3
};

/*
 * One frame to send, with the connection and key it belongs to.
 *
 * The frame bytes stay owned by the caller until the completion arrives.
 * key is the 16-byte temporal key of an encrypted frame for a firmware whose
 * transmit command carries the key (the first-generation command); it is
 * read while the command is built and may be NULL otherwise.  firmware_rate
 * asks the newer command to leave the rate of a data frame to the firmware's
 * rate control, which the driver has configured for the connection; the
 * first-generation command takes it as "send this data frame from the
 * station's rate table" (the table the driver's rate control sent), and
 * ignores it for the frames of the key handshake and management frames.
 * qos_link says the first-generation connection agreed a QoS link: every
 * frame that is not a QoS data frame carrying data (type data, QoS subtype
 * bit set, No Data subtype bit clear; a QoS Null is not one) then goes on
 * the management queue, its TID field unchanged, so the data queue carries
 * QoS data of TID 0 only.  The newer command ignores qos_link.
 * yield is 1 for a data frame whose sender sends it again after a refusal
 * (WLAN_RADIO_TX_YIELD): the data queue refuses it a few slots before it is
 * full (INTEL_WIFI_TX_RING_YIELD_RESERVE).  The command builders ignore it.
 */
struct intel_wifi_tx_request {
	uint64_t connection_generation;
	uint64_t cookie;
	uint64_t key_generation;
	uint64_t packet_number;
	const uint8_t *frame;
	const uint8_t *key;
	size_t length;
	enum intel_wifi_tx_frame_class frame_class;
	uint8_t encrypted;
	uint8_t key_index;
	uint8_t band_5ghz;
	uint8_t firmware_rate;
	uint8_t qos_link;
	uint8_t yield;
	uint8_t reserved[2];
};

/*
 * The transmit command built for one frame.
 *
 * command contains the Gen3 v10 fixed body, the copied 802.11 header, and
 * optional alignment padding.  payload_offset/payload_length select the
 * caller-owned frame bytes which form the following TFD transfer buffer.
 * For a protected CCMP frame the common WLAN boundary supplies and validates
 * the eight-byte IV, but the firmware inserts that IV and the MIC from its
 * installed key state.  The prepared transfer therefore skips the supplied
 * IV and frame_length is the firmware input length with that IV removed.
 */
struct intel_wifi_tx_prepared {
	uint8_t command[INTEL_WIFI_TX_COMMAND_BUFFER_SIZE];
	size_t command_length;
	size_t payload_offset;
	size_t payload_length;
	uint64_t connection_generation;
	uint64_t cookie;
	uint64_t key_generation;
	uint64_t packet_number;
	uint16_t frame_length;
	uint8_t encrypted;
	uint8_t key_index;
};

/*
 * The decoded completion of one sent frame.  initial_rate is the rate word
 * the frame was sent at (bytes 4-7 of the response), in format 2: converted
 * from format 3 for response version 9.
 */
struct intel_wifi_tx_completion {
	uint32_t hardware_generation;
	uint32_t scheduler_sequence;
	uint32_t initial_rate;
	uint16_t queue;
	uint16_t sequence_control;
	uint16_t byte_count;
	uint8_t index;
	uint8_t acknowledged;
	uint8_t rts_retries;
	uint8_t frame_retries;
};

/*
 * The first-generation transmit command (classic opcode 0x1c, layout 6) and
 * its response (layout 3).
 *
 * The command a data queue's TFD carries is the 4-byte command header, the
 * 56-byte transmit command, the MAC header and up to 2 bytes that align the
 * header to four bytes; the rest of the frame, the CCMP header included,
 * follows from the caller's buffer.  The key is 16 bytes.  The response for
 * one frame is 36 bytes, one 4-byte frame status and the 4-byte scheduler
 * sequence number.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/tx.h
 * (struct iwl_tx_cmd_v6_params, struct iwl_tx_resp_v3, struct
 * agg_tx_status) and drivers/net/wireless/intel/iwlwifi/fw/api/cmdhdr.h
 * (struct iwl_cmd_header).
 */
#define INTEL_WIFI_TX_LEGACY_OPCODE 0x1cU
#define INTEL_WIFI_TX_LEGACY_COMMAND_VERSION 6U
#define INTEL_WIFI_TX_LEGACY_RESPONSE_VERSION 3U
#define INTEL_WIFI_TX_LEGACY_HEADER_SIZE 4U
#define INTEL_WIFI_TX_LEGACY_COMMAND_SIZE 56U
#define INTEL_WIFI_TX_LEGACY_BUFFER_SIZE                                      \
	(INTEL_WIFI_TX_LEGACY_HEADER_SIZE + INTEL_WIFI_TX_LEGACY_COMMAND_SIZE + \
	 INTEL_WIFI_TX_MAC_HEADER_MAX + 2U)
#define INTEL_WIFI_TX_LEGACY_KEY_BYTES 16U
#define INTEL_WIFI_TX_LEGACY_RESPONSE_SIZE 44U

/*
 * The data queues of the first-generation connection: frames of the key
 * handshake and data go on the data queue, management frames on the
 * management queue.
 */
#define INTEL_WIFI_TX_LEGACY_DATA_QUEUE 4U
#define INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE 5U

/*
 * The first-generation transmit command built for one frame.
 *
 * command holds the command header, the transmit command, the MAC header and
 * its alignment; the queue's slot fills in the command's sequence and the
 * device address of its scratch field (drv_intel_wifi_tx_legacy_place).
 * payload_offset/payload_length select the frame bytes after the MAC header,
 * which the next TFD buffer carries.  frame_length is the whole frame the
 * command names (the CCMP header included, the MIC not); queue is the data
 * queue the frame belongs on.
 */
struct intel_wifi_tx_legacy_prepared {
	uint8_t command[INTEL_WIFI_TX_LEGACY_BUFFER_SIZE];
	size_t command_length;
	size_t payload_offset;
	size_t payload_length;
	uint16_t frame_length;
	uint8_t queue;
	uint8_t ccmp;
};

/*
 * The decoded first-generation response for one sent frame.
 *
 * initial_rate is the rate word of the older format (intel-wifi-rate.h)
 * the frame was first sent at (bytes 4-7 of the response).  table_color is
 * the colour (0-7) of the station's rate table the firmware used (bits 4-6
 * of the rate table byte, byte 32), and rate_index_invalid is 1 when bit 7
 * of that byte says the frame was not sent from the table (then
 * table_color means nothing).
 */
struct intel_wifi_tx_legacy_response {
	uint16_t scheduler_sequence;
	uint16_t sequence_control;
	uint16_t byte_count;
	uint16_t status;
	uint8_t queue;
	uint8_t index;
	uint8_t acknowledged;
	uint8_t rts_retries;
	uint8_t frame_retries;
	uint32_t initial_rate;
	uint8_t table_color;
	uint8_t rate_index_invalid;
};

/*
 * Accepts an image whose transmit command layout is 10 or 12 and whose
 * response layout is 7, 8 or 9; the command is encoded in the version-10
 * layout for both, and the completion decoder reads versions 7 to 9 in one
 * layout (the rate word in format 3 from version 9).
 */
int
drv_intel_wifi_tx_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_tx_legacy_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_tx_legacy_prepare(
	const struct intel_wifi_tx_request *request,
	uint8_t station,
	struct intel_wifi_tx_legacy_prepared *prepared);

int
drv_intel_wifi_tx_legacy_place(
	struct intel_wifi_tx_legacy_prepared *prepared,
	unsigned queue,
	uint8_t index,
	uint64_t scratch_address);

uint64_t
drv_intel_wifi_tx_legacy_scratch_offset(
	void);

/*
 * Writes the sequence number of a QoS data frame into the MAC header the
 * prepared first-generation command carries.
 *
 * The aggregation queue of the first-generation transport needs the low
 * eight bits of every frame's sequence number to equal the frame's TFD
 * index, so the transport numbers the QoS data of that queue itself and
 * overwrites the number the common layer chose.
 *
 * prepared: a command drv_intel_wifi_tx_legacy_prepare() built, not NULL.
 * sequence: the 12-bit sequence number, 0 to 4095.
 * Output: the Sequence Control field of the copied MAC header (bytes 22-23
 * of the header) becomes sequence << 4 (fragment number 0); nothing else
 * changes.  On an error nothing is written.
 * Errors: INTEL_WIFI_TX_INVALID for a NULL prepared, a sequence above 4095,
 * a command shorter than the command and a 24-byte header, or a copied
 * header that is not a QoS data frame carrying data (type 2, subtype bit
 * 3 set and bit 2 clear).
 *
 * Values referenced: IEEE Std 802.11-2020 (Sequence Control field, MAC
 * frame format; section number unverified).
 */
int
drv_intel_wifi_tx_legacy_sequence_set(
	struct intel_wifi_tx_legacy_prepared *prepared,
	uint16_t sequence);

int
drv_intel_wifi_tx_legacy_response_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_tx_legacy_response *response);

int
drv_intel_wifi_tx_prepare(
	const struct intel_wifi_tx_request *request,
	struct intel_wifi_tx_prepared *prepared);

int
drv_intel_wifi_tx_completion_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t hardware_generation,
	uint16_t expected_queue,
	uint8_t expected_index,
	struct intel_wifi_tx_completion *completion);

#endif
