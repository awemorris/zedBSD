/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The render pass of WebGPU's device layer: beginRenderPass with its color,
 * resolve and depth-stencil attachments, the state commands (viewport,
 * scissor, blend constant, stencil reference), the occlusion queries and end.
 *
 * beginRenderPass checks the attachments and appends a BEGIN_RENDER step
 * whose record keeps them; end appends END_RENDER and hands the record the
 * usage scope of the whole pass, which the backend reads for its barriers.
 * The pass records into the list of commands of its encoder, which also holds
 * the views, the textures they are made of and, once a query begins, the query
 * set.  The pass holds its encoder and its occlusion query set.
 *
 * Only the thread that runs the device timeline touches any of them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_RENDER_PASS_H
#define KEILAND_BROWSER_WEBGPU_RENDER_PASS_H

#include "webgpu/binder.h"
#include "webgpu/encoder.h"
#include "webgpu/pipeline.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"
#include "webgpu/usage.h"

#include <stddef.h>
#include <stdint.h>

/* GPULoadOp after the absent one. */
enum webgpu_load_op {
	WEBGPU_LOAD_NONE,
	WEBGPU_LOAD_LOAD,
	WEBGPU_LOAD_CLEAR
};

/* GPUStoreOp after the absent one. */
enum webgpu_store_op {
	WEBGPU_STORE_NONE,
	WEBGPU_STORE_STORE,
	WEBGPU_STORE_DISCARD
};

/*
 * GPURenderPassColorAttachment as the page gave it.  view and resolve are a
 * view or a texture given directly; a NULL view is an empty place.
 */
struct webgpu_color_attachment {
	struct webgpu_object *view;
	struct webgpu_object *resolve;		/* NULL without a resolveTarget */
	uint32_t slice;				/* depthSlice, when has_slice */
	double clear[4];			/* clearValue: all zeros when not given */
	uint8_t load, store;			/* enum webgpu_load_op, enum webgpu_store_op */
	uint8_t has_slice;
};

/*
 * GPURenderPassDepthStencilAttachment as the page gave it; a NULL view means
 * there is none.  A load or store op that is not given is NONE.
 */
struct webgpu_depth_attachment {
	struct webgpu_object *view;
	float depth;				/* depthClearValue, when has_depth */
	uint32_t stencil;			/* stencilClearValue */
	uint8_t depth_load, depth_store, stencil_load, stencil_store;
	uint8_t depth_read_only, stencil_read_only;
	uint8_t has_depth;
};

/* GPURenderPassDescriptor.  The colors are the caller's and are not kept. */
struct webgpu_render_pass_descriptor {
	const struct webgpu_color_attachment *colors;
	uint32_t color_count;
	struct webgpu_depth_attachment depth;
	struct webgpu_query_set *occlusion;	/* NULL without one */
	uint64_t max_draws;			/* maxDrawCount */
	uint8_t timestamps;			/* timestampWrites was given */
};

/* One checked color attachment of a pass.  Its views are held through the list. */
struct webgpu_pass_color {
	struct webgpu_view *view;		/* NULL: an empty place */
	struct webgpu_view *resolve;		/* NULL without one */
	uint32_t slice;				/* of a 3d view */
	double clear[4];			/* values of the format's kind, when load is CLEAR */
	uint8_t load, store;
};

/* The checked depth-stencil attachment of a pass. */
struct webgpu_pass_depth {
	struct webgpu_view *view;		/* NULL without one */
	float depth;				/* when depth_load is CLEAR */
	uint32_t stencil;			/* the low 8 bits of stencilClearValue */
	uint8_t depth_load, depth_store, stencil_load, stencil_store;	/* NONE for an aspect that is absent or read-only */
	uint8_t depth_read_only, stencil_read_only;
};

/*
 * What a render pass draws into, kept by the list of commands for its
 * BEGIN_RENDER step, which owns it.  The scope is NULL until the pass ends.
 */
struct webgpu_pass_record {
	struct webgpu_pass_color colors[WEBGPU_COLOR_TARGETS_MOST];
	uint32_t color_count;
	struct webgpu_pass_depth depth;
	struct webgpu_query_set *query_set;	/* held through the list once a query of it begins; else NULL */
	struct webgpu_extent size;		/* of every attachment */
	struct webgpu_target_layout targets;
	struct webgpu_scope *scope;		/* of the whole pass, owned */
};

/* A GPURenderPassEncoder. */
struct webgpu_render_pass {
	struct webgpu_recorder recorder;
	struct webgpu_encoder *encoder;			/* held */
	struct webgpu_binder binder;
	struct webgpu_scope *scope;			/* of the whole pass, until end gives it to the record */
	struct webgpu_pass_record *record;		/* of the BEGIN_RENDER step; NULL for a pass that never began */
	struct webgpu_target_layout targets;
	struct webgpu_extent size;
	uint64_t draws, most_draws;
	struct webgpu_query_set *occlusion;		/* held; the list holds it too once a query begins */
	uint8_t *queried;				/* a bit for each query of occlusion that the pass has begun */
	uint32_t query;					/* the one that is open, when querying */
	uint8_t querying;
	uint8_t depth_read_only, stencil_read_only;
};

/* The attachments of beginRenderPass (render-attachment.c). */
int webgpu_pass_attachments(struct webgpu_device *device, struct webgpu_steps *steps, const struct webgpu_render_pass_descriptor *descriptor, struct webgpu_pass_record *record, char *text, size_t room);
int webgpu_pass_scope(const struct webgpu_pass_record *record, struct webgpu_scope **scope);

/* The render pass (render-pass.c). */
void webgpu_render_pass_begin(struct webgpu_encoder *encoder, struct webgpu_render_pass *pass, const struct webgpu_render_pass_descriptor *descriptor, const char *label);
void webgpu_render_pass_set_viewport(struct webgpu_render_pass *pass, float x, float y, float width, float height, float min_depth, float max_depth);
void webgpu_render_pass_set_scissor(struct webgpu_render_pass *pass, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
void webgpu_render_pass_set_blend_constant(struct webgpu_render_pass *pass, const double *color);
void webgpu_render_pass_set_stencil_reference(struct webgpu_render_pass *pass, uint32_t reference);
void webgpu_render_pass_begin_occlusion(struct webgpu_render_pass *pass, uint32_t index);
void webgpu_render_pass_end_occlusion(struct webgpu_render_pass *pass);
void webgpu_render_pass_end(struct webgpu_render_pass *pass);
void webgpu_render_pass_free(struct webgpu_object *object);

#endif
