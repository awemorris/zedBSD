/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One programmable stage of a pipeline: whether its entry point, its resources,
 * its samplers and its constants are allowed, its translation into SPIR-V, and
 * the default layout of an "auto" pipeline.  Compute and render pipelines both
 * check their stages here.
 *
 * The functions return 0, EINVAL with a sentence in text for the page's
 * mistake, ENOTSUP with *why for what cannot be done, or ENOMEM.  Only the
 * thread that runs the device timeline calls them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_STAGE_H
#define KEILAND_BROWSER_WEBGPU_STAGE_H

#include "base/base.h"
#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "wgsl/emit.h"
#include "wgsl/validate.h"

#include <stddef.h>
#include <stdint.h>

/* One entry of the constants of a stage: the name's place in the stage's text, and the value. */
struct webgpu_constant {
	uint32_t name, length;
	double value;
};

/*
 * What a page asks of a stage: GPUProgrammableStage.  The entry point's name
 * and the names of the constants are in text; entry_given is 0 when the page
 * named no entry point.
 */
struct webgpu_stage_descriptor {
	struct webgpu_module *module;
	const char *text;
	uint32_t entry, entry_length;
	int entry_given;
	const struct webgpu_constant *constants;
	uint32_t constant_count;
};

/*
 * A stage that passed.  entry and validated point into the module, so they are
 * only good while the module is held; the rest is the stage's own, freed by
 * webgpu_stage_release.
 */
struct webgpu_stage {
	const struct wgsl_entry *entry;
	const struct wgsl_validated *validated;
	struct wb_vector needs;		/* struct webgpu_need, by group and binding */
	struct wb_vector settings;	/* struct wgsl_setting: the page's constants */
	struct wb_vector bindings;	/* struct wgsl_binding: what the translation used */
	struct wgsl_emitted emitted;
};

/*
 * A buffer binding the shaders of a pipeline need to be at least so large,
 * because its layout sets no minimum.  A dispatch or a draw checks the group
 * set at group, at the binding's place in it.
 */
struct webgpu_requirement {
	uint32_t group, place;
	uint64_t least;
};

/* Checking and translating a stage (stage.c). */
int webgpu_stage_check(struct webgpu_device *device, uint32_t stage, const struct webgpu_stage_descriptor *descriptor, const struct webgpu_pipeline_layout *layout, struct webgpu_stage *made, char *text, size_t room);
int webgpu_stage_layout_check(const struct webgpu_stage *made, uint32_t stage, const struct webgpu_pipeline_layout *layout, char *text, size_t room);
int webgpu_stage_translate(struct webgpu_stage *stage, uint32_t flags, const char **why);
void webgpu_stage_release(struct webgpu_stage *stage);
void webgpu_stage_value_shape(const struct wgsl_validated *validated, uint32_t type, uint32_t *scalar, uint32_t *components);
int webgpu_stage_requirements(const struct webgpu_pipeline_layout *layout, const struct webgpu_stage *stages, uint32_t stage_count, struct webgpu_requirement **list, uint32_t *count);

/* The default layout of a pipeline whose layout is "auto" (layout-default.c). */
int webgpu_layout_default(struct webgpu_device *device, uint64_t pipeline, const struct webgpu_stage *stages, const uint32_t *visibilities, uint32_t count, struct webgpu_pipeline_layout **layout, char *text, size_t room);

#endif
