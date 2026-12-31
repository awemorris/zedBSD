/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pipelines of WebGPU's device layer: createComputePipeline and its Async
 * form, and getBindGroupLayout.
 *
 * A pipeline keeps the resources its stage uses, the descriptor rows its
 * translation numbered and the workgroup size, not the shader module: the
 * module may go once the pipeline is made.
 *
 * Only the thread that runs the device timeline touches a pipeline.
 */

#ifndef KEILAND_BROWSER_WEBGPU_PIPELINE_H
#define KEILAND_BROWSER_WEBGPU_PIPELINE_H

#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/object.h"
#include "webgpu/set-form.h"
#include "webgpu/stage.h"

#include <stdint.h>

/*
 * A buffer binding the shaders of a pipeline need to be at least so large,
 * because its layout sets no minimum.  A dispatch or a draw checks the group
 * set at group, at the binding's place in it.
 */
struct webgpu_requirement {
	uint32_t group, place;
	uint64_t least;
};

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
	uint8_t automatic;	/* its layout is its own default one */
};

/* Making and ending the pipelines (compute-pipeline.c). */
void webgpu_compute_pipeline_create(struct webgpu_device *device, struct webgpu_compute_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *stage, const char *label, uint64_t promise);
void webgpu_compute_pipeline_free(struct webgpu_object *object);
void webgpu_pipeline_group_layout(struct webgpu_object *pipeline, uint32_t index, struct webgpu_group_layout *layout);

#endif
