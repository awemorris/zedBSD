/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGFX surface, bitmap cache, codec dispatch, and frame pipeline.
 */

#ifndef LIBRDP_GFX_SURFACE_H
#define LIBRDP_GFX_SURFACE_H

#include "rdp.h"

#include <stddef.h>
#include <stdint.h>

struct rdp_clear;
struct rdp_rfx;
struct rdp_gfx;

/*
 * An inclusive-exclusive rectangle in surface or output pixel coordinates.
 */
struct rdp_gfx_rect {
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
};

/*
 * What the pipeline asks of its owner.  Each returns RDP_OK or an error,
 * which ends the connection.
 */
struct rdp_gfx_ops {
	/* Sends one graphics PDU, already with its header. */
	int (*send)(void *user, const uint8_t *data, size_t len);
	/* The output's size was set; its pixels are black. */
	int (*reset)(void *user, uint32_t width, uint32_t height);
	/* Decodes one H.264 picture of a surface into pixels of the surface's size. */
	int (*avc)(void *user, uint16_t surface_id, const uint8_t *data, size_t len,
		   uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
	/* The surface has gone; its H.264 decoder can be closed. */
	void (*avc_release)(void *user, uint16_t surface_id);
	/* A frame has ended; the output holds it.  damaged is its bounding rectangle, or empty. */
	int (*frame)(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride,
		     uint32_t width, uint32_t height, const struct rdp_gfx_rect *damaged);
};

/*
 * Decoders of the bitmap codecs; a NULL entry is an unsupported codec.
 */
struct rdp_gfx_codecs {
	int (*planar)(const uint8_t *data, size_t len, uint32_t width, uint32_t height,
		      uint32_t *pixels, size_t stride);
	int (*clear)(struct rdp_clear *clear, const uint8_t *data, size_t len,
		     uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
	int (*rfx)(struct rdp_rfx *rfx, const uint8_t *data, size_t len,
		   uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
	struct rdp_clear *clear_state;	/* borrowed */
	struct rdp_rfx *rfx_state;	/* borrowed */
};

/* Allocates a graphics pipeline context with the supplied callbacks and codecs. */
struct rdp_gfx *rdp_gfx_new(const struct rdp_gfx_ops *ops,
			    const struct rdp_gfx_codecs *codecs, void *user);

/* Releases a graphics pipeline context, its surfaces, cache, and output buffer. */
void rdp_gfx_free(struct rdp_gfx *gfx);

/* Sends the client's capability advertisement PDU (versions 8.1 and 8.0). */
int rdp_gfx_advertise(struct rdp_gfx *gfx);

/* Feeds one expanded message containing any number of graphics PDUs. */
int rdp_gfx_feed(struct rdp_gfx *gfx, const uint8_t *data, size_t len);

/* Returns the unsupported codec identifier that ended the pipeline, or 0. */
uint32_t rdp_gfx_unsupported_codec(const struct rdp_gfx *gfx);

/* Returns the capability version the server confirmed, or 0. */
uint32_t rdp_gfx_confirmed_version(const struct rdp_gfx *gfx);

/* Returns the command identifier of the last PDU read, or 0. */
uint16_t rdp_gfx_last_command(const struct rdp_gfx *gfx);

/* Adds this pipeline's frames, surfaces and codec counts, and writes its caps and sizes. */
void rdp_gfx_statistics(const struct rdp_gfx *gfx,
			struct rdp_client_statistics *statistics);

#endif
