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
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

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
	UNUSED_PARAMETER(station);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(start_sequence);
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(station);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
}

/*
 * Decodes the answer to an open command into the session number.
 *
 * Reports TRUNCATED for a short answer and MALFORMED for a session number
 * of INTEL_WIFI_BLOCKACK_SESSIONS or more.
 */
int
drv_intel_wifi_blockack_session_answer_decode(
	const struct intel_wifi_protocol_message *message,
	uint8_t *session)
{
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(session);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
}

/*
 * Decodes a compressed block-ack notification and its retire entries.
 *
 * Reports TRUNCATED when the payload is shorter than the entries it
 * announces and OVERSIZED when they exceed retire_capacity; nothing is
 * retired from a notice that fails.
 */
int
drv_intel_wifi_blockack_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_blockack_notice *notice,
	struct intel_wifi_blockack_retire *retire,
	size_t retire_capacity)
{
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(notice);
	UNUSED_PARAMETER(retire);
	UNUSED_PARAMETER(retire_capacity);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(notice);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(aggregate);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(release);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(release);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(word);
	UNUSED_PARAMETER(reorder);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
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
	UNUSED_PARAMETER(receiver);
	UNUSED_PARAMETER(transmitter);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(start_sequence);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_BLOCKACK_UNSUPPORTED;
}
