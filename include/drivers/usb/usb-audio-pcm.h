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

#ifndef KERN_DRIVERS_USB_AUDIO_PCM_H
#define KERN_DRIVERS_USB_AUDIO_PCM_H

#include <stddef.h>
#include <stdint.h>

/* Bresenham accumulator state for fractional frames-per-packet generation. */
struct uac_bresenham {
	uint32_t base_frames;
	uint32_t rem_frames;
	uint32_t packets_per_sec;
	uint32_t accum;
};

/*
 * Initializes a Bresenham rate generator for sample_rate and packets_per_sec.
 */
void
usb_audio_bresenham_init(
	struct uac_bresenham *state,
	uint32_t sample_rate,
	uint32_t packets_per_sec);

/*
 * Returns the number of PCM frames to place in the next isochronous packet.
 */
uint32_t
usb_audio_bresenham_next(
	struct uac_bresenham *state);

/*
 * Decodes a USB Audio 10.14 (3-byte) or 16.16 (4-byte) feedback value into
 * 16.16 fixed-point frames per packet, validating against nominal_q16.
 */
int
usb_audio_decode_feedback(
	const uint8_t *buf,
	size_t len,
	uint32_t nominal_q16,
	uint32_t *out_q16);

/*
 * Computes the next packet frame count from a 16.16 feedback rate and
 * updates the fractional accumulator.
 */
uint32_t
usb_audio_feedback_next(
	uint32_t rate_q16,
	uint32_t *accum_q16);

/*
 * Copies n bytes out of the ring, starting at byte offset pos and continuing
 * at offset 0 when the end of the ring is reached, into dst.
 *
 * ring and dst must not be NULL and ring_bytes must not be 0.  A pos at or
 * beyond ring_bytes is taken modulo ring_bytes.  n may be 0 and may exceed
 * ring_bytes.  dst must hold n bytes and must not overlap the ring.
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
	uint32_t n);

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
	uint32_t n);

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
	uint32_t *lengths);

#endif
