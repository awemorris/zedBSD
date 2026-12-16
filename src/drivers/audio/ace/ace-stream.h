/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The controller's DMA streams: ownership of a stream per direction, the
 * buffer descriptor list, the stream format, start and stop, and the
 * position that the audio framework polls.
 *
 * The position is kept in one atomic word so the framework's lock-free
 * position callback can read it without taking any driver lock.  The word is
 * either the live marker together with the fragment the DMA started at, or a
 * frozen byte offset; only a caller holding ctl_mutex writes it.
 */

#ifndef ACE_STREAM_H
#define ACE_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/dma.h>
#include <drivers/kapi/atomic.h>

#include "ace-io.h"

/*
 * The bit of the position word that marks the DMA as running.
 *
 * With it set the low bits hold the fragment the DMA started at; without it
 * the word is a frozen offset in bytes.
 */
#define ACE_STREAM_POSITION_LIVE 0x80000000U

/*
 * One DMA stream of the controller.
 *
 * One instance stands for one stream taken for one direction; it keeps its
 * register block, tag and descriptor list from setup until detach.  The
 * fields are written by the stream functions under ctl_mutex, except the
 * position word, which is also read without a lock.
 */
struct ace_stream {
	/* fields: begin */
	const struct drv_ace_io *io;
	unsigned index;
	unsigned tag;
	int capture;
	struct drv_dma_buffer bdl;
	atomic_uint_t position;
	uint32_t fragment_bytes;
	uint32_t ring_bytes;
	uint32_t first_fragment;

	/*
	 * What prepare set up: the fragment count, the format value and
	 * whether the stream is ready to start.  prepared is 0 from get until
	 * a prepare succeeds and again after a prepare fails.  They are
	 * written before the position word is published and are not changed
	 * while the position word is live.
	 */
	uint32_t fragments;
	uint16_t format;
	unsigned prepared;
	/* fields: end */
};

/*
 * The streams the driver owns.
 *
 * One instance stands for the two streams, one per direction, taken from
 * the controller's stream pool; taken[d] tells whether stream d is in use.
 * It is initialised at attach and lives as long as the controller.
 */
struct ace_stream_pool {
	/* fields: begin */
	const struct drv_ace_io *io;
	struct drv_dma_device *dma;
	unsigned iss;
	unsigned oss;
	struct ace_stream stream[2];
	unsigned taken[2];
	/* fields: end */
};

/*
 * The events of one interrupt as the streams see them.
 *
 * One instance is filled by ace_stream_ack and says which stream completed a
 * buffer and which had an error.
 */
struct ace_stream_events {
	/* fields: begin */
	unsigned reserved;

	/*
	 * Per direction (playback 0, recording 1): complete is 1 when the
	 * stream finished a buffer, error is 1 when its FIFO or descriptor
	 * error bit was set; both are 0 for a stream that did not interrupt.
	 */
	unsigned complete[2];
	unsigned error[2];
	/* fields: end */
};

/*
 * Initialises the stream pool.
 *
 * Input: pool is not NULL; io is not NULL and outlives the pool; gcap is the
 * value of the global capabilities register; dma is the DMA device.
 * Output: the pool knows the number of input and output streams and holds
 * no stream.
 * Precondition: called once from attach.
 * Errors: EINVAL for a NULL argument, ENODEV when the controller has no
 * stream for a direction.
 * Spec: High Definition Audio Specification 1.0a, global capabilities.
 * Untrusted input: gcap is decoded by masks.
 * Locks: none; called without any lock.
 */
int
ace_stream_pool_init(
	struct ace_stream_pool *pool,
	const struct drv_ace_io *io,
	uint16_t gcap,
	struct drv_dma_device *dma);

/*
 * Takes the stream of a direction and its descriptor list memory.
 *
 * Input: pool is initialised; capture is nonzero for the recording stream;
 * stream is not NULL.
 * Output: on success *stream is the stream; its index, tag and register block
 * are set and the descriptor list memory is allocated.
 * Precondition: the direction's stream is not taken.
 * Errors: EBUSY when the stream is already taken, ENOMEM when the memory
 * cannot be allocated.
 * Spec: High Definition Audio Specification 1.0a, stream descriptors.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_stream_get(
	struct ace_stream_pool *pool,
	int capture,
	struct ace_stream **stream);

/*
 * Returns a stream and frees its descriptor list memory.
 *
 * Input: pool is initialised; stream was returned by ace_stream_get.
 * Output: the stream is no longer taken.
 * Precondition: the stream is not running.
 * Errors: none.
 * Spec: none.
 * Untrusted input: a NULL stream is ignored.
 * Locks: ctl_mutex held by the caller.
 */
void
ace_stream_put(
	struct ace_stream_pool *pool,
	struct ace_stream *stream);

/*
 * Sets up a stream to play or record a ring.
 *
 * Input: stream was returned by ace_stream_get; ring is the framework's ring
 * buffer and is not NULL; fragment_bytes is the fragment size, a multiple of
 * 128; fragments is the fragment count, 2 to 256; format_code is the 16-bit
 * format value; first_fragment is the fragment the DMA starts at, below
 * fragments.
 * Output: on success the stream is stopped and reset, its descriptor list has
 * one entry per fragment with an interrupt on completion and entry 0 points
 * at fragment first_fragment of the ring, the cyclic length, last index,
 * format, tag and interrupt enables are set, and the position word is frozen
 * at first_fragment times fragment_bytes.  Repeated calls are allowed.
 * Precondition: the caller holds ctl_mutex and the stream is not running.
 * Errors: EINVAL for a bad size, count, first_fragment or ring; ETIMEDOUT
 * when the stream does not stop or does not leave reset.
 * Spec: High Definition Audio Specification 1.0a, stream descriptor and
 * buffer descriptor list.
 * Untrusted input: sizes are checked and products are formed in 64 bits.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_stream_prepare(
	struct ace_stream *stream,
	const struct drv_dma_buffer *ring,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint16_t format_code,
	uint32_t first_fragment);

/*
 * Starts the DMA.
 *
 * Input: stream was prepared.
 * Output: on success the run bit is set and seen, and the position word is
 * live with the prepared first fragment.  On ETIMEDOUT the run bit is cleared
 * again and the position word stays frozen.
 * Precondition: the caller holds ctl_mutex.
 * Errors: ETIMEDOUT when the run bit is not seen to set, EINVAL when the
 * stream was not prepared.
 * Spec: High Definition Audio Specification 1.0a, stream control.
 * Untrusted input: the wait is bounded.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_stream_start(
	struct ace_stream *stream);

/*
 * Freezes the position word without touching the hardware.
 *
 * Input: stream was prepared; fragment is below the fragment count.
 * Output: the position word is the frozen byte offset of fragment, modulo
 * the ring.
 * Precondition: the caller holds ctl_mutex.
 * Errors: none; a bad fragment freezes at 0.
 * Spec: none.
 * Untrusted input: fragment is reduced modulo the count.
 * Locks: ctl_mutex held by the caller.
 */
void
ace_stream_freeze(
	struct ace_stream *stream,
	uint32_t fragment);

/*
 * Stops the DMA after freezing the position.
 *
 * Input: stream was prepared; freeze_fragment is the fragment to freeze the
 * position at.
 * Output: the position word is frozen first, then the run bit is cleared and
 * seen to clear, so a concurrent position read never sees a live word for a
 * stopped stream.  Returns 0 on success.
 * Precondition: the caller holds ctl_mutex.
 * Errors: ETIMEDOUT when the run bit does not clear; the position stays
 * frozen.
 * Spec: High Definition Audio Specification 1.0a, stream control.
 * Untrusted input: the wait is bounded.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_stream_stop(
	struct ace_stream *stream,
	uint32_t freeze_fragment);

/*
 * Reads the stream position for the audio framework.
 *
 * Input: stream was returned by ace_stream_get.
 * Output: returns the byte position in the ring.  While the position word is
 * live it is (start fragment times fragment_bytes plus the hardware position)
 * modulo the ring; a hardware position at or above the ring size counts as 0.
 * Otherwise it is the frozen value and the hardware is not read.
 * Precondition: none.
 * Errors: none.
 * Spec: High Definition Audio Specification 1.0a, position in buffer.
 * Untrusted input: the hardware value is arbitrary and is range checked.
 * Locks: none; it never sleeps and takes no lock, so it may run under the
 * framework's interrupt-safe lock.
 */
uint32_t
ace_stream_position(
	const struct ace_stream *stream);

/*
 * Reads the link position of a stream for diagnostics.
 *
 * Input: stream was returned by ace_stream_get.
 * Output: returns the hardware's link position counter.
 * Precondition: the controller is out of reset.
 * Errors: none.
 * Spec: High Definition Audio Specification 1.0a, link position in buffer.
 * Untrusted input: the value is only returned.
 * Locks: none; it never sleeps.
 */
uint32_t
ace_stream_lpib(
	const struct ace_stream *stream);

/*
 * Acknowledges the stream status bits of one interrupt.
 *
 * Input: pool is initialised; intsts is the interrupt status register value;
 * events is not NULL.
 * Output: for each taken stream whose bit is set the status register is read
 * and the bits it showed are cleared by writing them back as 8 bits; events
 * records completion and error bits.  Returns the number of streams that
 * had a bit set.
 * Precondition: called from the interrupt handler with irq_lock held.
 * Errors: none.
 * Spec: High Definition Audio Specification 1.0a, stream status.
 * Untrusted input: only the low bits of intsts are used.
 * Locks: irq_lock held by the caller; it neither sleeps nor takes a lock.
 */
unsigned
ace_stream_ack(
	struct ace_stream_pool *pool,
	uint32_t intsts,
	struct ace_stream_events *events);

/*
 * Computes the stream format value.
 *
 * Input: rate in Hz, bits per sample, channels; code is not NULL.
 * Output: on success *code is the format value (0x0011 for 48 kHz, 16 bits,
 * 2 channels).
 * Precondition: none.
 * Errors: ENOTSUP for a combination the controller does not carry.
 * Spec: High Definition Audio Specification 1.0a, stream format.
 * Untrusted input: any values are accepted and refused with ENOTSUP.
 * Locks: none; the function is pure.
 */
int
ace_stream_format_code(
	unsigned rate,
	unsigned bits,
	unsigned channels,
	uint16_t *code);

/*
 * Fills a buffer descriptor list with one entry per fragment.
 *
 * Input: bdl is bdl_size bytes and is not NULL; ring_bus is the bus address of
 * the ring; fragment_bytes and fragments describe it; first_fragment is
 * below fragments.
 * Output: on success entry i holds the address
 * ring_bus + ((first_fragment + i) mod fragments) * fragment_bytes, the
 * length fragment_bytes and the interrupt-on-completion flag.
 * Precondition: none.
 * Errors: EINVAL when first_fragment is not below fragments, the entries do
 * not fit in bdl_size or a size is 0.
 * Spec: High Definition Audio Specification 1.0a, buffer descriptor list.
 * Untrusted input: products are formed in 64 bits and the count is checked
 * against bdl_size before any entry is written.
 * Locks: none; the function is pure.
 */
int
ace_bdl_fill(
	void *bdl,
	size_t bdl_size,
	uint64_t ring_bus,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint32_t first_fragment);

#endif
