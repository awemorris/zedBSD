/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DMA streams of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-stream.h"

/*
 * Initialises the stream pool.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_pool_init(
	struct ace_stream_pool *pool,
	const struct drv_ace_io *io,
	uint16_t gcap,
	struct drv_dma_device *dma)
{
	(void)pool;
	(void)io;
	(void)gcap;
	(void)dma;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Takes the stream of a direction and its descriptor list memory.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_get(
	struct ace_stream_pool *pool,
	int capture,
	struct ace_stream **stream)
{
	(void)pool;
	(void)capture;
	(void)stream;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Returns a stream and frees its descriptor list memory.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_stream_put(
	struct ace_stream_pool *pool,
	struct ace_stream *stream)
{
	(void)pool;
	(void)stream;
}

/*
 * Sets up a stream to play or record a ring.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_prepare(
	struct ace_stream *stream,
	const struct drv_dma_buffer *ring,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint16_t format_code,
	uint32_t first_fragment)
{
	(void)stream;
	(void)ring;
	(void)fragment_bytes;
	(void)fragments;
	(void)format_code;
	(void)first_fragment;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Starts the DMA.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_start(
	struct ace_stream *stream)
{
	(void)stream;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Freezes the position word without touching the hardware.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_stream_freeze(
	struct ace_stream *stream,
	uint32_t fragment)
{
	(void)stream;
	(void)fragment;
}

/*
 * Stops the DMA after freezing the position.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_stop(
	struct ace_stream *stream,
	uint32_t freeze_fragment)
{
	(void)stream;
	(void)freeze_fragment;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads the stream position for the audio framework.
 *
 * The function has no implementation yet and does nothing.
 */
uint32_t
ace_stream_position(
	const struct ace_stream *stream)
{
	(void)stream;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Reads the link position of a stream for diagnostics.
 *
 * The function has no implementation yet and does nothing.
 */
uint32_t
ace_stream_lpib(
	const struct ace_stream *stream)
{
	(void)stream;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Acknowledges the stream status bits of one interrupt.
 *
 * The function has no implementation yet and does nothing.
 */
unsigned
ace_stream_ack(
	struct ace_stream_pool *pool,
	uint32_t intsts,
	struct ace_stream_events *events)
{
	(void)pool;
	(void)intsts;
	(void)events;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Computes the stream format value.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_stream_format_code(
	unsigned rate,
	unsigned bits,
	unsigned channels,
	uint16_t *code)
{
	(void)rate;
	(void)bits;
	(void)channels;
	(void)code;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Fills a buffer descriptor list with one entry per fragment.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_bdl_fill(
	void *bdl,
	size_t bdl_size,
	uint64_t ring_bus,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint32_t first_fragment)
{
	(void)bdl;
	(void)bdl_size;
	(void)ring_bus;
	(void)fragment_bytes;
	(void)fragments;
	(void)first_fragment;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
