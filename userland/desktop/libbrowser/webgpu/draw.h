/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing commands of WebGPU's device layer, which a render pass and a
 * render bundle encoder share: setPipeline, the index and vertex buffers,
 * setBindGroup and the four draws; and the render bundles: the encoder,
 * finish and executeBundles.
 *
 * Each command is checked here and recorded as a step of a list.  A step that
 * sets state is recorded only when the state changes, and a draw of no vertex
 * or no instance records no step.  A bundle's list sets all the state it draws
 * with; the backend starts each executed bundle with nothing set and leaves
 * nothing set after it.
 *
 * Only the thread that runs the device timeline touches any of them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_DRAW_H
#define KEILAND_BROWSER_WEBGPU_DRAW_H

#include "webgpu/binder.h"
#include "webgpu/buffer.h"
#include "webgpu/encoder.h"
#include "webgpu/group.h"
#include "webgpu/pipeline.h"
#include "webgpu/usage.h"

#include <stdint.h>

struct webgpu_render_pass;

/* The most vertex buffer slots, which maxVertexBuffers is. */
#define WEBGPU_VERTEX_SLOTS_MOST	8U

/* A part of a buffer bound for draws; buffer is NULL when nothing is bound. */
struct webgpu_buffer_part {
	struct webgpu_buffer *buffer;		/* held through the list */
	uint64_t offset, size;
};

/* What a render pass or a render bundle encoder draws with. */
struct webgpu_drawer {
	struct webgpu_recorder *recorder;		/* of the pass or the bundle encoder */
	struct webgpu_steps *steps;			/* the list the steps go to */
	struct webgpu_scope *scope;			/* of the whole pass or bundle */
	struct webgpu_binder binder;
	const struct webgpu_target_layout *targets;	/* of the pass or the bundle */
	uint8_t depth_read_only, stencil_read_only;
	struct webgpu_render_pipeline *pipeline;	/* held through the list; NULL before setPipeline */
	struct webgpu_buffer_part vertices[WEBGPU_VERTEX_SLOTS_MOST];
	struct webgpu_buffer_part indices;
	uint8_t index_wide;				/* the indices are 32 bits */
	uint64_t draws;					/* drawCount */
};

/* GPURenderBundleEncoderDescriptor.  The formats are the caller's and are not kept. */
struct webgpu_bundle_descriptor {
	const uint32_t *formats;		/* colorFormats: enum webgpu_format, WEBGPU_FORMAT_NONE for a null */
	uint32_t format_count;
	uint32_t depth;				/* depthStencilFormat, or WEBGPU_FORMAT_NONE */
	uint32_t samples;			/* sampleCount */
	uint8_t depth_read_only, stencil_read_only;
};

/* A GPURenderBundleEncoder. */
struct webgpu_bundle_encoder {
	struct webgpu_recorder recorder;
	struct webgpu_drawer drawer;
	struct webgpu_steps steps;
	struct webgpu_target_layout targets;
};

/* A GPURenderBundle: the list and the scope that finish took from its encoder. */
struct webgpu_bundle {
	struct webgpu_object object;
	struct webgpu_steps steps;
	struct webgpu_scope *scope;
	struct webgpu_target_layout targets;
	uint8_t depth_read_only, stencil_read_only;
	uint64_t draws;
};

/* The drawer and its commands (draw.c). */
void webgpu_drawer_init(struct webgpu_drawer *drawer, struct webgpu_recorder *recorder, struct webgpu_steps *steps, const struct webgpu_target_layout *targets);
struct webgpu_drawer *webgpu_drawer_of(struct webgpu_recorder *recorder);
void webgpu_drawer_clear(struct webgpu_drawer *drawer);
void webgpu_draw_set_pipeline(struct webgpu_drawer *drawer, struct webgpu_render_pipeline *pipeline);
void webgpu_draw_set_index_buffer(struct webgpu_drawer *drawer, struct webgpu_buffer *buffer, enum webgpu_index_format format, uint64_t offset, int has_size, uint64_t size);
void webgpu_draw_set_vertex_buffer(struct webgpu_drawer *drawer, uint32_t slot, struct webgpu_buffer *buffer, uint64_t offset, int has_size, uint64_t size);
void webgpu_draw_set_bind_group(struct webgpu_drawer *drawer, uint32_t index, struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
void webgpu_draw(struct webgpu_drawer *drawer, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance);
void webgpu_draw_indexed(struct webgpu_drawer *drawer, uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
void webgpu_draw_indirect(struct webgpu_drawer *drawer, struct webgpu_buffer *indirect, uint64_t offset);
void webgpu_draw_indexed_indirect(struct webgpu_drawer *drawer, struct webgpu_buffer *indirect, uint64_t offset);

/* The render bundles (bundle.c). */
void webgpu_bundle_encoder_create(struct webgpu_device *device, struct webgpu_bundle_encoder *encoder, const struct webgpu_bundle_descriptor *descriptor, const char *label);
void webgpu_bundle_finish(struct webgpu_bundle_encoder *encoder, struct webgpu_bundle *bundle, const char *label);
void webgpu_render_pass_execute_bundles(struct webgpu_render_pass *pass, struct webgpu_bundle *const *bundles, uint32_t count);
void webgpu_bundle_encoder_free(struct webgpu_object *object);
void webgpu_bundle_free(struct webgpu_object *object);

#endif
