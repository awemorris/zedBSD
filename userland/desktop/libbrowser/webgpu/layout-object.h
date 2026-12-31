/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bind group layouts and pipeline layouts of WebGPU's device layer:
 * createBindGroupLayout and createPipelineLayout, by the rules of WebGPU, and
 * how two bind group layouts are told to be the same.
 *
 * A bind group layout keeps its entries sorted by binding.  Two layouts that
 * are group-equivalent (the same entries, and made by the same pipeline or by
 * none) get the same shape number from the session, so that comparing them
 * while commands are recorded is comparing two numbers.
 *
 * Only the thread that runs the device timeline touches a layout.
 */

#ifndef KEILAND_BROWSER_WEBGPU_LAYOUT_OBJECT_H
#define KEILAND_BROWSER_WEBGPU_LAYOUT_OBJECT_H

#include "webgpu/device.h"
#include "webgpu/format.h"
#include "webgpu/object.h"
#include "webgpu/texture.h"

#include <stddef.h>
#include <stdint.h>

/* The shader stages a binding is visible to: GPUShaderStage. */
#define WEBGPU_STAGE_VERTEX	0x1U
#define WEBGPU_STAGE_FRAGMENT	0x2U
#define WEBGPU_STAGE_COMPUTE	0x4U

/* Every stage above. */
#define WEBGPU_STAGES		0x7U

/* The most bind groups a pipeline layout holds; a device's maxBindGroups is no larger. */
#define WEBGPU_BIND_GROUPS_MOST	4U

struct webgpu_session;

/* Which member of an entry the page gave; a buffer is one of three by its type. */
enum webgpu_binding_kind {
	WEBGPU_BINDING_NONE,
	WEBGPU_BINDING_UNIFORM,
	WEBGPU_BINDING_STORAGE,
	WEBGPU_BINDING_STORAGE_READ,
	WEBGPU_BINDING_SAMPLER,
	WEBGPU_BINDING_TEXTURE,
	WEBGPU_BINDING_STORAGE_TEXTURE,
	WEBGPU_BINDING_EXTERNAL
};

/* The type of a sampler binding, in the order of the interface GPUSamplerBindingType. */
enum webgpu_sampler_binding {
	WEBGPU_SAMPLER_BINDING_FILTERING,
	WEBGPU_SAMPLER_BINDING_NON_FILTERING,
	WEBGPU_SAMPLER_BINDING_COMPARISON
};

/* How a storage texture is used, in the order of the interface GPUStorageTextureAccess. */
enum webgpu_store_access {
	WEBGPU_ACCESS_WRITE_ONLY,
	WEBGPU_ACCESS_READ_ONLY,
	WEBGPU_ACCESS_READ_WRITE
};

/*
 * One entry of a bind group layout.  The page's side gives every member with
 * the defaults of the interface put in; a layout keeps only those of the kind
 * of the entry, the others zero, so that equal entries are equal bytes.
 */
struct webgpu_layout_entry {
	uint32_t binding, visibility;
	uint8_t kind;			/* enum webgpu_binding_kind */
	uint8_t named;			/* how many kinds the page gave: 1 is right */
	uint8_t dynamic, multisampled;
	uint8_t sampler;		/* enum webgpu_sampler_binding */
	uint8_t sample;			/* enum webgpu_sample_type */
	uint8_t dimension;		/* enum webgpu_view_dimension */
	uint8_t access;			/* enum webgpu_store_access */
	uint32_t format;		/* enum webgpu_format */
	uint64_t least;			/* minBindingSize */
};

/* A GPUBindGroupLayout; its entries are its own copy. */
struct webgpu_group_layout {
	struct webgpu_object object;
	struct webgpu_layout_entry *entries;	/* by binding */
	uint32_t count, dynamic_count;
	uint64_t exclusive;		/* the id of the pipeline whose default layout it is, or 0 */
	uint64_t shape_id;		/* the same for two layouts that are group-equivalent; 0 for an invalid one */
};

/* A GPUPipelineLayout; it holds its group layouts, and NULL stands for a set with no entry. */
struct webgpu_pipeline_layout {
	struct webgpu_object object;
	struct webgpu_group_layout *groups[WEBGPU_BIND_GROUPS_MOST];
	uint32_t count;			/* past the last group that is not NULL */
	uint32_t immediate_size;
};

/* What a page asks of createBindGroupLayout. */
struct webgpu_group_layout_descriptor {
	const struct webgpu_layout_entry *entries;
	uint32_t count;
	const char *label;
};

/* What a page asks of createPipelineLayout; a null layout of the page is NULL. */
struct webgpu_pipeline_layout_descriptor {
	struct webgpu_group_layout *const *groups;
	uint32_t count;
	uint32_t immediate_size;
	const char *label;
};

/* Making and ending the layouts (layout-object.c). */
void webgpu_group_layout_create(struct webgpu_device *device, struct webgpu_group_layout *layout, const struct webgpu_group_layout_descriptor *descriptor);
int webgpu_group_layout_make(struct webgpu_device *device, struct webgpu_group_layout *layout, const struct webgpu_layout_entry *entries, uint32_t count, uint64_t exclusive, char *text, size_t room);
void webgpu_group_layout_free(struct webgpu_object *object);
const struct webgpu_layout_entry *webgpu_layout_find(const struct webgpu_group_layout *layout, uint32_t binding);
void webgpu_pipeline_layout_create(struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const struct webgpu_pipeline_layout_descriptor *descriptor);
int webgpu_pipeline_layout_make(struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const struct webgpu_pipeline_layout_descriptor *descriptor, uint64_t exclusive, char *text, size_t room);
void webgpu_pipeline_layout_free(struct webgpu_object *object);

/* The shape numbers of the group layouts of a session (layout-shape.c). */
void webgpu_layout_shapes_init(struct webgpu_session *session);
void webgpu_layout_shapes_release(struct webgpu_session *session);
int webgpu_layout_shape_take(struct webgpu_session *session, struct webgpu_group_layout *layout);
void webgpu_layout_shape_give(struct webgpu_session *session, struct webgpu_group_layout *layout);

#endif
