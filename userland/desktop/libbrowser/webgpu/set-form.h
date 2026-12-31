/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shape of a pipeline's descriptors: where each resource its stages use
 * goes among the sets and bindings the GPU binds.
 *
 * A buffer, a storage texture and a texture used without a sampler go in the
 * set of their bind group.  A texture used with a sampler is bound together
 * with it, in the set of the higher of the two groups, so that changing the
 * lower one is the only reason to make that set again.  The bindings of a set
 * are numbered from 0 by (the variable's binding, its group, the sampler's
 * group, the sampler's binding).
 *
 * Two pipelines whose stages ask the same of the bind groups share one shape
 * per device.  Nothing here knows about Vulkan: the backend keeps what it
 * makes of a shape in native, and release frees it when the shape goes.
 *
 * Only the thread that runs the device timeline touches a shape.
 */

#ifndef KEILAND_BROWSER_WEBGPU_SET_FORM_H
#define KEILAND_BROWSER_WEBGPU_SET_FORM_H

#include "base/base.h"
#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/stage.h"

#include <stdint.h>

/* The most sets a shape has: one for each bind group. */
#define WEBGPU_FORM_SETS	WEBGPU_BIND_GROUPS_MOST

/* One descriptor of a shape. */
struct webgpu_form_entry {
	uint8_t set, group, sampler_group, dynamic;
	uint32_t binding;			/* in the set */
	uint32_t place, sampler_place;		/* in the layouts' sorted entries; sampler_place UINT32_MAX: no sampler */
	uint32_t offset_from;			/* dynamic: its place among the group's dynamic offsets */
	uint32_t stages;			/* WEBGPU_STAGE_ bits of the stages that use it */
	struct webgpu_layout_entry entry;	/* a copy: a shape outlives the layout it was made from */
};

/* The shape; its entries are ordered by set and then binding. */
struct webgpu_form {
	uint64_t id;				/* never used again in the session */
	uint64_t hash;				/* of what tells two shapes apart */
	uint32_t uses;				/* the pipelines that have it */
	struct wb_vector entries;		/* struct webgpu_form_entry */
	uint32_t first[WEBGPU_FORM_SETS + 1U];	/* where each set's entries begin */
	uint8_t sees[WEBGPU_FORM_SETS];		/* the groups lower than g that set g looks into, as bits */
	void *native;				/* the backend's */
	void (*release)(void *native);		/* frees native; NULL when there is nothing */
};

/* Numbers the bindings of the stages and finds or makes their shape: 0 or ENOMEM (set-form.c). */
int webgpu_form_make(struct webgpu_device *device, const struct webgpu_pipeline_layout *layout, struct webgpu_stage *stages, uint32_t count, struct webgpu_form **form);
void webgpu_form_drop(struct webgpu_device *device, struct webgpu_form *form);

/*
 * The dynamic offsets of one set in the order of its bindings, out of those of
 * its bind group; gives how many were put in out.
 */
uint32_t webgpu_run_offsets(const struct webgpu_form *form, uint32_t set, const uint32_t *offsets, uint32_t *out);

#endif
