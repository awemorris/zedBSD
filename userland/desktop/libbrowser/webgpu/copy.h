/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of WebGPU that name a texture: between a buffer and a texture,
 * between textures, the queue's writeTexture, and resolveQuerySet.
 *
 * A place in a texture names one aspect or, between textures, all of them; the
 * check of a copy puts the aspects it means into the place, so that the work
 * below does not read the page's word again.  The layout of a buffer or of the
 * page's bytes has no step left out once it has passed.
 */

#ifndef KEILAND_BROWSER_WEBGPU_COPY_H
#define KEILAND_BROWSER_WEBGPU_COPY_H

#include "webgpu/texture.h"

#include <stddef.h>
#include <stdint.h>

struct webgpu_buffer;
struct webgpu_device;
struct webgpu_encoder;
struct webgpu_query_set;
struct webgpu_texture;

/* A place in one level of a texture. */
struct webgpu_texture_place {
	struct webgpu_texture *texture;
	uint32_t level;
	struct webgpu_extent origin;
	enum webgpu_aspect aspect;	/* as the page names it */
	uint32_t aspects;		/* the WEBGPU_ASPECT bits it means; the check puts them in */
};

/* A place in a buffer and how the bytes lie from there. */
struct webgpu_buffer_place {
	struct webgpu_buffer *buffer;
	struct webgpu_layout layout;
};

/* What a page asks of writeTexture; bytes is how many the page's data has. */
struct webgpu_texture_write {
	struct webgpu_texture_place target;
	struct webgpu_layout layout;
	struct webgpu_extent size;
	uint64_t bytes;
};

/* The rules of a copy between a texture and linear memory (copy-texture.c). */
int webgpu_texel_check(const struct webgpu_device *device, struct webgpu_texture_place *texture, struct webgpu_layout *layout, const struct webgpu_extent *size, uint64_t available, uint32_t usage, int aligned, char *text, size_t room);

/* The copies an encoder records (copy-texture.c). */
void webgpu_encoder_copy_buffer_to_texture(struct webgpu_encoder *encoder, const struct webgpu_buffer_place *source, const struct webgpu_texture_place *target, const struct webgpu_extent *size);
void webgpu_encoder_copy_texture_to_buffer(struct webgpu_encoder *encoder, const struct webgpu_texture_place *source, const struct webgpu_buffer_place *target, const struct webgpu_extent *size);
void webgpu_encoder_copy_texture(struct webgpu_encoder *encoder, const struct webgpu_texture_place *source, const struct webgpu_texture_place *target, const struct webgpu_extent *size);

/* The queue's writeTexture (write-texture.c). */
void webgpu_queue_write_texture(struct webgpu_device *device, const struct webgpu_texture_write *write, const void *bytes);

/* resolveQuerySet (copy-query.c). */
void webgpu_encoder_resolve_queries(struct webgpu_encoder *encoder, struct webgpu_query_set *query_set, uint32_t first, uint32_t count, struct webgpu_buffer *target, uint64_t offset);

#endif
