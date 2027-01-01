/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What an entry point of a shader module asks of a pipeline layout: each
 * resource it uses, told in the terms of a bind group layout entry, by group
 * and binding.
 */

#include "webgpu/module.h"

#include "webgpu/format.h"
#include "webgpu/texture.h"
#include "wgsl/type.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What is noted of each node of the module: the entry point uses it, and with a sampler. */
#define WEBGPU_NEED_USED	0x1U
#define WEBGPU_NEED_SAMPLED	0x2U

/*
 * The texel formats of WGSL as WebGPU's formats, by enum wgsl_format.  The
 * 16 bit unorm and snorm formats are none this implementation has, so a
 * pipeline's layout refuses a storage texture of one of them.
 */
static const enum webgpu_format webgpu_need_formats[WGSL_FORMAT_RG11B10UFLOAT + 1] = {
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_RGBA8UNORM,
	WEBGPU_FORMAT_RGBA8SNORM,
	WEBGPU_FORMAT_RGBA8UINT,
	WEBGPU_FORMAT_RGBA8SINT,
	WEBGPU_FORMAT_RGBA16UINT,
	WEBGPU_FORMAT_RGBA16SINT,
	WEBGPU_FORMAT_RGBA16FLOAT,
	WEBGPU_FORMAT_R32UINT,
	WEBGPU_FORMAT_R32SINT,
	WEBGPU_FORMAT_R32FLOAT,
	WEBGPU_FORMAT_RG32UINT,
	WEBGPU_FORMAT_RG32SINT,
	WEBGPU_FORMAT_RG32FLOAT,
	WEBGPU_FORMAT_RGBA32UINT,
	WEBGPU_FORMAT_RGBA32SINT,
	WEBGPU_FORMAT_RGBA32FLOAT,
	WEBGPU_FORMAT_BGRA8UNORM,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_RG8UNORM,
	WEBGPU_FORMAT_RG8SNORM,
	WEBGPU_FORMAT_RG8UINT,
	WEBGPU_FORMAT_RG8SINT,
	WEBGPU_FORMAT_R8UNORM,
	WEBGPU_FORMAT_R8SNORM,
	WEBGPU_FORMAT_R8UINT,
	WEBGPU_FORMAT_R8SINT,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_RG16UINT,
	WEBGPU_FORMAT_RG16SINT,
	WEBGPU_FORMAT_RG16FLOAT,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_R16UINT,
	WEBGPU_FORMAT_R16SINT,
	WEBGPU_FORMAT_R16FLOAT,
	WEBGPU_FORMAT_RGB10A2UNORM,
	WEBGPU_FORMAT_RGB10A2UINT,
	WEBGPU_FORMAT_RG11B10UFLOAT
};

/* The view dimensions of WebGPU, by enum wgsl_dimension. */
static const enum webgpu_view_dimension webgpu_need_dimensions[WGSL_DIMENSION_CUBE_ARRAY + 1] = {
	WEBGPU_VIEW_1D,
	WEBGPU_VIEW_2D,
	WEBGPU_VIEW_2D_ARRAY,
	WEBGPU_VIEW_3D,
	WEBGPU_VIEW_CUBE,
	WEBGPU_VIEW_CUBE_ARRAY
};

static int webgpu_need_mark(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint8_t *marks);
static void webgpu_need_describe(const struct wgsl_checked *checked, uint32_t variable, struct webgpu_need *need);
static void webgpu_need_texture(const struct wgsl_type *store, struct webgpu_need *need);
static uint8_t webgpu_need_scalar(uint32_t component);

/*
 * Adds the resources an entry point of a good module uses, struct webgpu_need,
 * to the vector, by group and then binding: 0 or ENOMEM.
 */
int
webgpu_module_needs(
	const struct webgpu_module *module,
	const struct wgsl_entry *entry,
	struct wb_vector *needs)
{
	const struct wgsl_validated *validated;
	const struct wgsl_resource *resource;
	struct webgpu_need need;
	uint8_t *marks;
	size_t index;
	int status;

	validated = module->validated;
	assert(validated != NULL);

	/* The variables the shader reaches and the textures it samples. */
	marks = calloc(validated->checked->module->node_count, 1U);
	if (marks == NULL)
		return ENOMEM;

	status = webgpu_need_mark(validated, entry, marks);
	if (status != 0) {
		free(marks);
		return status;
	}

	/* The module's resources are in the order of group and binding already. */
	for (index = 0; index < validated->resources.count; index++) {
		resource = wb_vector_at(&validated->resources, index);
		if ((marks[resource->variable] & WEBGPU_NEED_USED) == 0)
			continue;

		memset(&need, 0, sizeof(need));
		need.variable = resource->variable;
		need.group = resource->group;
		need.binding = resource->binding;
		webgpu_need_describe(validated->checked, resource->variable, &need);
		if ((marks[resource->variable] & WEBGPU_NEED_SAMPLED) != 0)
			need.sampled = 1;

		status = wb_vector_push(needs, &need);
		if (status != 0) {
			free(marks);
			return status;
		}
	}

	free(marks);

	/* Succeeded: every resource the entry point uses is listed. */
	return 0;
}

/* Marks the variables an entry point uses, and the textures it uses with a sampler: 0 or ENOMEM. */
static int
webgpu_need_mark(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint8_t *marks)
{
	struct wb_vector declarations;
	const struct wgsl_pair *pairs;
	const uint32_t *nodes;
	uint32_t pair_count;
	uint32_t pair;
	size_t index;
	int status;

	/* The variables and overrides the shader reaches. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wgsl_entry_interface(validated, entry, &declarations);
	if (status != 0) {
		wb_vector_release(&declarations);
		return status;
	}

	nodes = declarations.items;
	for (index = 0; index < declarations.count; index++)
		marks[nodes[index]] |= WEBGPU_NEED_USED;

	wb_vector_release(&declarations);

	/* The textures of the pairs are sampled. */
	pairs = wgsl_entry_pairs(validated, entry, &pair_count);
	for (pair = 0; pair < pair_count; pair++)
		marks[pairs[pair].texture] |= WEBGPU_NEED_SAMPLED;

	/* Succeeded: the marks are made. */
	return 0;
}

/* Fills in what a resource variable asks of a layout, from its type. */
static void
webgpu_need_describe(
	const struct wgsl_checked *checked,
	uint32_t variable,
	struct webgpu_need *need)
{
	const struct wgsl_type *reference;
	const struct wgsl_type *store;

	/* The variable's type is a reference in an address space. */
	reference = wgsl_type_at(&checked->types, checked->node_types[variable]);
	store = wgsl_type_at(&checked->types, reference->element);

	/* A buffer needs the size of what it holds; a runtime-sized array counts one element. */
	if (reference->count == (uint32_t)WGSL_SPACE_UNIFORM) {
		need->kind = WEBGPU_BINDING_UNIFORM;
		need->least = store->size;
		return;
	}

	if (reference->count == (uint32_t)WGSL_SPACE_STORAGE) {
		need->kind = WEBGPU_BINDING_STORAGE;
		if (reference->detail == (uint32_t)WGSL_ACCESS_READ)
			need->kind = WEBGPU_BINDING_STORAGE_READ;

		need->least = store->size;
		return;
	}

	/* The rest are handles. */
	assert(reference->count == (uint32_t)WGSL_SPACE_HANDLE);
	switch (store->kind) {
	case WGSL_TYPE_SAMPLER:
		need->kind = WEBGPU_BINDING_SAMPLER;
		break;
	case WGSL_TYPE_SAMPLER_COMPARISON:
		need->kind = WEBGPU_BINDING_SAMPLER;
		need->comparison = 1;
		break;
	case WGSL_TYPE_TEXTURE_EXTERNAL:
		need->kind = WEBGPU_BINDING_EXTERNAL;
		break;
	default:
		webgpu_need_texture(store, need);
		break;
	}
}

/* Fills in what a sampled, depth or storage texture asks of a layout. */
static void
webgpu_need_texture(
	const struct wgsl_type *store,
	struct webgpu_need *need)
{
	uint32_t dimension;
	uint32_t format;

	/* A storage texture's detail holds the dimension and, above it, the format. */
	dimension = store->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U);
	need->kind = WEBGPU_BINDING_TEXTURE;

	/* A multisampled texture is two-dimensional. */
	switch (store->kind) {
	case WGSL_TYPE_TEXTURE_SAMPLED:
		need->scalar = webgpu_need_scalar(store->element);
		need->dimension = (uint8_t)webgpu_need_dimensions[dimension];
		break;
	case WGSL_TYPE_TEXTURE_MULTISAMPLED:
		need->scalar = webgpu_need_scalar(store->element);
		need->multisampled = 1;
		need->dimension = WEBGPU_VIEW_2D;
		break;
	case WGSL_TYPE_TEXTURE_DEPTH:
		need->depth = 1;
		need->dimension = (uint8_t)webgpu_need_dimensions[dimension];
		break;
	case WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED:
		need->depth = 1;
		need->multisampled = 1;
		need->dimension = WEBGPU_VIEW_2D;
		break;
	default:
		assert(store->kind == WGSL_TYPE_TEXTURE_STORAGE);
		format = store->detail >> WGSL_TEXTURE_FORMAT_SHIFT;
		assert(format > (uint32_t)WGSL_FORMAT_NONE);
		assert(format <= (uint32_t)WGSL_FORMAT_RG11B10UFLOAT);
		need->kind = WEBGPU_BINDING_STORAGE_TEXTURE;
		need->format = (uint32_t)webgpu_need_formats[format];
		need->dimension = (uint8_t)webgpu_need_dimensions[dimension];

		/* The access of the texel is the type's count. */
		need->access = WEBGPU_ACCESS_WRITE_ONLY;
		if (store->count == (uint32_t)WGSL_ACCESS_READ)
			need->access = WEBGPU_ACCESS_READ_ONLY;
		else if (store->count == (uint32_t)WGSL_ACCESS_READ_WRITE)
			need->access = WEBGPU_ACCESS_READ_WRITE;

		break;
	}
}

/* The kind of value a shader reads from a texture of a component type. */
static uint8_t
webgpu_need_scalar(
	uint32_t component)
{
	/* A sample is a number of 32 bits. */
	if (component == (uint32_t)WGSL_TYPE_I32)
		return WEBGPU_SAMPLE_SINT;
	if (component == (uint32_t)WGSL_TYPE_U32)
		return WEBGPU_SAMPLE_UINT;

	/* The rest are floats. */
	return WEBGPU_SAMPLE_FLOAT;
}
