/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the bind groups of WebGPU's device layer: what
 * createBindGroup makes and refuses for each kind of binding, the order and
 * the dynamic offsets of a group, its holds, what it uses in a scope, and the
 * failures of memory and of the backend.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/buffer.h"
#include "webgpu/command.h"
#include "webgpu/group.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"
#include "webgpu/usage.h"

#include <errno.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	1000

/* 2^53, the largest number a page can give as an offset or size. */
#define PAGE_MOST	(UINT64_C(1) << 53)

/* A size left out. */
#define REST		UINT64_MAX

/* The uses of a texture by short names. */
#define COPY_DST	WEBGPU_TEXTURE_COPY_DST
#define BINDING		WEBGPU_TEXTURE_TEXTURE_BINDING
#define STORE		WEBGPU_TEXTURE_STORAGE_BINDING
#define RENDER		WEBGPU_TEXTURE_RENDER_ATTACHMENT

/* The sample types a view can be bound as, as bits of the expected table. */
#define AS_FLOAT	0x01U
#define AS_UNFILTERABLE	0x02U
#define AS_DEPTH	0x04U
#define AS_SINT		0x08U
#define AS_UINT		0x10U
#define AS_FILTERED	(AS_FLOAT | AS_UNFILTERABLE)
#define AS_DEPTHS	(AS_DEPTH | AS_UNFILTERABLE)

/* How many sample types there are. */
#define SAMPLE_TYPES	5U

/*
 * A format, the aspect of it that is viewed, and the sample types WebGPU's
 * tables of formats give that view.
 */
struct format_case {
	enum webgpu_format format;
	enum webgpu_aspect aspect;
	uint32_t fits;
};

/* A range of a buffer bound to a uniform or storage binding, and whether it is allowed. */
struct range_case {
	const char *label;
	uint64_t offset, size;
	int allowed;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

/* The table of WebGPU's formats, by hand from the specification. */
static const struct format_case format_cases[] = {
	{WEBGPU_FORMAT_R8UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_R8SNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_R8UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_R8SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RG8UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RG8SNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RG8UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RG8SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RGBA8UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RGBA8SNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RGBA8UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RGBA8SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BGRA8UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_R16UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_R16SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_R16FLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RG16UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RG16SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RG16FLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RGBA16UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RGBA16SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RGBA16FLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_R32UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_R32SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_R32FLOAT, WEBGPU_ASPECT_ALL, AS_UNFILTERABLE},
	{WEBGPU_FORMAT_RG32UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RG32SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RG32FLOAT, WEBGPU_ASPECT_ALL, AS_UNFILTERABLE},
	{WEBGPU_FORMAT_RGBA32UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RGBA32SINT, WEBGPU_ASPECT_ALL, AS_SINT},
	{WEBGPU_FORMAT_RGBA32FLOAT, WEBGPU_ASPECT_ALL, AS_UNFILTERABLE},
	{WEBGPU_FORMAT_RGB10A2UINT, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_RGB10A2UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RG11B10UFLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_RGB9E5UFLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_ALL, AS_UINT},
	{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, AS_UINT},
	{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_ALL, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_DEPTH_ONLY, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH32FLOAT, WEBGPU_ASPECT_ALL, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH24PLUS, WEBGPU_ASPECT_ALL, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_ALL, 0},
	{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_DEPTH_ONLY, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, AS_UINT},
	{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_ALL, 0},
	{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_DEPTH_ONLY, AS_DEPTHS},
	{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, AS_UINT},
	{WEBGPU_FORMAT_BC1_RGBA_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC1_RGBA_UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC2_RGBA_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC2_RGBA_UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC3_RGBA_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC3_RGBA_UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC4_R_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC4_R_SNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC5_RG_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC5_RG_SNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC6H_RGB_UFLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC6H_RGB_FLOAT, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC7_RGBA_UNORM, WEBGPU_ASPECT_ALL, AS_FILTERED},
	{WEBGPU_FORMAT_BC7_RGBA_UNORM_SRGB, WEBGPU_ASPECT_ALL, AS_FILTERED}
};

/* Ranges of a buffer of 1024 bytes for a uniform binding that asks for at least 16. */
static const struct range_case uniform_ranges[] = {
	{"the whole buffer", 0, REST, 1},
	{"the rest after an offset", 768, REST, 1},
	{"the end exactly", 256, 768, 1},
	{"one byte past the end", 256, 769, 0},
	{"the last bytes", 768, 256, 1},
	{"nothing left", 1024, REST, 0},
	{"an offset past the end", 1280, REST, 0},
	{"an offset past the end with a size", 1280, 16, 0},
	{"no bytes", 0, 0, 0},
	{"minBindingSize exactly", 0, 16, 1},
	{"one byte under minBindingSize", 0, 15, 0},
	{"an unaligned offset", 128, 256, 0},
	{"a size not a multiple of 4", 0, 18, 1},
	{"a size of 2^53", 0, PAGE_MOST, 0},
	{"an offset of 2^53", PAGE_MOST, REST, 0}
};

/* Ranges of a buffer of 1024 bytes for a storage binding with no minBindingSize. */
static const struct range_case storage_ranges[] = {
	{"the whole buffer", 0, REST, 1},
	{"four bytes", 0, 4, 1},
	{"a multiple of 4", 0, 20, 1},
	{"not a multiple of 4", 0, 18, 0},
	{"an unaligned offset", 128, 256, 0},
	{"an aligned offset", 256, 512, 1},
	{"past the end", 256, 772, 0}
};

static struct webgpu_device *open_device(uint32_t features, int compatibility, uint64_t token);
static void release(void *object);
static struct webgpu_layout_entry entry_of(uint32_t binding, enum webgpu_binding_kind kind);
static struct webgpu_layout_entry texture_of(uint32_t binding, enum webgpu_sample_type sample, enum webgpu_view_dimension dimension, int multisampled);
static struct webgpu_layout_entry storage_of(uint32_t binding, enum webgpu_store_access access, enum webgpu_format format, enum webgpu_view_dimension dimension);
static struct webgpu_group_layout *make_layout(struct webgpu_device *device, const struct webgpu_layout_entry *entries, uint32_t count);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage);
static struct webgpu_sampler *make_sampler(struct webgpu_device *device, enum webgpu_filter filter, enum webgpu_compare compare);
static struct webgpu_texture *make_texture(struct webgpu_device *device, enum webgpu_format format, uint32_t layers, uint32_t samples, uint32_t usage);
static struct webgpu_texture *make_texture_of(struct webgpu_device *device, const struct webgpu_texture_descriptor *descriptor);
static struct webgpu_view *make_view(struct webgpu_texture *texture, enum webgpu_view_dimension dimension, enum webgpu_aspect aspect, uint32_t base_layer, uint32_t layers);
static struct webgpu_group *make_group(struct webgpu_device *device, struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, uint32_t count);
static struct webgpu_binding_value value_of(uint32_t binding, void *resource);
static void expect_group(const char *label, struct webgpu_device *device, struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, uint32_t count, int allowed);
static void expect_one(const char *label, struct webgpu_device *device, struct webgpu_group_layout *layout, void *resource, int allowed);
static void check_order(void);
static void check_counts(void);
static void check_layouts(void);
static void check_kinds(void);
static void check_resources(void);
static void check_samplers(void);
static void check_ranges(void);
static void check_limits(void);
static void check_views(void);
static void check_formats(void);
static void check_storage(void);
static void check_external(void);
static void check_compatibility(void);
static void check_uses(void);
static void check_texture_uses(void);
static void check_unfit(void);
static void check_make_failure(void);
static void check_memory(void);
static void run_scenario(void);
static void check_commands(void);
static void put_command(struct webgpu_stream *stream, enum webgpu_op op, const void *command, size_t size, const struct webgpu_tail *tails, uint32_t count);
static void run_commands(struct webgpu_stream *stream);

/*
 * Runs the checks of the bind groups.
 */
void
test_group_cases(
	void)
{
	/* Each rule in turn. */
	check_order();
	check_counts();
	check_layouts();
	check_kinds();
	check_resources();
	check_samplers();
	check_ranges();
	check_limits();
	check_views();
	check_formats();
	check_storage();
	check_external();
	check_compatibility();
	check_uses();
	check_texture_uses();
	check_unfit();
	check_make_failure();
	check_memory();
	check_commands();
}

/* Opens a device of the fixture's session with features; NULL without memory. */
static struct webgpu_device *
open_device(
	uint32_t features,
	int compatibility,
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;

	/* The adapter has what the checks ask of a device. */
	fixture.session.features |= features;

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.features = features;
	descriptor.compatibility = compatibility;
	webgpu_device_open(&fixture.session, device, token, token, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Gives up the page's hold of an object, if there is one. */
static void
release(
	void *object)
{
	if (object != NULL)
		webgpu_object_release(object);
}

/* An entry of a layout of a kind with every member at its default, seen by compute shaders. */
static struct webgpu_layout_entry
entry_of(
	uint32_t binding,
	enum webgpu_binding_kind kind)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.binding = binding;
	entry.visibility = WEBGPU_STAGE_COMPUTE;
	entry.kind = (uint8_t)kind;
	entry.named = 1;
	entry.sample = WEBGPU_SAMPLE_FLOAT;
	entry.dimension = WEBGPU_VIEW_2D;

	/* The entry. */
	return entry;
}

/* A sampled texture entry. */
static struct webgpu_layout_entry
texture_of(
	uint32_t binding,
	enum webgpu_sample_type sample,
	enum webgpu_view_dimension dimension,
	int multisampled)
{
	struct webgpu_layout_entry entry;

	entry = entry_of(binding, WEBGPU_BINDING_TEXTURE);
	entry.sample = (uint8_t)sample;
	entry.dimension = (uint8_t)dimension;
	entry.multisampled = (uint8_t)multisampled;

	/* The entry. */
	return entry;
}

/* A storage texture entry. */
static struct webgpu_layout_entry
storage_of(
	uint32_t binding,
	enum webgpu_store_access access,
	enum webgpu_format format,
	enum webgpu_view_dimension dimension)
{
	struct webgpu_layout_entry entry;

	entry = entry_of(binding, WEBGPU_BINDING_STORAGE_TEXTURE);
	entry.access = (uint8_t)access;
	entry.format = (uint32_t)format;
	entry.dimension = (uint8_t)dimension;

	/* The entry. */
	return entry;
}

/* Makes a layout as createBindGroupLayout does; NULL without memory. */
static struct webgpu_group_layout *
make_layout(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *entries,
	uint32_t count)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = entries;
	descriptor.count = count;
	webgpu_group_layout_create(device, (struct webgpu_group_layout *)object, &descriptor);
	return (struct webgpu_group_layout *)object;
}

/* Makes a buffer as createBuffer does; NULL without memory. */
static struct webgpu_buffer *
make_buffer(
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	webgpu_buffer_create(device, (struct webgpu_buffer *)object, &descriptor);
	return (struct webgpu_buffer *)object;
}

/* Makes a sampler with one filter for all and a compare function; NULL without memory. */
static struct webgpu_sampler *
make_sampler(
	struct webgpu_device *device,
	enum webgpu_filter filter,
	enum webgpu_compare compare)
{
	struct webgpu_sampler_descriptor descriptor;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_SAMPLER);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.values.mag_filter = filter;
	descriptor.values.min_filter = filter;
	descriptor.values.mipmap_filter = filter;
	descriptor.values.compare = compare;
	descriptor.values.max_anisotropy = 1;
	webgpu_sampler_create(device, (struct webgpu_sampler *)object, &descriptor);
	return (struct webgpu_sampler *)object;
}

/* Makes a 2d texture of 8 by 8 texels and one level; NULL without memory. */
static struct webgpu_texture *
make_texture(
	struct webgpu_device *device,
	enum webgpu_format format,
	uint32_t layers,
	uint32_t samples,
	uint32_t usage)
{
	struct webgpu_texture_descriptor descriptor;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = format;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = layers;
	descriptor.shape.levels = 1;
	descriptor.shape.samples = samples;
	descriptor.shape.usage = usage;
	return make_texture_of(device, &descriptor);
}

/* Makes a texture as createTexture does; NULL without memory. */
static struct webgpu_texture *
make_texture_of(
	struct webgpu_device *device,
	const struct webgpu_texture_descriptor *descriptor)
{
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_TEXTURE);
	if (object == NULL)
		return NULL;

	webgpu_texture_create(device, (struct webgpu_texture *)object, descriptor);
	return (struct webgpu_texture *)object;
}

/* Makes a view of a dimension, aspect and layers; a count of 0 is the default. */
static struct webgpu_view *
make_view(
	struct webgpu_texture *texture,
	enum webgpu_view_dimension dimension,
	enum webgpu_aspect aspect,
	uint32_t base_layer,
	uint32_t layers)
{
	struct webgpu_view_descriptor descriptor;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = dimension;
	descriptor.shape.aspect = aspect;
	descriptor.shape.base_layer = base_layer;
	descriptor.shape.levels = WEBGPU_WHOLE;
	descriptor.shape.layers = WEBGPU_WHOLE;
	if (layers != 0)
		descriptor.shape.layers = layers;
	webgpu_view_create(texture, (struct webgpu_view *)object, &descriptor);
	return (struct webgpu_view *)object;
}

/* Makes a group as createBindGroup does; NULL without memory. */
static struct webgpu_group *
make_group(
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	uint32_t count)
{
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_GROUP);
	if (object == NULL)
		return NULL;

	webgpu_group_create(device, (struct webgpu_group *)object, layout, values, count, "set");
	return (struct webgpu_group *)object;
}

/* A resource with the offset 0 and the size left out. */
static struct webgpu_binding_value
value_of(
	uint32_t binding,
	void *resource)
{
	struct webgpu_binding_value value;

	memset(&value, 0, sizeof(value));
	value.binding = binding;
	value.resource = resource;
	value.size = REST;

	/* The value. */
	return value;
}

/* Makes a group and checks that it is made, or is refused with exactly one validation error. */
static void
expect_group(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	uint32_t count,
	int allowed)
{
	struct webgpu_group *group;
	int raised;

	test_forget_replies(&fixture);
	group = make_group(device, layout, values, count);
	if (group == NULL)
		return;

	if (allowed != 0) {
		test_check(label, group->object.invalid == 0 && fixture.reply_count == 0 && group->layout == layout);
	} else {
		raised = fixture.reply_count == 1 && fixture.replies[0].kind == WEBGPU_REPLY_ERROR && fixture.replies[0].error == WEBGPU_ERROR_VALIDATION;
		test_check(label, group->object.invalid != 0 && raised != 0 && group->count == 0 && group->layout == NULL);
	}

	release(group);
	test_forget_replies(&fixture);
}

/* Checks a group of one binding, of the layout's binding 0. */
static void
expect_one(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	void *resource,
	int allowed)
{
	struct webgpu_binding_value value;

	value = value_of(0, resource);
	expect_group(label, device, layout, &value, 1, allowed);
}

/* Checks the order of a group's bindings, their ranges, dynamic offsets and holds. */
static void
check_order(
	void)
{
	struct webgpu_layout_entry entries[6];
	struct webgpu_binding_value values[6];
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	struct webgpu_buffer *buffer;
	struct webgpu_sampler *sampler;
	struct webgpu_texture *sampled;
	struct webgpu_texture *stored;
	struct webgpu_view *view;
	struct webgpu_group *group;
	uint32_t place;
	int ordered;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	/* A layout with its entries out of order, two of them with dynamic offsets. */
	entries[0] = storage_of(9, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D);
	entries[1] = entry_of(3, WEBGPU_BINDING_SAMPLER);
	entries[2] = entry_of(1, WEBGPU_BINDING_STORAGE);
	entries[2].dynamic = 1;
	entries[3] = texture_of(5, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	entries[4] = entry_of(0, WEBGPU_BINDING_UNIFORM);
	entries[4].dynamic = 1;
	entries[5] = entry_of(2, WEBGPU_BINDING_STORAGE_READ);
	layout = make_layout(device, entries, 6);
	buffer = make_buffer(device, 4096, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_STORAGE);
	sampler = make_sampler(device, WEBGPU_FILTER_LINEAR, WEBGPU_COMPARE_NONE);
	sampled = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	stored = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, STORE);
	view = make_view(stored, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0, 0);
	if (layout == NULL || buffer == NULL || sampler == NULL || sampled == NULL || view == NULL)
		return;

	values[0] = value_of(5, sampled);
	values[1] = value_of(3, sampler);
	values[2] = value_of(9, view);
	values[3] = value_of(2, buffer);
	values[3].offset = 512;
	values[4] = value_of(0, buffer);
	values[4].size = 256;
	values[5] = value_of(1, buffer);
	values[5].offset = 256;
	values[5].size = 128;
	group = make_group(device, layout, values, 6);
	if (group == NULL)
		return;

	test_check("a group of every kind is made", group->object.invalid == 0 && fixture.reply_count == 0 && group->count == 6);

	/* The bindings are in the order of the layout. */
	ordered = 1;
	for (place = 0; place < group->count; place++) {
		if (group->bound[place].entry != &layout->entries[place])
			ordered = 0;
	}
	test_check("the bindings are in the order of their numbers", ordered == 1);
	test_check("a size left out is the rest", group->bound[2].offset == 512 && group->bound[2].size == 3584);
	test_check("a size given is kept", group->bound[0].size == 256 && group->bound[1].offset == 256 && group->bound[1].size == 128);
	test_check("the dynamic offsets come by binding", group->bound[0].dynamic == 0 && group->bound[1].dynamic == 1 && group->bound[2].dynamic == UINT32_MAX && group->bound[3].dynamic == UINT32_MAX);
	test_check("the group holds what it binds", buffer->object.holds == 4 && sampler->object.holds == 2 && view->object.holds == 2 && layout->object.holds == 2);
	test_check("a texture given stands for a view the group holds", group->bound[4].resource->kind == WEBGPU_KIND_VIEW && group->bound[4].resource->holds == 1 && sampled->object.holds == 2);

	/* The page lets go of what the group binds, and the group keeps it. */
	release(layout);
	release(buffer);
	release(sampler);
	release(view);
	release(sampled);
	release(stored);
	test_check("the group keeps its resources", fixture.null.alive > 0 && group->bound[0].resource->holds == 3);
	release(group);
	release(device);
	test_check("releasing the group frees everything", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the count of the entries, unknown and repeated bindings, and empty groups. */
static void
check_counts(
	void)
{
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[3];
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	struct webgpu_group_layout *empty;
	struct webgpu_buffer *buffer;
	struct webgpu_group *group;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entries[0] = entry_of(0, WEBGPU_BINDING_UNIFORM);
	entries[1] = entry_of(4, WEBGPU_BINDING_UNIFORM);
	layout = make_layout(device, entries, 2);
	empty = make_layout(device, NULL, 0);
	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	if (layout == NULL || empty == NULL || buffer == NULL)
		return;

	values[0] = value_of(0, buffer);
	values[1] = value_of(4, buffer);
	values[2] = value_of(1, buffer);
	expect_group("two bindings for two", device, layout, values, 2, 1);
	expect_group("an entry too few", device, layout, values, 1, 0);
	expect_group("an entry too many", device, layout, values, 3, 0);
	values[1] = value_of(1, buffer);
	expect_group("a binding the layout has not", device, layout, values, 2, 0);
	values[1] = value_of(0, buffer);
	expect_group("a binding twice", device, layout, values, 2, 0);
	expect_group("an entry for an empty layout", device, empty, values, 1, 0);

	group = make_group(device, empty, NULL, 0);
	test_check("an empty group is valid", group != NULL && group->object.invalid == 0 && group->count == 0 && group->bound == NULL);
	release(group);
	release(layout);
	release(empty);
	release(buffer);
	release(device);
	test_check("the counts leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks layouts that cannot be used, lost devices and labels in errors. */
static void
check_layouts(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_group_layout *invalid;
	struct webgpu_group_layout *layout;
	struct webgpu_group_layout *foreign;
	struct webgpu_buffer *buffer;
	struct webgpu_group *group;
	int named;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	other = open_device(0, 0, 2);
	if (device == NULL || other == NULL)
		return;

	entry = entry_of(0, WEBGPU_BINDING_UNIFORM);
	layout = make_layout(device, &entry, 1);
	foreign = make_layout(other, &entry, 1);
	entry.named = 2;
	invalid = make_layout(device, &entry, 1);
	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	if (layout == NULL || foreign == NULL || invalid == NULL || buffer == NULL)
		return;

	test_check("a layout with two members is invalid", invalid->object.invalid != 0);
	test_forget_replies(&fixture);

	/* One error for the layout, whatever the entries are. */
	expect_one("an invalid layout", device, invalid, buffer, 0);
	value = value_of(9, buffer);
	expect_group("an invalid layout with entries that fit nothing", device, invalid, &value, 1, 0);
	expect_one("a layout of another device", device, foreign, buffer, 0);

	/* The error names the group. */
	value = value_of(9, buffer);
	group = make_group(device, layout, &value, 1);
	named = 0;
	if (fixture.reply_count == 1 && fixture.replies[0].text != NULL && strstr(fixture.replies[0].text, "BindGroup \"set\"") != NULL)
		named = 1;
	test_check("the error names the group by its label", named == 1);
	release(group);
	test_forget_replies(&fixture);

	/* A lost device makes invalid groups and raises nothing. */
	webgpu_device_lose(device, 1, "destroyed");
	test_forget_replies(&fixture);
	value = value_of(0, buffer);
	group = make_group(device, layout, &value, 1);
	test_check("a lost device makes an invalid group silently", group != NULL && group->object.invalid != 0 && fixture.reply_count == 0);
	release(group);
	release(layout);
	release(foreign);
	release(invalid);
	release(buffer);
	release(device);
	release(other);
	test_check("the layouts leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks each kind of binding against each kind of resource. */
static void
check_kinds(
	void)
{
	static const uint32_t takes[6] = {0x01U, 0x01U, 0x01U, 0x02U, 0x0cU, 0x0cU};
	struct webgpu_layout_entry entries[6];
	struct webgpu_group_layout *layouts[6];
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	void *resources[4];
	uint32_t kind;
	uint32_t resource;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entries[0] = entry_of(0, WEBGPU_BINDING_UNIFORM);
	entries[1] = entry_of(0, WEBGPU_BINDING_STORAGE);
	entries[2] = entry_of(0, WEBGPU_BINDING_STORAGE_READ);
	entries[3] = entry_of(0, WEBGPU_BINDING_SAMPLER);
	entries[4] = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	entries[5] = storage_of(0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D);
	for (kind = 0; kind < 6U; kind++)
		layouts[kind] = make_layout(device, &entries[kind], 1);

	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING | STORE);
	resources[0] = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_STORAGE);
	resources[1] = make_sampler(device, WEBGPU_FILTER_NEAREST, WEBGPU_COMPARE_NONE);
	resources[2] = texture;
	if (texture == NULL)
		return;

	resources[3] = make_view(texture, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0, 0);
	for (kind = 0; kind < 6U; kind++) {
		for (resource = 0; resource < 4U; resource++)
			expect_one("a resource of the right kind only", device, layouts[kind], resources[resource], (takes[kind] & (1U << resource)) != 0);
	}

	for (kind = 0; kind < 6U; kind++)
		release(layouts[kind]);
	for (resource = 0; resource < 4U; resource++)
		release(resources[resource]);
	release(device);
	test_check("the kinds leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks invalid, foreign and destroyed resources. */
static void
check_resources(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *uniform;
	struct webgpu_group_layout *sampled;
	struct webgpu_group_layout *comparing;
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *broken;
	struct webgpu_buffer *foreign;
	struct webgpu_sampler *sampler;
	struct webgpu_texture *texture;
	struct webgpu_texture *wrong;
	struct webgpu_view *early;
	struct webgpu_view *late;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	other = open_device(0, 0, 2);
	if (device == NULL || other == NULL)
		return;

	entry = entry_of(0, WEBGPU_BINDING_UNIFORM);
	uniform = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	sampled = make_layout(device, &entry, 1);
	entry = entry_of(0, WEBGPU_BINDING_SAMPLER);
	comparing = make_layout(device, &entry, 1);

	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	broken = make_buffer(device, 64, 0);
	foreign = make_buffer(other, 64, WEBGPU_BUFFER_UNIFORM);
	sampler = make_sampler(other, WEBGPU_FILTER_NEAREST, WEBGPU_COMPARE_NONE);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	wrong = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 3, BINDING);
	if (buffer == NULL || broken == NULL || foreign == NULL || sampler == NULL || texture == NULL || wrong == NULL)
		return;

	test_forget_replies(&fixture);
	expect_one("an invalid buffer", device, uniform, broken, 0);
	expect_one("a buffer of another device", device, uniform, foreign, 0);
	expect_one("a sampler of another device", device, comparing, sampler, 0);
	expect_one("an invalid texture", device, sampled, wrong, 0);

	/* A destroyed resource is refused only when it is submitted. */
	early = make_view(texture, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0, 0);
	webgpu_buffer_destroy(buffer);
	webgpu_texture_destroy(texture);
	late = make_view(texture, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0, 0);
	test_forget_replies(&fixture);
	expect_one("a destroyed buffer", device, uniform, buffer, 1);
	expect_one("a destroyed texture given directly", device, sampled, texture, 1);
	expect_one("a view made before destroy", device, sampled, early, 1);
	expect_one("a view made after destroy", device, sampled, late, 1);

	release(uniform);
	release(sampled);
	release(comparing);
	release(buffer);
	release(broken);
	release(foreign);
	release(sampler);
	release(early);
	release(late);
	release(texture);
	release(wrong);
	release(device);
	release(other);
	test_check("the resources leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks which samplers each type of sampler binding takes. */
static void
check_samplers(
	void)
{
	static const uint32_t takes[3] = {0x03U, 0x01U, 0x0cU};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_sampler *samplers[4];
	uint32_t type;
	uint32_t index;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	/* Not filtering, filtering, comparing without filtering, comparing with it. */
	samplers[0] = make_sampler(device, WEBGPU_FILTER_NEAREST, WEBGPU_COMPARE_NONE);
	samplers[1] = make_sampler(device, WEBGPU_FILTER_LINEAR, WEBGPU_COMPARE_NONE);
	samplers[2] = make_sampler(device, WEBGPU_FILTER_NEAREST, WEBGPU_COMPARE_LESS);
	samplers[3] = make_sampler(device, WEBGPU_FILTER_LINEAR, WEBGPU_COMPARE_ALWAYS);

	/* The types in the order filtering, non-filtering, comparison. */
	for (type = 0; type < 3U; type++) {
		entry = entry_of(0, WEBGPU_BINDING_SAMPLER);
		entry.sampler = (uint8_t)type;
		layout = make_layout(device, &entry, 1);
		for (index = 0; index < 4U; index++) {
			if (layout == NULL || samplers[index] == NULL)
				return;

			expect_one("a sampler for its binding type only", device, layout, samplers[index], (takes[type] & (1U << index)) != 0);
		}

		release(layout);
	}

	for (index = 0; index < 4U; index++)
		release(samplers[index]);
	release(device);
	test_check("the samplers leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the ranges of uniform and storage bindings and the usages of the buffer. */
static void
check_ranges(
	void)
{
	static const enum webgpu_binding_kind kinds[2] = {WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE_READ};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *storage_only;
	struct webgpu_buffer *uniform_only;
	struct webgpu_binding_value value;
	uint32_t index;
	uint32_t kind;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	/* The alignments the ranges are written for are the defaults of the interface. */
	test_check("the default alignments", device->limits.min_uniform_buffer_offset_alignment == 256 && device->limits.min_storage_buffer_offset_alignment == 256);

	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_STORAGE);
	storage_only = make_buffer(device, 1024, WEBGPU_BUFFER_STORAGE);
	uniform_only = make_buffer(device, 1024, WEBGPU_BUFFER_UNIFORM);
	entry = entry_of(0, WEBGPU_BINDING_UNIFORM);
	entry.least = 16;
	layout = make_layout(device, &entry, 1);
	if (buffer == NULL || storage_only == NULL || uniform_only == NULL || layout == NULL)
		return;

	for (index = 0; index < sizeof(uniform_ranges) / sizeof(uniform_ranges[0]); index++) {
		value = value_of(0, buffer);
		value.offset = uniform_ranges[index].offset;
		value.size = uniform_ranges[index].size;
		expect_group(uniform_ranges[index].label, device, layout, &value, 1, uniform_ranges[index].allowed);
	}

	expect_one("a uniform binding of a storage buffer", device, layout, storage_only, 0);
	release(layout);

	for (kind = 0; kind < 2U; kind++) {
		entry = entry_of(0, kinds[kind]);
		layout = make_layout(device, &entry, 1);
		if (layout == NULL)
			return;

		for (index = 0; index < sizeof(storage_ranges) / sizeof(storage_ranges[0]); index++) {
			value = value_of(0, buffer);
			value.offset = storage_ranges[index].offset;
			value.size = storage_ranges[index].size;
			expect_group(storage_ranges[index].label, device, layout, &value, 1, storage_ranges[index].allowed);
		}

		expect_one("a storage binding of a uniform buffer", device, layout, uniform_only, 0);
		release(layout);
	}

	release(buffer);
	release(storage_only);
	release(uniform_only);
	release(device);
	test_check("the ranges leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the largest ranges a device binds: maxUniformBufferBindingSize and maxStorageBufferBindingSize. */
static void
check_limits(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *uniform;
	struct webgpu_group_layout *storage;
	struct webgpu_device *device;
	struct webgpu_buffer *small;
	struct webgpu_buffer *large;
	struct webgpu_binding_value value;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	test_check("the default binding sizes", device->limits.max_uniform_buffer_binding_size == 65536 && device->limits.max_storage_buffer_binding_size == 134217728);

	entry = entry_of(0, WEBGPU_BINDING_UNIFORM);
	uniform = make_layout(device, &entry, 1);
	entry = entry_of(0, WEBGPU_BINDING_STORAGE);
	storage = make_layout(device, &entry, 1);
	small = make_buffer(device, 65540, WEBGPU_BUFFER_UNIFORM);
	large = make_buffer(device, 134217736, WEBGPU_BUFFER_STORAGE);
	if (uniform == NULL || storage == NULL || small == NULL || large == NULL)
		return;

	value = value_of(0, small);
	value.size = 65536;
	expect_group("the largest uniform binding", device, uniform, &value, 1, 1);
	value.size = 65537;
	expect_group("a uniform binding one byte too large", device, uniform, &value, 1, 0);
	value.size = REST;
	expect_group("the whole of a buffer too large to bind", device, uniform, &value, 1, 0);

	value = value_of(0, large);
	value.size = 134217728;
	expect_group("the largest storage binding", device, storage, &value, 1, 1);
	value.size = 134217732;
	expect_group("a storage binding too large", device, storage, &value, 1, 0);

	release(uniform);
	release(storage);
	release(small);
	release(large);
	release(device);
	test_check("the limits leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the dimension, usage and sample count of sampled texture bindings. */
static void
check_views(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *flat;
	struct webgpu_group_layout *array;
	struct webgpu_group_layout *cube;
	struct webgpu_group_layout *samples;
	struct webgpu_device *device;
	struct webgpu_texture *one;
	struct webgpu_texture *two;
	struct webgpu_texture *six;
	struct webgpu_texture *many;
	struct webgpu_texture *drawn;
	struct webgpu_view *layer;
	struct webgpu_view *cube_view;
	struct webgpu_view *no_binding;
	struct webgpu_view_descriptor descriptor;
	struct webgpu_object *object;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	flat = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D_ARRAY, 0);
	array = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_CUBE, 0);
	cube = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D, 1);
	samples = make_layout(device, &entry, 1);

	one = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	two = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 2, 1, BINDING);
	six = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 6, 1, BINDING);
	many = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 4, BINDING | RENDER);
	drawn = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING | RENDER);
	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	if (one == NULL || two == NULL || six == NULL || many == NULL || drawn == NULL || object == NULL)
		return;

	layer = make_view(two, WEBGPU_VIEW_2D, WEBGPU_ASPECT_ALL, 1, 1);
	cube_view = make_view(six, WEBGPU_VIEW_CUBE, WEBGPU_ASPECT_ALL, 0, 0);

	/* A view whose usage leaves out TEXTURE_BINDING. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.usage = RENDER;
	descriptor.shape.levels = WEBGPU_WHOLE;
	descriptor.shape.layers = WEBGPU_WHOLE;
	no_binding = (struct webgpu_view *)object;
	webgpu_view_create(drawn, no_binding, &descriptor);
	test_forget_replies(&fixture);

	expect_one("a 2d texture for a 2d binding", device, flat, one, 1);
	expect_one("a 2d texture for an array binding", device, array, one, 0);
	expect_one("two layers for a 2d binding", device, flat, two, 0);
	expect_one("two layers for an array binding", device, array, two, 1);
	expect_one("one layer of two for a 2d binding", device, flat, layer, 1);
	expect_one("six layers given directly for a cube binding", device, cube, six, 0);
	expect_one("a cube view for a cube binding", device, cube, cube_view, 1);
	expect_one("a view without TEXTURE_BINDING", device, flat, no_binding, 0);
	expect_one("four samples for a multisampled binding", device, samples, many, 1);
	expect_one("four samples for a single sampled binding", device, flat, many, 0);
	expect_one("one sample for a multisampled binding", device, samples, one, 0);

	release(flat);
	release(array);
	release(cube);
	release(samples);
	release(layer);
	release(cube_view);
	release(no_binding);
	release(one);
	release(two);
	release(six);
	release(many);
	release(drawn);
	release(device);
	test_check("the views leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks every format of the tables against every sample type of a binding. */
static void
check_formats(
	void)
{
	static const enum webgpu_sample_type types[SAMPLE_TYPES] = {
		WEBGPU_SAMPLE_FLOAT, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_SAMPLE_DEPTH, WEBGPU_SAMPLE_SINT, WEBGPU_SAMPLE_UINT
	};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layouts[SAMPLE_TYPES];
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	uint32_t index;
	uint32_t type;

	test_open(&fixture);
	device = open_device(WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC | WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8, 0, 1);
	if (device == NULL)
		return;

	for (type = 0; type < SAMPLE_TYPES; type++) {
		entry = texture_of(0, types[type], WEBGPU_VIEW_2D, 0);
		layouts[type] = make_layout(device, &entry, 1);
	}

	for (index = 0; index < sizeof(format_cases) / sizeof(format_cases[0]); index++) {
		texture = make_texture(device, format_cases[index].format, 1, 1, BINDING);
		if (texture == NULL)
			return;

		view = make_view(texture, WEBGPU_VIEW_DEFAULT, format_cases[index].aspect, 0, 0);
		if (view == NULL)
			return;

		test_check("the format is made and viewed", texture->object.invalid == 0 && view->object.invalid == 0);
		for (type = 0; type < SAMPLE_TYPES; type++)
			expect_one("the sample types of the format", device, layouts[type], view, (format_cases[index].fits & (1U << type)) != 0);

		release(view);
		release(texture);
	}

	for (type = 0; type < SAMPLE_TYPES; type++)
		release(layouts[type]);
	release(device);
	test_check("the formats leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the format, dimension, usage and level count of storage texture bindings. */
static void
check_storage(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_group_layout *array;
	struct webgpu_device *device;
	struct webgpu_texture *stored;
	struct webgpu_texture *sampled;
	struct webgpu_texture *integer;
	struct webgpu_texture *levels;
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_object *object;
	struct webgpu_view *one_level;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entry = storage_of(0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D);
	layout = make_layout(device, &entry, 1);
	entry = storage_of(0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D_ARRAY);
	array = make_layout(device, &entry, 1);
	stored = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, STORE);
	sampled = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	integer = make_texture(device, WEBGPU_FORMAT_R32UINT, 1, 1, STORE);

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = 1;
	descriptor.shape.levels = 2;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = STORE;
	levels = make_texture_of(device, &descriptor);
	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	if (layout == NULL || array == NULL || stored == NULL || sampled == NULL || integer == NULL || levels == NULL || object == NULL)
		return;

	memset(&view_descriptor, 0, sizeof(view_descriptor));
	view_descriptor.shape.base_level = 1;
	view_descriptor.shape.levels = 1;
	view_descriptor.shape.layers = WEBGPU_WHOLE;
	one_level = (struct webgpu_view *)object;
	webgpu_view_create(levels, one_level, &view_descriptor);
	test_forget_replies(&fixture);

	expect_one("a storage texture of the format", device, layout, stored, 1);
	expect_one("a storage texture of another format", device, layout, integer, 0);
	expect_one("a texture without STORAGE_BINDING", device, layout, sampled, 0);
	expect_one("two levels", device, layout, levels, 0);
	expect_one("one level of two", device, layout, one_level, 1);
	expect_one("a 2d view for an array binding", device, array, stored, 0);

	release(layout);
	release(array);
	release(one_level);
	release(stored);
	release(sampled);
	release(integer);
	release(levels);
	release(device);
	test_check("the storage textures leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks what an external texture binding takes. */
static void
check_external(
	void)
{
	static const enum webgpu_format formats[3] = {WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_FORMAT_RGBA16FLOAT};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_texture_descriptor descriptor;
	uint32_t index;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entry = entry_of(0, WEBGPU_BINDING_EXTERNAL);
	layout = make_layout(device, &entry, 1);
	if (layout == NULL)
		return;

	for (index = 0; index < 3U; index++) {
		texture = make_texture(device, formats[index], 1, 1, BINDING);
		expect_one("a format of an external texture", device, layout, texture, 1);
		release(texture);
	}

	texture = make_texture(device, WEBGPU_FORMAT_R8UNORM, 1, 1, BINDING);
	expect_one("another format", device, layout, texture, 0);
	release(texture);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 2, 1, BINDING);
	expect_one("two layers as an external texture", device, layout, texture, 0);
	release(texture);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 4, BINDING | RENDER);
	expect_one("four samples as an external texture", device, layout, texture, 0);
	release(texture);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, COPY_DST);
	expect_one("an external texture without TEXTURE_BINDING", device, layout, texture, 0);
	release(texture);

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = 1;
	descriptor.shape.levels = 2;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = BINDING;
	texture = make_texture_of(device, &descriptor);
	expect_one("two levels as an external texture", device, layout, texture, 0);
	release(texture);

	release(layout);
	release(device);
	test_check("the external textures leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks what a compatibility device adds: every layer, and the textureBindingViewDimension. */
static void
check_compatibility(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *flat;
	struct webgpu_group_layout *array;
	struct webgpu_group_layout *cube;
	struct webgpu_group_layout *stored;
	struct webgpu_group_layout *volume;
	struct webgpu_device *device;
	struct webgpu_texture *two;
	struct webgpu_texture *six;
	struct webgpu_texture *layered;
	struct webgpu_texture *solid;
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view *layer;
	struct webgpu_view *whole;
	struct webgpu_view *cube_view;
	struct webgpu_view *six_array;
	struct webgpu_view *stored_layer;

	test_open(&fixture);
	device = open_device(0, 1, 1);
	if (device == NULL)
		return;

	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	flat = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D_ARRAY, 0);
	array = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_CUBE, 0);
	cube = make_layout(device, &entry, 1);
	entry = storage_of(0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D);
	stored = make_layout(device, &entry, 1);
	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_3D, 0);
	volume = make_layout(device, &entry, 1);

	two = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 2, 1, BINDING);
	layered = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 2, 1, STORE);

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = 6;
	descriptor.shape.levels = 1;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = BINDING;
	descriptor.bound_as = WEBGPU_VIEW_CUBE;
	six = make_texture_of(device, &descriptor);
	descriptor.shape.dimension = WEBGPU_DIMENSION_3D;
	descriptor.shape.size.layers = 4;
	descriptor.bound_as = WEBGPU_VIEW_DEFAULT;
	solid = make_texture_of(device, &descriptor);
	if (two == NULL || layered == NULL || six == NULL || solid == NULL)
		return;

	layer = make_view(two, WEBGPU_VIEW_2D, WEBGPU_ASPECT_ALL, 0, 1);
	whole = make_view(two, WEBGPU_VIEW_2D_ARRAY, WEBGPU_ASPECT_ALL, 0, 0);
	cube_view = make_view(six, WEBGPU_VIEW_CUBE, WEBGPU_ASPECT_ALL, 0, 0);
	six_array = make_view(six, WEBGPU_VIEW_2D_ARRAY, WEBGPU_ASPECT_ALL, 0, 0);
	stored_layer = make_view(layered, WEBGPU_VIEW_2D, WEBGPU_ASPECT_ALL, 1, 1);
	test_forget_replies(&fixture);

	expect_one("one layer of two on compatibility", device, flat, layer, 0);
	expect_one("every layer on compatibility", device, array, whole, 1);
	expect_one("the dimension the texture is bound as", device, cube, cube_view, 1);
	expect_one("another dimension than it is bound as", device, array, six_array, 0);
	expect_one("one layer of a storage texture", device, stored, stored_layer, 0);
	expect_one("a 3d texture, which has one layer", device, volume, solid, 1);

	release(flat);
	release(array);
	release(cube);
	release(stored);
	release(volume);
	release(layer);
	release(whole);
	release(cube_view);
	release(six_array);
	release(stored_layer);
	release(two);
	release(layered);
	release(six);
	release(solid);
	release(device);
	test_check("the compatibility checks leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the uses of the buffers of groups, whatever their visibility, and their conflicts. */
static void
check_uses(
	void)
{
	static const enum webgpu_binding_kind first[4] = {WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE_READ, WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE};
	static const enum webgpu_binding_kind second[4] = {WEBGPU_BINDING_UNIFORM, WEBGPU_BINDING_UNIFORM, WEBGPU_BINDING_STORAGE, WEBGPU_BINDING_STORAGE_READ};
	static const int conflicting[4] = {1, 0, 0, 1};
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[2];
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_group *group;
	struct webgpu_scope *scope;
	struct webgpu_conflict conflict;
	uint32_t index;
	int error;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	buffer = make_buffer(device, 1024, WEBGPU_BUFFER_UNIFORM | WEBGPU_BUFFER_STORAGE);
	error = webgpu_scope_create(&scope);
	if (buffer == NULL || error != 0)
		return;

	for (index = 0; index < 4U; index++) {
		/* The first binding is seen by no stage and still counts. */
		entries[0] = entry_of(0, first[index]);
		entries[0].visibility = 0;
		entries[1] = entry_of(1, second[index]);
		layout = make_layout(device, entries, 2);
		values[0] = value_of(0, buffer);
		values[1] = value_of(1, buffer);
		if (layout == NULL)
			return;

		group = make_group(device, layout, values, 2);
		if (group == NULL)
			return;

		webgpu_scope_clear(scope);
		memset(&conflict, 0, sizeof(conflict));
		error = webgpu_group_uses(group, scope, &conflict);
		if (conflicting[index] != 0) {
			test_check("two uses that cannot be together", error != 0 && conflict.resource == buffer);
		} else {
			test_check("two uses that can be together", error == 0 && webgpu_scope_count(scope) == 1 && webgpu_scope_resource(scope, 0) == buffer);
		}

		release(group);
		release(layout);
	}

	webgpu_scope_free(scope);
	release(buffer);
	release(device);
	test_check("the uses leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks the parts of textures that views use: levels, aspects and 3d depth, with each access of a storage texture. */
static void
check_texture_uses(
	void)
{
	static const enum webgpu_store_access accesses[3] = {WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_ACCESS_READ_ONLY, WEBGPU_ACCESS_READ_WRITE};
	static const uint16_t uses[3] = {WEBGPU_USE_STORAGE_WRITE, WEBGPU_USE_STORAGE_READ, WEBGPU_USE_STORAGE_BOTH};
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_texture *depth;
	struct webgpu_texture *solid;
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_object *object;
	struct webgpu_view *level_one;
	struct webgpu_view *depth_view;
	struct webgpu_view *stencil_view;
	struct webgpu_binding_value value;
	struct webgpu_group *group;
	struct webgpu_scope *scope;
	struct webgpu_conflict conflict;
	struct webgpu_range range;
	uint32_t index;
	int error;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
	descriptor.shape.format = WEBGPU_FORMAT_R32FLOAT;
	descriptor.shape.size.width = 8;
	descriptor.shape.size.height = 8;
	descriptor.shape.size.layers = 1;
	descriptor.shape.levels = 2;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = STORE | BINDING;
	texture = make_texture_of(device, &descriptor);
	descriptor.shape.dimension = WEBGPU_DIMENSION_3D;
	descriptor.shape.size.layers = 4;
	descriptor.shape.levels = 1;
	solid = make_texture_of(device, &descriptor);
	depth = make_texture(device, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 1, 1, BINDING);
	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	error = webgpu_scope_create(&scope);
	if (texture == NULL || solid == NULL || depth == NULL || object == NULL || error != 0)
		return;

	memset(&view_descriptor, 0, sizeof(view_descriptor));
	view_descriptor.shape.base_level = 1;
	view_descriptor.shape.levels = 1;
	view_descriptor.shape.layers = WEBGPU_WHOLE;
	level_one = (struct webgpu_view *)object;
	webgpu_view_create(texture, level_one, &view_descriptor);
	depth_view = make_view(depth, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_DEPTH_ONLY, 0, 0);
	stencil_view = make_view(depth, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_STENCIL_ONLY, 0, 0);
	if (depth_view == NULL || stencil_view == NULL)
		return;

	/* Each access of a storage texture makes its own use; a sampled use of the same level tells them apart. */
	for (index = 0; index < 3U; index++) {
		entry = storage_of(0, accesses[index], WEBGPU_FORMAT_R32FLOAT, WEBGPU_VIEW_2D);
		layout = make_layout(device, &entry, 1);
		value = value_of(0, level_one);
		if (layout == NULL)
			return;

		group = make_group(device, layout, &value, 1);
		if (group == NULL || group->object.invalid != 0) {
			release(group);
			release(layout);
			continue;
		}

		/* The other level is free for any use. */
		webgpu_scope_clear(scope);
		memset(&range, 0, sizeof(range));
		range.levels = 1;
		range.layers = 1;
		range.aspects = 1;
		error = webgpu_scope_add(scope, texture, &texture->track.shape, &range, WEBGPU_USE_ATTACHMENT, &conflict);
		test_check("level 0 is taken", error == 0);
		error = webgpu_group_uses(group, scope, &conflict);
		test_check("a view of level 1 leaves level 0 alone", error == 0);

		/* The same level: only a read goes with a read. */
		webgpu_scope_clear(scope);
		range.base_level = 1;
		error = webgpu_scope_add(scope, texture, &texture->track.shape, &range, WEBGPU_USE_SAMPLED, &conflict);
		error = webgpu_group_uses(group, scope, &conflict);
		if (uses[index] == WEBGPU_USE_STORAGE_READ) {
			test_check("a read-only storage texture is read", error == 0);
		} else {
			test_check("a storage texture that is written cannot be sampled too", error != 0 && conflict.resource == texture && conflict.added == uses[index]);
		}

		release(group);
		release(layout);
	}

	/* A depth view reads the depth aspect only, a stencil view the stencil one. */
	entry = texture_of(0, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D, 0);
	layout = make_layout(device, &entry, 1);
	value = value_of(0, depth_view);
	group = make_group(device, layout, &value, 1);
	if (layout == NULL || group == NULL)
		return;

	memset(&range, 0, sizeof(range));
	range.levels = 1;
	range.layers = 1;
	range.aspects = 2;
	webgpu_scope_clear(scope);
	error = webgpu_scope_add(scope, depth, &depth->track.shape, &range, WEBGPU_USE_ATTACHMENT, &conflict);
	error = webgpu_group_uses(group, scope, &conflict);
	test_check("a depth view leaves the stencil aspect alone", error == 0);
	range.aspects = 1;
	webgpu_scope_clear(scope);
	error = webgpu_scope_add(scope, depth, &depth->track.shape, &range, WEBGPU_USE_ATTACHMENT, &conflict);
	error = webgpu_group_uses(group, scope, &conflict);
	test_check("a depth view reads the depth aspect", error != 0 && conflict.added == WEBGPU_USE_SAMPLED);
	release(group);
	release(layout);

	/* A 3d view covers the whole depth, which is one layer of the record. */
	entry = storage_of(0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32FLOAT, WEBGPU_VIEW_3D);
	layout = make_layout(device, &entry, 1);
	value = value_of(0, solid);
	group = make_group(device, layout, &value, 1);
	if (layout == NULL || group == NULL)
		return;

	webgpu_scope_clear(scope);
	error = webgpu_group_uses(group, scope, &conflict);
	test_check("a 3d view is used whole", error == 0 && webgpu_scope_count(scope) == 1 && webgpu_scope_resource(scope, 0) == solid);
	release(group);
	release(layout);

	webgpu_scope_free(scope);
	release(level_one);
	release(depth_view);
	release(stencil_view);
	release(texture);
	release(solid);
	release(depth);
	release(device);
	test_check("the texture uses leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks what of a group can no longer be used: destroyed and mapped buffers and destroyed textures. */
static void
check_unfit(
	void)
{
	struct webgpu_layout_entry entries[3];
	struct webgpu_binding_value values[3];
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_buffer *mapped;
	struct webgpu_texture *texture;
	struct webgpu_sampler *sampler;
	struct webgpu_group *group;
	struct webgpu_group *with_mapped;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entries[0] = entry_of(0, WEBGPU_BINDING_SAMPLER);
	entries[1] = entry_of(1, WEBGPU_BINDING_UNIFORM);
	entries[2] = texture_of(2, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	layout = make_layout(device, entries, 3);
	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	sampler = make_sampler(device, WEBGPU_FILTER_NEAREST, WEBGPU_COMPARE_NONE);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (layout == NULL || buffer == NULL || sampler == NULL || texture == NULL || object == NULL)
		return;

	mapped = (struct webgpu_buffer *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = 64;
	descriptor.usage = WEBGPU_BUFFER_UNIFORM;
	descriptor.mapped = 1;
	webgpu_buffer_create(device, mapped, &descriptor);

	values[0] = value_of(0, sampler);
	values[1] = value_of(1, buffer);
	values[2] = value_of(2, texture);
	group = make_group(device, layout, values, 3);
	values[1] = value_of(1, mapped);
	with_mapped = make_group(device, layout, values, 3);
	if (group == NULL || with_mapped == NULL)
		return;

	test_check("a group of usable resources", webgpu_group_unfit(group) == NULL);
	test_check("a mapped buffer", webgpu_group_unfit(with_mapped) == &mapped->object);
	webgpu_texture_destroy(texture);
	test_check("a destroyed texture", webgpu_group_unfit(group) == &texture->object);
	webgpu_buffer_destroy(buffer);
	test_check("a destroyed buffer comes first", webgpu_group_unfit(group) == &buffer->object);

	release(group);
	release(with_mapped);
	release(layout);
	release(buffer);
	release(mapped);
	release(sampler);
	release(texture);
	release(device);
	test_check("the unfit checks leave nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks a view of a texture given directly that the backend cannot make: one error, an invalid group. */
static void
check_make_failure(
	void)
{
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout *layout;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_binding_value value;
	struct webgpu_group *group;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entry = texture_of(0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	layout = make_layout(device, &entry, 1);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	if (layout == NULL || texture == NULL)
		return;

	value = value_of(0, texture);
	null_fail(&fixture.null, NULL_MAKE, 1, ENOMEM);
	group = make_group(device, layout, &value, 1);
	test_check("the view that fails raises its own error only", group != NULL && group->object.invalid != 0 && fixture.reply_count == 1 && fixture.replies[0].error == WEBGPU_ERROR_MEMORY);
	release(group);
	release(layout);
	release(texture);
	release(device);
	test_check("the failure leaves nothing", fixture.null.alive == 0);
	test_close(&fixture);
}

/* Checks that the failure of any one allocation leaves nothing behind. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	/* Fails each allocation of the scenario in turn, until it runs through with none to fail. */
	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&fixture);
		test_allocation_fail(countdown);
		run_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&fixture);
		test_check("the backend keeps nothing after the groups", fixture.null.alive == 0);
		if (pending != 0)
			break;
	}

	test_check("the group scenario ran through", countdown < SWEEP_MOST && countdown > 10);
}

/*
 * Runs one session that makes groups of a buffer and of a texture given
 * directly, a refused one and a scope of one, ends them all, and leaves no
 * hold behind whatever fails.
 */
static void
run_scenario(
	void)
{
	struct webgpu_layout_entry entries[2];
	struct webgpu_binding_value values[2];
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	struct webgpu_buffer *buffer;
	struct webgpu_texture *texture;
	struct webgpu_group *group;
	struct webgpu_group *refused;
	struct webgpu_scope *scope;
	struct webgpu_conflict conflict;
	int error;

	/* The device; without it nothing is made. */
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	entries[0] = entry_of(0, WEBGPU_BINDING_UNIFORM);
	entries[1] = texture_of(1, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0);
	layout = make_layout(device, entries, 2);
	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	texture = make_texture(device, WEBGPU_FORMAT_RGBA8UNORM, 1, 1, BINDING);
	if (layout != NULL && buffer != NULL && texture != NULL) {
		values[0] = value_of(0, buffer);
		values[1] = value_of(1, texture);
		group = make_group(device, layout, values, 2);
		error = webgpu_scope_create(&scope);
		if (error == 0) {
			if (group != NULL && group->object.invalid == 0)
				webgpu_group_uses(group, scope, &conflict);
			webgpu_scope_free(scope);
		}

		values[1] = value_of(2, texture);
		refused = make_group(device, layout, values, 2);
		release(group);
		release(refused);
	}

	release(layout);
	release(buffer);
	release(texture);
	release(device);
}

/* Puts one command into the stream of a check. */
static void
put_command(
	struct webgpu_stream *stream,
	enum webgpu_op op,
	const void *command,
	size_t size,
	const struct webgpu_tail *tails,
	uint32_t count)
{
	struct webgpu_chunk *chunk;
	int error;

	error = webgpu_stream_put(stream, (uint32_t)op, command, size, tails, count, &chunk);
	test_check("a command goes into the stream", error == 0);
}

/* Runs every chunk of the stream of a check. */
static void
run_commands(
	struct webgpu_stream *stream)
{
	struct webgpu_chunk *chunk;
	struct webgpu_chunk *next;

	for (chunk = webgpu_stream_take(stream); chunk != NULL; chunk = next) {
		next = chunk->next;
		webgpu_dispatch(&fixture.session, chunk);
	}
}

/*
 * Checks the commands of the layouts and groups: what the page's memory holds
 * is copied into the stream, so changing it before the commands run changes
 * nothing.
 */
static void
check_commands(
	void)
{
	struct webgpu_command_group_layout layout_command;
	struct webgpu_command_pipeline_layout pipeline_command;
	struct webgpu_command_group group_command;
	struct webgpu_command_release release_command;
	struct webgpu_layout_entry entry;
	struct webgpu_binding_value value;
	struct webgpu_group_layout *groups[1];
	struct webgpu_stream stream;
	struct webgpu_tail tails[2];
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_group_layout *layout;
	struct webgpu_pipeline_layout *pipeline;
	struct webgpu_group *group;
	struct webgpu_object *handles[3];
	uint32_t index;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	buffer = make_buffer(device, 64, WEBGPU_BUFFER_UNIFORM);
	handles[0] = webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	handles[1] = webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	handles[2] = webgpu_object_make(WEBGPU_KIND_GROUP);
	if (buffer == NULL || handles[0] == NULL || handles[1] == NULL || handles[2] == NULL)
		return;

	layout = (struct webgpu_group_layout *)handles[0];
	pipeline = (struct webgpu_pipeline_layout *)handles[1];
	group = (struct webgpu_group *)handles[2];
	webgpu_stream_init(&stream);

	entry = entry_of(3, WEBGPU_BINDING_UNIFORM);
	memset(&layout_command, 0, sizeof(layout_command));
	layout_command.device = device;
	layout_command.layout = layout;
	layout_command.descriptor.entries = &entry;
	layout_command.descriptor.count = 1;
	tails[0].bytes = &entry;
	tails[0].size = sizeof(entry);
	tails[0].place = (uint32_t)(offsetof(struct webgpu_command_group_layout, descriptor) + offsetof(struct webgpu_group_layout_descriptor, entries));
	put_command(&stream, WEBGPU_OP_GROUP_LAYOUT, &layout_command, sizeof(layout_command), tails, 1);

	groups[0] = layout;
	memset(&pipeline_command, 0, sizeof(pipeline_command));
	pipeline_command.device = device;
	pipeline_command.layout = pipeline;
	pipeline_command.descriptor.groups = groups;
	pipeline_command.descriptor.count = 1;
	tails[0].bytes = groups;
	tails[0].size = sizeof(groups);
	tails[0].place = (uint32_t)(offsetof(struct webgpu_command_pipeline_layout, descriptor) + offsetof(struct webgpu_pipeline_layout_descriptor, groups));
	put_command(&stream, WEBGPU_OP_PIPELINE_LAYOUT, &pipeline_command, sizeof(pipeline_command), tails, 1);

	value = value_of(3, buffer);
	value.size = 32;
	memset(&group_command, 0, sizeof(group_command));
	group_command.device = device;
	group_command.group = group;
	group_command.layout = layout;
	group_command.values = &value;
	group_command.count = 1;
	group_command.label = "queued";
	tails[0].bytes = &value;
	tails[0].size = sizeof(value);
	tails[0].place = (uint32_t)offsetof(struct webgpu_command_group, values);
	tails[1].bytes = "queued";
	tails[1].size = 7;
	tails[1].place = (uint32_t)offsetof(struct webgpu_command_group, label);
	put_command(&stream, WEBGPU_OP_GROUP, &group_command, sizeof(group_command), tails, 2);

	/* The page's memory changes before the commands run. */
	entry.binding = 9;
	value.binding = 9;
	groups[0] = NULL;
	run_commands(&stream);
	test_check("the commands make the three", fixture.reply_count == 0 && layout->object.invalid == 0 && pipeline->object.invalid == 0 && group->object.invalid == 0);
	test_check("they are made of what the page gave when it asked", pipeline->groups[0] == layout && group->count == 1 && group->bound[0].entry->binding == 3 && group->bound[0].size == 32);
	test_check("the group has its label", group->object.label != NULL && strcmp(group->object.label, "queued") == 0);

	for (index = 0; index < 3U; index++) {
		release_command.object = handles[index];
		put_command(&stream, WEBGPU_OP_RELEASE, &release_command, sizeof(release_command), NULL, 0);
	}

	run_commands(&stream);
	release(buffer);
	release(device);
	test_check("the releases leave nothing", fixture.null.alive == 0 && fixture.reply_count == 0);
	test_close(&fixture);
}
