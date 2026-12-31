/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running a SPIR-V module on the host's lavapipe: a compute dispatch over the
 * buffers and pictures a test gives, or one draw of a 16 by 16 picture.  The
 * Khronos validation layer is turned on when the host has it, and its messages
 * are counted.
 */

#ifndef BROWSER_WGSL_EMIT_DEVICE_H
#define BROWSER_WGSL_EMIT_DEVICE_H

#include <stddef.h>
#include <stdint.h>

/*
 * One buffer or picture given to a module.  A picture's data holds every level
 * of every layer one after another, tightly packed, level 0 first; a picture
 * of more than one sample is cleared to the first four words of its data.  A
 * 3D picture's layers are its slices, halved at each level; a cube's six
 * layers are its faces in Vulkan's order.
 */
struct emit_resource {
	enum { EMIT_UNIFORM, EMIT_STORAGE, EMIT_TEXTURE, EMIT_STORAGE_TEXTURE } kind;
	uint32_t set;
	uint32_t binding;
	void *data;		/* read before, and written back after for a storage buffer or texture */
	size_t size;
	uint32_t format;	/* pictures: the VkFormat and the shape */
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t levels;
	uint32_t samples;
	uint32_t compare;	/* 0, or VkCompareOp + 1 */
	uint32_t shape;		/* pictures: EMIT_SHAPE_* */
	uint32_t repeat;	/* a texture's sampler repeats it rather than holding it at the edge */
};

/* The shapes of a picture: 2D (an array when it has more than one layer), or one of these. */
#define EMIT_SHAPE_FLAT		0U
#define EMIT_SHAPE_1D		1U
#define EMIT_SHAPE_ARRAY	2U
#define EMIT_SHAPE_3D		3U
#define EMIT_SHAPE_CUBE		4U
#define EMIT_SHAPE_CUBE_ARRAY	5U

/* One attribute of the vertices, tightly packed in a buffer of its own. */
struct emit_input {
	uint32_t location;
	uint32_t format;
	uint32_t stride;
	const void *data;
};

/* One picture of 16 by 16: the words of both modules, what they use, and how to draw. */
struct emit_picture {
	const uint32_t *vertex;
	const uint32_t *fragment;
	size_t vertex_count;
	size_t fragment_count;
	const struct emit_input *inputs;
	struct emit_resource *resources;
	uint32_t input_count;
	uint32_t resource_count;
	uint32_t vertices;
	uint32_t samples;
	uint32_t points;
	uint32_t format;		/* the colour picture's VkFormat; 0 is RGBA8 (one word a pixel), else four words a pixel */
	uint32_t pixels[16 * 16 * 4];	/* written: the first row is the top; RGBA8's first byte is red */
};

/* 1 when lavapipe is there, 0 when not. */
int emit_device_open(void);

/* Lets the device go. */
void emit_device_close(void);

/* Whether the validation layer is on. */
int emit_device_validating(void);

/* How many messages the validation layer gave so far. */
int emit_device_complaints(void);

/* Runs one dispatch: 0, or -1 (the reason is printed). */
int emit_device_compute(const uint32_t *words, size_t count, struct emit_resource *resources, uint32_t resource_count, const uint32_t groups[3]);

/* Draws one picture: 0, or -1 (the reason is printed). */
int emit_device_draw(struct emit_picture *picture);

#endif
