/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bind groups that are set in a pass or a bundle of WebGPU's device layer
 * (setBindGroup and setImmediates, and whether the groups set fit a pipeline),
 * and the compute pass.
 *
 * A pass records into the list of commands of its encoder, which also holds
 * the pipeline, the groups and the textures and buffers they are made of.  The
 * pass holds its encoder.
 *
 * Only the thread that runs the device timeline touches any of them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_BINDER_H
#define KEILAND_BROWSER_WEBGPU_BINDER_H

#include "webgpu/encoder.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/pipeline.h"
#include "webgpu/usage.h"

#include <stdint.h>

/*
 * The groups set in a pass or a bundle.  A group that passed the rules of a
 * pipeline is not looked at again while neither changes.
 */
struct webgpu_binder {
	struct webgpu_group *groups[WEBGPU_BIND_GROUPS_MOST];	/* held through the list of what the commands use */
	uint32_t offsets[WEBGPU_BIND_GROUPS_MOST];		/* where each group's dynamic offsets begin in the words of the list */
	uint64_t checked;					/* the pipeline that these groups passed with, or 0: cleared when a group changes */
};

/* A GPUComputePassEncoder. */
struct webgpu_compute_pass {
	struct webgpu_recorder recorder;
	struct webgpu_encoder *encoder;			/* held */
	struct webgpu_compute_pipeline *pipeline;	/* held through the list of the encoder */
	struct webgpu_binder binder;
	struct webgpu_scope *scope;			/* of one dispatch; made at the first one */
};

/* The groups of a pass or a bundle (binder.c). */
int webgpu_binder_set(struct webgpu_binder *binder, struct webgpu_recorder *recorder, struct webgpu_steps *steps, uint32_t index, struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
int webgpu_binder_check(struct webgpu_binder *binder, struct webgpu_recorder *recorder, const struct webgpu_steps *steps, const struct webgpu_pipeline_layout *layout, const struct webgpu_requirement *requirements, uint32_t count, uint64_t pipeline);
void webgpu_binder_immediates(struct webgpu_recorder *recorder, uint32_t offset, uint64_t size);

/* The compute pass (compute-pass.c). */
void webgpu_compute_pass_begin(struct webgpu_encoder *encoder, struct webgpu_compute_pass *pass, const char *label, int timestamps);
void webgpu_compute_pass_set_pipeline(struct webgpu_compute_pass *pass, struct webgpu_compute_pipeline *pipeline);
void webgpu_compute_pass_dispatch(struct webgpu_compute_pass *pass, uint32_t x, uint32_t y, uint32_t z);
void webgpu_compute_pass_dispatch_indirect(struct webgpu_compute_pass *pass, struct webgpu_buffer *indirect, uint64_t offset);
void webgpu_compute_pass_end(struct webgpu_compute_pass *pass);
void webgpu_compute_pass_free(struct webgpu_object *object);

#endif
