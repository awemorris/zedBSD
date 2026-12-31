/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pipelines of WebGPU's device layer: createComputePipeline,
 * createRenderPipeline and their Async forms, and getBindGroupLayout.
 *
 * A pipeline keeps the resources its stages use and the descriptor rows their
 * translation numbered, a compute pipeline its workgroup size and a render
 * pipeline its state and the shape of its attachments; not the shader modules,
 * which may go once the pipeline is made.
 *
 * The values of the page's enums are numbers from 0 in the order of the
 * interface; where an enum may be absent, the number 0 says so.
 *
 * Only the thread that runs the device timeline touches a pipeline.
 */

#ifndef KEILAND_BROWSER_WEBGPU_PIPELINE_H
#define KEILAND_BROWSER_WEBGPU_PIPELINE_H

#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/object.h"
#include "webgpu/sampler.h"
#include "webgpu/set-form.h"
#include "webgpu/stage.h"
#include "webgpu/vertex.h"

#include <stdint.h>

/*
 * A GPUComputePipeline.  It holds its layout.  The backend reads the stage's
 * words while it makes the pipeline; after that they are freed, entry and
 * validated are NULL and only needs, bindings, size and shared stay.
 */
struct webgpu_compute_pipeline {
	struct webgpu_object object;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_stage stage;
	struct webgpu_requirement *requirements;	/* by group and place */
	uint32_t requirement_count;
	struct webgpu_form *form;	/* the shape of its descriptors; NULL until it is made */
	struct webgpu_form *form;	/* the shape of its descriptors; NULL until it is made */
	struct webgpu_requirement *requirements;	/* by group and place */
	uint32_t requirement_count;
	uint8_t automatic;	/* its layout is its own default one */
};

/* The most color targets of a render pipeline, whatever the device's limit is. */
#define WEBGPU_COLOR_TARGETS_MOST	8U

/* GPUPrimitiveTopology. */
enum webgpu_topology {
	WEBGPU_TOPOLOGY_POINT_LIST,
	WEBGPU_TOPOLOGY_LINE_LIST,
	WEBGPU_TOPOLOGY_LINE_STRIP,
	WEBGPU_TOPOLOGY_TRIANGLE_LIST,
	WEBGPU_TOPOLOGY_TRIANGLE_STRIP
};

/* GPUIndexFormat after the absent one. */
enum webgpu_index_format {
	WEBGPU_INDEX_NONE,
	WEBGPU_INDEX_UINT16,
	WEBGPU_INDEX_UINT32
};

/* GPUFrontFace. */
enum webgpu_front_face {
	WEBGPU_FRONT_CCW,
	WEBGPU_FRONT_CW
};

/* GPUCullMode. */
enum webgpu_cull_mode {
	WEBGPU_CULL_NONE,
	WEBGPU_CULL_FRONT,
	WEBGPU_CULL_BACK
};

/* GPUStencilOperation. */
enum webgpu_stencil_operation {
	WEBGPU_STENCIL_KEEP,
	WEBGPU_STENCIL_ZERO,
	WEBGPU_STENCIL_REPLACE,
	WEBGPU_STENCIL_INVERT,
	WEBGPU_STENCIL_INCREMENT_CLAMP,
	WEBGPU_STENCIL_DECREMENT_CLAMP,
	WEBGPU_STENCIL_INCREMENT_WRAP,
	WEBGPU_STENCIL_DECREMENT_WRAP
};

/* GPUBlendOperation. */
enum webgpu_blend_operation {
	WEBGPU_BLEND_ADD,
	WEBGPU_BLEND_SUBTRACT,
	WEBGPU_BLEND_REVERSE_SUBTRACT,
	WEBGPU_BLEND_MIN,
	WEBGPU_BLEND_MAX
};

/* GPUBlendFactor. */
enum webgpu_blend_factor {
	WEBGPU_FACTOR_ZERO,
	WEBGPU_FACTOR_ONE,
	WEBGPU_FACTOR_SRC,
	WEBGPU_FACTOR_ONE_MINUS_SRC,
	WEBGPU_FACTOR_SRC_ALPHA,
	WEBGPU_FACTOR_ONE_MINUS_SRC_ALPHA,
	WEBGPU_FACTOR_DST,
	WEBGPU_FACTOR_ONE_MINUS_DST,
	WEBGPU_FACTOR_DST_ALPHA,
	WEBGPU_FACTOR_ONE_MINUS_DST_ALPHA,
	WEBGPU_FACTOR_SRC_ALPHA_SATURATED,
	WEBGPU_FACTOR_CONSTANT,
	WEBGPU_FACTOR_ONE_MINUS_CONSTANT,
	WEBGPU_FACTOR_SRC1,
	WEBGPU_FACTOR_ONE_MINUS_SRC1,
	WEBGPU_FACTOR_SRC1_ALPHA,
	WEBGPU_FACTOR_ONE_MINUS_SRC1_ALPHA
};

/* GPUStencilFaceState, the defaults put in. */
struct webgpu_stencil_face {
	enum webgpu_compare compare;
	enum webgpu_stencil_operation fail, depth_fail, pass;
};

/* GPUDepthStencilState.  format WEBGPU_FORMAT_NONE means the pipeline has none. */
struct webgpu_depth_stencil {
	uint32_t format;		/* enum webgpu_format */
	uint8_t write_given, write;	/* depthWriteEnabled */
	enum webgpu_compare compare;	/* depthCompare; NONE when not given */
	struct webgpu_stencil_face front, back;
	uint32_t read_mask, write_mask;	/* of the stencil */
	int32_t bias;
	float bias_slope, bias_clamp;
};

/* GPUBlendComponent. */
struct webgpu_blend_component {
	enum webgpu_blend_operation operation;
	enum webgpu_blend_factor source, destination;
};

/* GPUColorTargetState.  format WEBGPU_FORMAT_NONE is a null target. */
struct webgpu_color_target {
	uint32_t format;		/* enum webgpu_format */
	uint32_t write_mask;
	uint8_t blend_given;
	struct webgpu_blend_component color, alpha;
};

/*
 * The state of GPURenderPipelineDescriptor but for its layout and its stages,
 * flat: a buffer's attributes are a run of the one list.  target_count is the
 * page's, which may be past the most; only the first most are in targets.
 */
struct webgpu_render_descriptor {
	const struct webgpu_vertex_buffer *buffers;
	const struct webgpu_vertex_attribute *attributes;
	uint32_t buffer_count, attribute_count;
	enum webgpu_topology topology;
	enum webgpu_index_format strip_index;
	enum webgpu_front_face front_face;
	enum webgpu_cull_mode cull_mode;
	uint8_t unclipped_depth;
	struct webgpu_depth_stencil depth;
	uint32_t sample_count, sample_mask;
	uint8_t alpha_to_coverage;
	uint8_t fragment_given;
	uint32_t target_count;
	struct webgpu_color_target targets[WEBGPU_COLOR_TARGETS_MOST];
};

/*
 * What a render pipeline draws into, or a pass or bundle has: the color
 * formats without the nulls at the end, the depth-stencil format and the
 * number of samples.
 */
struct webgpu_target_layout {
	uint32_t formats[WEBGPU_COLOR_TARGETS_MOST];	/* enum webgpu_format */
	uint32_t count, depth, samples;
};

/*
 * A GPURenderPipeline.  It holds its layout and its copy of the descriptor,
 * NULL when it is invalid.  The backend reads the stages' words while it makes
 * the pipeline; after that they are freed as for a compute pipeline.
 */
struct webgpu_render_pipeline {
	struct webgpu_object object;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_stage stages[2];		/* vertex, fragment */
	struct webgpu_target_layout targets;
	struct webgpu_requirement *requirements;
	uint32_t requirement_count;
	uint8_t writes_depth, writes_stencil;
	uint8_t automatic;			/* its layout is its own default one */
	struct webgpu_render_descriptor *descriptor;
};

/* What every pipeline does, and compute pipelines (compute-pipeline.c). */
void webgpu_compute_pipeline_create(struct webgpu_device *device, struct webgpu_compute_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *stage, const char *label, uint64_t promise);
void webgpu_compute_pipeline_free(struct webgpu_object *object);
void webgpu_pipeline_group_layout(struct webgpu_object *pipeline, uint32_t index, struct webgpu_group_layout *layout);
void webgpu_pipeline_finish(struct webgpu_object *pipeline, int error, const char *text, const char *why, uint64_t promise);

/* Making and ending render pipelines (render-pipeline.c). */
void webgpu_render_pipeline_create(struct webgpu_device *device, struct webgpu_render_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *vertex, const struct webgpu_stage_descriptor *fragment, const struct webgpu_render_descriptor *descriptor, const char *label, uint64_t promise);
void webgpu_render_pipeline_free(struct webgpu_object *object);

/* The checks of the attachments and their shapes (target.c). */
int webgpu_target_check(const struct webgpu_device *device, const struct webgpu_render_descriptor *descriptor, const struct webgpu_stage *fragment, char *text, size_t room);
int webgpu_depth_check(const struct webgpu_device *device, const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
void webgpu_target_layout_make(const struct webgpu_render_descriptor *descriptor, struct webgpu_target_layout *layout);
int webgpu_target_layout_equal(const struct webgpu_target_layout *first, const struct webgpu_target_layout *second);
uint64_t webgpu_target_cost(uint64_t total, uint32_t format);

#endif
