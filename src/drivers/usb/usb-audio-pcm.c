/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure PCM rate generation, feedback decoding, and ring copy and packet
 * layout helpers for the USB Audio Class driver.
 */

#include <drivers/usb/usb-audio-pcm.h>

#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>

/*
 * Initializes a Bresenham rate generator for sample_rate and packets_per_sec.
 */
void
usb_audio_bresenham_init(
	struct uac_bresenham *state,
	uint32_t sample_rate,
	uint32_t packets_per_sec)
{
	/* Ignores a missing generator. */
	if (state == NULL)
		return;

	/* A rate with no packet count is taken as one packet per millisecond. */
	if (packets_per_sec == 0U)
		packets_per_sec = 1000U;

	/* Splits the rate into whole frames per packet and the left-over frames per second. */
	state->base_frames = sample_rate / packets_per_sec;
	state->rem_frames = sample_rate % packets_per_sec;
	state->packets_per_sec = packets_per_sec;
	state->accum = 0U;

	/* Succeeded: the generator starts a second with nothing owed. */
	return;
}

/*
 * Returns the number of PCM frames to place in the next isochronous packet.
 */
uint32_t
usb_audio_bresenham_next(
	struct uac_bresenham *state)
{
	uint32_t frames;

	/* A missing generator yields no frames. */
	if (state == NULL)
		return 0U;

	/* Takes the whole frames and owes the fraction one more packet. */
	frames = state->base_frames;
	state->accum += state->rem_frames;

	/* A whole frame has accumulated, so this packet carries it. */
	if (state->accum >= state->packets_per_sec) {
		state->accum -= state->packets_per_sec;
		frames++;
	}

	/* Succeeded: frames for this packet. */
	return frames;
}

/*
 * Decodes a USB Audio 10.14 (3-byte) or 16.16 (4-byte) feedback value into
 * 16.16 fixed-point frames per packet, validating against nominal_q16.
 */
int
usb_audio_decode_feedback(
	const uint8_t *buf,
	size_t len,
	uint32_t nominal_q16,
	uint32_t *out_q16)
{
	uint32_t raw;
	uint32_t q16;
	uint32_t margin;

	/* Refuses a missing buffer, result or nominal rate. */
	if (buf == NULL || out_q16 == NULL || nominal_q16 == 0U)
		return EINVAL;

	/* Full speed reports 10.14 in three bytes, high speed 16.16 in four. */
	if (len == 3U) {
		raw = (uint32_t)buf[0] |
		      ((uint32_t)buf[1] << 8) |
		      ((uint32_t)buf[2] << 16);
		q16 = raw << 2;
	} else if (len >= 4U) {
		q16 = (uint32_t)buf[0] |
		      ((uint32_t)buf[1] << 8) |
		      ((uint32_t)buf[2] << 16) |
		      ((uint32_t)buf[3] << 24);
	} else {
		return EINVAL;
	}

	/* Allows the reported rate to differ by a tenth of the nominal one. */
	margin = nominal_q16 / 10U;
	if (margin == 0U)
		margin = 1U;

	/* Rejects zero or a value outside that tolerance. */
	if (q16 == 0U ||
	    q16 < nominal_q16 - margin ||
	    q16 > nominal_q16 + margin) {
		return ERANGE;
	}

	/* Publishes the accepted rate. */
	*out_q16 = q16;

	/* Succeeded: feedback value decoded within nominal bounds. */
	return 0;
}

/*
 * Computes the next packet frame count from a 16.16 feedback rate and
 * updates the fractional accumulator.
 */
uint32_t
usb_audio_feedback_next(
	uint32_t rate_q16,
	uint32_t *accum_q16)
{
	uint32_t sum;

	/* Without an accumulator the fraction is dropped. */
	if (accum_q16 == NULL)
		return rate_q16 >> 16;

	/* Adds the rate to the fraction carried from the previous packet. */
	sum = rate_q16 + *accum_q16;
	*accum_q16 = sum & 0xffffU;

	/* Succeeded: integer frames for this packet. */
	return sum >> 16;
}

/*
 * Copies n bytes out of the ring, starting at byte offset pos and continuing
 * at offset 0 when the end of the ring is reached, into dst.
 *
 * ring and dst must not be NULL and ring_bytes must not be 0.  A pos at or
 * beyond ring_bytes is taken modulo ring_bytes.  n may be 0 and may exceed
 * ring_bytes (the ring is then read around more than once).  dst must hold n
 * bytes and must not overlap the ring.
 *
 * Returns the ring offset of the byte after the last one copied.  With an
 * argument that is not allowed, nothing is copied and pos is returned.
 */
uint32_t
usb_audio_ring_read(
	const uint8_t *ring,
	uint32_t ring_bytes,
	uint32_t pos,
	uint8_t *dst,
	uint32_t n)
{
	uint32_t room;
	uint32_t take;

	/* Copies nothing for a missing ring, destination or size. */
	if (ring == NULL || dst == NULL || ring_bytes == 0U)
		return pos;

	/* Copies the ring out piece by piece, wrapping at its end. */
	pos = pos % ring_bytes;
	while (n > 0U) {
		/* The bytes between pos and the end of the ring. */
		room = ring_bytes - pos;
		take = n;
		if (take > room)
			take = room;

		/* Copies one unbroken piece. */
		kern_memcpy(dst, ring + pos, take);
		dst += take;
		n -= take;

		/* Continues at the start of the ring after its last byte. */
		pos += take;
		if (pos == ring_bytes)
			pos = 0U;
	}

	/* Succeeded: the ring offset where the next read starts. */
	return pos;
}

/*
 * Copies n bytes from src into the ring, starting at byte offset pos and
 * continuing at offset 0 when the end of the ring is reached.
 *
 * The same rules as usb_audio_ring_read(), in the other direction.
 *
 * Returns the ring offset of the byte after the last one written.  With an
 * argument that is not allowed, nothing is copied and pos is returned.
 */
uint32_t
usb_audio_ring_write(
	uint8_t *ring,
	uint32_t ring_bytes,
	uint32_t pos,
	const uint8_t *src,
	uint32_t n)
{
	uint32_t room;
	uint32_t take;

	/* Copies nothing for a missing ring, source or size. */
	if (ring == NULL || src == NULL || ring_bytes == 0U)
		return pos;

	/* Copies into the ring piece by piece, wrapping at its end. */
	pos = pos % ring_bytes;
	while (n > 0U) {
		/* The bytes between pos and the end of the ring. */
		room = ring_bytes - pos;
		take = n;
		if (take > room)
			take = room;

		/* Copies one unbroken piece. */
		kern_memcpy(ring + pos, src, take);
		src += take;
		n -= take;

		/* Continues at the start of the ring after its last byte. */
		pos += take;
		if (pos == ring_bytes)
			pos = 0U;
	}

	/* Succeeded: the ring offset where the next write starts. */
	return pos;
}

/*
 * Lays count packets of pkt_bytes[i] bytes one after another in a transfer
 * buffer: offsets[i] is the sum of the lengths before packet i and
 * lengths[i] is pkt_bytes[i].
 *
 * pkt_bytes, offsets and lengths must hold count entries.  Returns the sum of
 * all lengths, which is the number of bytes of the transfer buffer in use, or
 * 0 for an argument that is not allowed (the outputs are then not written).
 */
uint32_t
usb_audio_plan_packets(
	const uint32_t *pkt_bytes,
	unsigned count,
	uint32_t *offsets,
	uint32_t *lengths)
{
	unsigned i;
	uint32_t total;

	/* Refuses a missing array or an empty transfer. */
	if (pkt_bytes == NULL || offsets == NULL || lengths == NULL || count == 0U)
		return 0U;

	/* Places every packet behind the ones before it. */
	total = 0U;
	for (i = 0U; i < count; i++) {
		/* Each packet starts where the previous one ended. */
		offsets[i] = total;
		lengths[i] = pkt_bytes[i];
		total += pkt_bytes[i];
	}

	/* Succeeded: bytes used in the transfer buffer. */
	return total;
}
