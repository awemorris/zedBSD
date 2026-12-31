/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the bind group layouts and pipeline layouts of WebGPU's device
 * layer: the rules of createBindGroupLayout and createPipelineLayout, the slots
 * against the limits, which layouts get the same shape number, and the failure
 * of each allocation.
 *
 * The default limits are those of the specification: 1000 bindings in a group,
 * 4 groups, 64 bytes of immediate data, 12 uniform and 8 storage buffers, 16
 * samplers, 16 sampled and 4 storage textures in a stage, 8 dynamic uniform and
 * 4 dynamic storage buffers in a pipeline layout.  A compatibility device has no
 * storage in the vertex stage and 4 storage buffers in the fragment one.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/layout-object.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	1000

/* How many entries the largest layouts of the checks have, and how many of them are made. */
#define LARGE_ENTRIES	1000U
#define LARGE_LAYOUTS	2000U

/* The most entries a check lists at once. */
#define ENTRIES_MOST	1024U

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

/* The entries a check builds. */
static struct webgpu_layout_entry entries[ENTRIES_MOST];

static struct webgpu_device *open_device(int compatibility);
static struct webgpu_device *open_with_features(uint32_t features);
static struct webgpu_device *open_second(uint64_t token);
static void release_device(struct webgpu_device *device);
static struct webgpu_layout_entry uniform_entry(uint32_t binding, uint32_t visibility);
static struct webgpu_layout_entry buffer_entry(uint32_t binding, uint32_t visibility, enum webgpu_binding_kind kind);
static struct webgpu_layout_entry sampler_entry(uint32_t binding, uint32_t visibility);
static struct webgpu_layout_entry texture_entry(uint32_t binding, uint32_t visibility, enum webgpu_sample_type sample, enum webgpu_view_dimension dimension, int multisampled);
static struct webgpu_layout_entry storage_entry(uint32_t binding, uint32_t visibility, enum webgpu_store_access access, enum webgpu_format format, enum webgpu_view_dimension dimension);
static struct webgpu_layout_entry external_entry(uint32_t binding, uint32_t visibility);
static uint32_t fill_entries(uint32_t first, uint32_t count, struct webgpu_layout_entry model);
static struct webgpu_group_layout *make_layout(struct webgpu_device *device, const struct webgpu_layout_entry *list, uint32_t count);
static struct webgpu_group_layout *make_owned(struct webgpu_device *device, const struct webgpu_layout_entry *list, uint32_t count, uint64_t exclusive);
static struct webgpu_pipeline_layout *make_pipeline(struct webgpu_device *device, struct webgpu_group_layout *const *groups, uint32_t count, uint32_t immediate_size);
static int made_valid(const struct webgpu_object *object);
static int made_refused(const struct webgpu_object *object);
static void expect_layout(const char *label, struct webgpu_device *device, const struct webgpu_layout_entry *list, uint32_t count, int allowed);
static void expect_one(const char *label, struct webgpu_device *device, struct webgpu_layout_entry entry, int allowed);
static void expect_pipeline(const char *label, struct webgpu_device *device, struct webgpu_group_layout *const *groups, uint32_t count, uint32_t immediate_size, int allowed);
static void release_group(struct webgpu_group_layout *layout);
static void release_pipeline(struct webgpu_pipeline_layout *layout);
static void check_bindings(void);
static void check_label_named(struct webgpu_device *device);
static void check_members(void);
static void check_vertex(void);
static void check_multisampled(void);
static void check_storage_views(void);
static void check_storage_formats(void);
static void check_storage_bgra(void);
static int format_stores_both(enum webgpu_format format);
static int format_stores(enum webgpu_format format);
static void check_slots(void);
static void check_slots_stages(void);
static void check_slots_external(void);
static void check_slots_compatibility(void);
static void check_dynamic(void);
static void check_pipeline_groups(void);
static void check_pipeline_slots(void);
static void check_holds(void);
static void check_shapes(void);
static void check_lost(void);
static void check_large(void);
static void check_memory(void);
static void run_layout_scenario(void);

/*
 * Runs the checks of the layouts.
 */
void
test_layout_cases(
	void)
{
	/* Each rule in turn. */
	check_bindings();
	check_members();
	check_vertex();
	check_multisampled();
	check_storage_views();
	check_storage_formats();
	check_storage_bgra();
	check_slots();
	check_slots_stages();
	check_slots_external();
	check_slots_compatibility();
	check_dynamic();
	check_pipeline_groups();
	check_pipeline_slots();
	check_holds();
	check_shapes();
	check_lost();
	check_large();
	check_memory();
}

/* Prepares a session with one open device and no replies kept. */
static struct webgpu_device *
open_device(
	int compatibility)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	test_open(&fixture);

	/* The page's handle. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	/* A device with the defaults of its level, whose token is 1. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.compatibility = compatibility;
	webgpu_device_open(&fixture.session, device, 1, 1, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* The same for a core device with some features of an adapter that has them. */
static struct webgpu_device *
open_with_features(
	uint32_t features)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	test_open(&fixture);
	fixture.session.features |= features;

	/* The page's handle. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	/* A device that asked for the features. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.features = features;
	webgpu_device_open(&fixture.session, device, 1, 1, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Opens one more device in the session of the fixture. */
static struct webgpu_device *
open_second(
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	/* The page's handle. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&fixture.session, device, token, token, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Releases the page's hold of a device. */
static void
release_device(
	struct webgpu_device *device)
{
	/* The handle is the object at the start of the device. */
	webgpu_object_release(&device->object);
}

/* A uniform buffer entry, as a page writes {buffer: {}}. */
static struct webgpu_layout_entry
uniform_entry(
	uint32_t binding,
	uint32_t visibility)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(binding, visibility, WEBGPU_BINDING_UNIFORM);
	return entry;
}

/* A buffer entry of one of the three types. */
static struct webgpu_layout_entry
buffer_entry(
	uint32_t binding,
	uint32_t visibility,
	enum webgpu_binding_kind kind)
{
	struct webgpu_layout_entry entry;

	memset(&entry, 0, sizeof(entry));
	entry.binding = binding;
	entry.visibility = visibility;
	entry.kind = (uint8_t)kind;
	entry.named = 1;
	return entry;
}

/* A filtering sampler entry. */
static struct webgpu_layout_entry
sampler_entry(
	uint32_t binding,
	uint32_t visibility)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(binding, visibility, WEBGPU_BINDING_SAMPLER);
	entry.sampler = WEBGPU_SAMPLER_BINDING_FILTERING;
	return entry;
}

/* A texture entry. */
static struct webgpu_layout_entry
texture_entry(
	uint32_t binding,
	uint32_t visibility,
	enum webgpu_sample_type sample,
	enum webgpu_view_dimension dimension,
	int multisampled)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(binding, visibility, WEBGPU_BINDING_TEXTURE);
	entry.sample = (uint8_t)sample;
	entry.dimension = (uint8_t)dimension;
	entry.multisampled = (uint8_t)multisampled;
	return entry;
}

/* A storage texture entry. */
static struct webgpu_layout_entry
storage_entry(
	uint32_t binding,
	uint32_t visibility,
	enum webgpu_store_access access,
	enum webgpu_format format,
	enum webgpu_view_dimension dimension)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(binding, visibility, WEBGPU_BINDING_STORAGE_TEXTURE);
	entry.access = (uint8_t)access;
	entry.format = (uint32_t)format;
	entry.dimension = (uint8_t)dimension;
	return entry;
}

/* An external texture entry. */
static struct webgpu_layout_entry
external_entry(
	uint32_t binding,
	uint32_t visibility)
{
	struct webgpu_layout_entry entry;

	entry = buffer_entry(binding, visibility, WEBGPU_BINDING_EXTERNAL);
	return entry;
}

/* Writes count copies of an entry after the first ones of the list, numbered from their places; returns how many there now are. */
static uint32_t
fill_entries(
	uint32_t first,
	uint32_t count,
	struct webgpu_layout_entry model)
{
	uint32_t index;

	/* Each copy takes the binding of its place. */
	for (index = first; index < first + count; index++) {
		entries[index] = model;
		entries[index].binding = index;
	}

	return first + count;
}

/* Makes a layout as createBindGroupLayout does; NULL without memory. */
static struct webgpu_group_layout *
make_layout(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *list,
	uint32_t count)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *layout;

	/* The page's handle. */
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (layout == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = list;
	descriptor.count = count;
	webgpu_group_layout_create(device, layout, &descriptor);
	return layout;
}

/* Makes the default layout of a pipeline, which belongs to it. */
static struct webgpu_group_layout *
make_owned(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *list,
	uint32_t count,
	uint64_t exclusive)
{
	struct webgpu_group_layout *layout;
	char text[WEBGPU_ERROR_ROOM];
	int error;

	/* The handle of the pipeline's getBindGroupLayout. */
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (layout == NULL)
		return NULL;

	error = webgpu_group_layout_make(device, layout, list, count, exclusive, text, sizeof(text));
	test_check("a default layout is made", error == 0);
	return layout;
}

/* Makes a pipeline layout as createPipelineLayout does; NULL without memory. */
static struct webgpu_pipeline_layout *
make_pipeline(
	struct webgpu_device *device,
	struct webgpu_group_layout *const *groups,
	uint32_t count,
	uint32_t immediate_size)
{
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_pipeline_layout *layout;

	/* The page's handle. */
	layout = (struct webgpu_pipeline_layout *)webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
	if (layout == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.groups = groups;
	descriptor.count = count;
	descriptor.immediate_size = immediate_size;
	webgpu_pipeline_layout_create(device, layout, &descriptor);
	return layout;
}

/* Tells whether the last creation made a valid object and raised nothing. */
static int
made_valid(
	const struct webgpu_object *object)
{
	/* No error was sent. */
	if (fixture.reply_count != 0)
		return 0;

	/* The object is usable. */
	if (object->invalid != 0)
		return 0;

	return 1;
}

/* Tells whether the last creation was refused with one validation error. */
static int
made_refused(
	const struct webgpu_object *object)
{
	/* The object is invalid. */
	if (object->invalid == 0)
		return 0;

	/* One uncaptured validation error of the device. */
	if (fixture.reply_count != 1)
		return 0;
	if (fixture.replies[0].kind != WEBGPU_REPLY_ERROR)
		return 0;
	if (fixture.replies[0].error != WEBGPU_ERROR_VALIDATION)
		return 0;

	return 1;
}

/* Makes a layout of a list of entries and checks whether the rules allow it. */
static void
expect_layout(
	const char *label,
	struct webgpu_device *device,
	const struct webgpu_layout_entry *list,
	uint32_t count,
	int allowed)
{
	struct webgpu_group_layout *layout;
	int right;

	test_forget_replies(&fixture);
	layout = make_layout(device, list, count);
	if (layout == NULL) {
		test_check(label, 0);
		return;
	}

	/* Valid with no error, or invalid with one error. */
	if (allowed != 0)
		right = made_valid(&layout->object);
	else
		right = made_refused(&layout->object);

	test_check(label, right);
	test_forget_replies(&fixture);
	release_group(layout);
}

/* The same for a layout of one entry. */
static void
expect_one(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_layout_entry entry,
	int allowed)
{
	expect_layout(label, device, &entry, 1, allowed);
}

/* Makes a pipeline layout and checks whether the rules allow it. */
static void
expect_pipeline(
	const char *label,
	struct webgpu_device *device,
	struct webgpu_group_layout *const *groups,
	uint32_t count,
	uint32_t immediate_size,
	int allowed)
{
	struct webgpu_pipeline_layout *layout;
	int right;

	test_forget_replies(&fixture);
	layout = make_pipeline(device, groups, count, immediate_size);
	if (layout == NULL) {
		test_check(label, 0);
		return;
	}

	/* Valid with no error, or invalid with one error. */
	if (allowed != 0)
		right = made_valid(&layout->object);
	else
		right = made_refused(&layout->object);

	test_check(label, right);
	test_forget_replies(&fixture);
	release_pipeline(layout);
}

/* Releases the page's hold of a group layout. */
static void
release_group(
	struct webgpu_group_layout *layout)
{
	webgpu_object_release(&layout->object);
}

/* Releases the page's hold of a pipeline layout. */
static void
release_pipeline(
	struct webgpu_pipeline_layout *layout)
{
	webgpu_object_release(&layout->object);
}

/* The bindings are unique, below the limit and found again in order. */
static void
check_bindings(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	const struct webgpu_layout_entry *found;
	uint32_t count;

	device = open_device(0);

	/* No entry at all is a layout. */
	expect_layout("an empty layout", device, NULL, 0, 1);

	entries[0] = uniform_entry(0, 0);
	entries[1] = uniform_entry(1, 0);
	expect_layout("two bindings", device, entries, 2, 1);
	entries[1] = uniform_entry(0, 0);
	expect_layout("a binding given twice", device, entries, 2, 0);

	/* The limit is 1000, so 999 is the last binding. */
	expect_one("binding 999", device, uniform_entry(999, 0), 1);
	expect_one("binding 1000", device, uniform_entry(1000, 0), 0);
	count = fill_entries(0, 1000, uniform_entry(0, 0));
	expect_layout("1000 entries", device, entries, count, 1);
	count = fill_entries(0, 1001, uniform_entry(0, 0));
	expect_layout("1001 entries", device, entries, count, 0);

	/* Entries given out of order are kept in order. */
	entries[0] = uniform_entry(5, 0);
	entries[1] = uniform_entry(1, 0);
	entries[2] = uniform_entry(3, 0);
	layout = make_layout(device, entries, 3);
	test_check("unordered entries make a layout", made_valid(&layout->object));
	test_check("the entries are sorted", layout->entries[0].binding == 1 && layout->entries[1].binding == 3 && layout->entries[2].binding == 5);
	found = webgpu_layout_find(layout, 1);
	test_check("the first is found", found != NULL && found->binding == 1);
	found = webgpu_layout_find(layout, 3);
	test_check("the middle is found", found != NULL && found->binding == 3);
	found = webgpu_layout_find(layout, 5);
	test_check("the last is found", found != NULL && found->binding == 5);
	test_check("a binding below is not found", webgpu_layout_find(layout, 0) == NULL);
	test_check("a binding between is not found", webgpu_layout_find(layout, 2) == NULL);
	test_check("a binding above is not found", webgpu_layout_find(layout, 6) == NULL);

	release_group(layout);

	check_label_named(device);
	release_device(device);
	test_close(&fixture);
}

/* The message of an error names the layout with its label. */
static void
check_label_named(
	struct webgpu_device *device)
{
	struct webgpu_group_layout_descriptor descriptor;
	struct webgpu_group_layout *layout;

	entries[0] = uniform_entry(1000, 0);
	layout = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	if (layout == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.entries = entries;
	descriptor.count = 1;
	descriptor.label = "L";
	test_forget_replies(&fixture);
	webgpu_group_layout_create(device, layout, &descriptor);
	test_check("the error names the layout", made_refused(&layout->object) && strstr(fixture.replies[0].text, "[BindGroupLayout \"L\"]") != NULL);
	test_forget_replies(&fixture);
	release_group(layout);
}

/* Exactly one member, and only known stages. */
static void
check_members(
	void)
{
	struct webgpu_device *device;
	struct webgpu_layout_entry entry;

	device = open_device(0);

	entry = uniform_entry(0, 0);
	entry.named = 0;
	expect_one("no member", device, entry, 0);
	entry.named = 2;
	expect_one("two members", device, entry, 0);
	entry.named = 1;
	entry.kind = WEBGPU_BINDING_NONE;
	expect_one("no kind", device, entry, 0);

	/* A visibility of nothing and of every stage are right; an unknown bit is not. */
	expect_one("visible to nothing", device, uniform_entry(0, 0), 1);
	expect_one("visible to the vertex stage", device, uniform_entry(0, WEBGPU_STAGE_VERTEX), 1);
	expect_one("visible to the fragment stage", device, uniform_entry(0, WEBGPU_STAGE_FRAGMENT), 1);
	expect_one("visible to the compute stage", device, uniform_entry(0, WEBGPU_STAGE_COMPUTE), 1);
	expect_one("visible to every stage", device, uniform_entry(0, 7), 1);
	expect_one("an unknown stage", device, uniform_entry(0, 8), 0);

	release_device(device);
	test_close(&fixture);
}

/* What the vertex stage cannot see. */
static void
check_vertex(
	void)
{
	struct webgpu_device *device;
	struct webgpu_layout_entry entry;

	device = open_device(0);

	expect_one("vertex uniform", device, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_UNIFORM), 1);
	expect_one("vertex read-only storage", device, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_STORAGE_READ), 1);
	expect_one("vertex storage", device, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_STORAGE), 0);
	expect_one("fragment storage", device, buffer_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_BINDING_STORAGE), 1);
	expect_one("compute storage", device, buffer_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_BINDING_STORAGE), 1);

	entry = storage_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D);
	expect_one("vertex write-only storage texture", device, entry, 0);
	entry.access = WEBGPU_ACCESS_READ_WRITE;
	expect_one("vertex read-write storage texture", device, entry, 0);
	entry.access = WEBGPU_ACCESS_READ_ONLY;
	expect_one("vertex read-only storage texture", device, entry, 1);
	entry.visibility = WEBGPU_STAGE_FRAGMENT;
	entry.access = WEBGPU_ACCESS_WRITE_ONLY;
	expect_one("fragment write-only storage texture", device, entry, 1);

	release_device(device);
	test_close(&fixture);
}

/* A multisampled texture is 2d and not of filtered floats. */
static void
check_multisampled(
	void)
{
	struct webgpu_device *device;

	device = open_device(0);

	expect_one("multisampled unfilterable", device, texture_entry(0, 0, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D, 1), 1);
	expect_one("multisampled depth", device, texture_entry(0, 0, WEBGPU_SAMPLE_DEPTH, WEBGPU_VIEW_2D, 1), 1);
	expect_one("multisampled sint", device, texture_entry(0, 0, WEBGPU_SAMPLE_SINT, WEBGPU_VIEW_2D, 1), 1);
	expect_one("multisampled uint", device, texture_entry(0, 0, WEBGPU_SAMPLE_UINT, WEBGPU_VIEW_2D, 1), 1);
	expect_one("multisampled float", device, texture_entry(0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 1), 0);
	expect_one("multisampled 2d array", device, texture_entry(0, 0, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_VIEW_2D_ARRAY, 1), 0);
	expect_one("multisampled cube", device, texture_entry(0, 0, WEBGPU_SAMPLE_DEPTH, WEBGPU_VIEW_CUBE, 1), 0);
	expect_one("single sampled float cube", device, texture_entry(0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_CUBE, 0), 1);

	release_device(device);
	test_close(&fixture);
}

/* A storage texture is not a cube. */
static void
check_storage_views(
	void)
{
	struct webgpu_device *device;
	struct webgpu_layout_entry entry;

	device = open_device(0);

	entry = storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_1D);
	expect_one("1d storage", device, entry, 1);
	entry.dimension = WEBGPU_VIEW_2D;
	expect_one("2d storage", device, entry, 1);
	entry.dimension = WEBGPU_VIEW_2D_ARRAY;
	expect_one("2d array storage", device, entry, 1);
	entry.dimension = WEBGPU_VIEW_3D;
	expect_one("3d storage", device, entry, 1);
	entry.dimension = WEBGPU_VIEW_CUBE;
	expect_one("cube storage", device, entry, 0);
	entry.dimension = WEBGPU_VIEW_CUBE_ARRAY;
	expect_one("cube array storage", device, entry, 0);

	release_device(device);
	test_close(&fixture);
}

/* The formats a core device stores into by reading and writing at once: the three of one 32 bit part. */
static int
format_stores_both(
	enum webgpu_format format)
{
	if (format == WEBGPU_FORMAT_R32UINT)
		return 1;
	if (format == WEBGPU_FORMAT_R32SINT)
		return 1;
	if (format == WEBGPU_FORMAT_R32FLOAT)
		return 1;

	return 0;
}

/* The formats a core device stores into by writing only or reading only, with no feature, from the table of the specification. */
static int
format_stores(
	enum webgpu_format format)
{
	int both;

	both = format_stores_both(format);
	if (both != 0)
		return 1;

	switch (format) {
	case WEBGPU_FORMAT_RGBA8UNORM:
	case WEBGPU_FORMAT_RGBA8SNORM:
	case WEBGPU_FORMAT_RGBA8UINT:
	case WEBGPU_FORMAT_RGBA8SINT:
	case WEBGPU_FORMAT_RGBA16UINT:
	case WEBGPU_FORMAT_RGBA16SINT:
	case WEBGPU_FORMAT_RGBA16FLOAT:
	case WEBGPU_FORMAT_RG32UINT:
	case WEBGPU_FORMAT_RG32SINT:
	case WEBGPU_FORMAT_RG32FLOAT:
	case WEBGPU_FORMAT_RGBA32UINT:
	case WEBGPU_FORMAT_RGBA32SINT:
	case WEBGPU_FORMAT_RGBA32FLOAT:
		return 1;
	default:
		break;
	}

	return 0;
}

/* Every format with every access. */
static void
check_storage_formats(
	void)
{
	static const enum webgpu_store_access accesses[] = {
		WEBGPU_ACCESS_WRITE_ONLY,
		WEBGPU_ACCESS_READ_ONLY,
		WEBGPU_ACCESS_READ_WRITE
	};
	struct webgpu_device *device;
	struct webgpu_layout_entry entry;
	char label[96];
	uint32_t format;
	uint32_t access;
	int allowed;

	device = open_device(0);

	/* A value that is no format is never stored into. */
	expect_one("no format", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_2D), 0);
	expect_one("a value past the formats", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_COUNT, WEBGPU_VIEW_2D), 0);

	for (format = 1; format < WEBGPU_FORMAT_COUNT; format++) {
		for (access = 0; access < 3; access++) {
			if (accesses[access] == WEBGPU_ACCESS_READ_WRITE)
				allowed = format_stores_both((enum webgpu_format)format);
			else
				allowed = format_stores((enum webgpu_format)format);

			snprintf(label, sizeof(label), "storage format %u access %u", (unsigned int)format, (unsigned int)accesses[access]);
			entry = storage_entry(0, 0, accesses[access], (enum webgpu_format)format, WEBGPU_VIEW_2D);
			expect_one(label, device, entry, allowed);
		}
	}

	release_device(device);

	/* A compatibility device does not store into the pairs of 32 bit parts. */
	test_close(&fixture);
	device = open_device(1);
	expect_one("compatibility rg32float", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RG32FLOAT, WEBGPU_VIEW_2D), 0);
	expect_one("compatibility rgba8unorm", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_VIEW_2D), 1);
	expect_one("compatibility r32float both", device, storage_entry(0, 0, WEBGPU_ACCESS_READ_WRITE, WEBGPU_FORMAT_R32FLOAT, WEBGPU_VIEW_2D), 1);
	release_device(device);
	test_close(&fixture);
}

/* bgra8unorm is stored into with its feature, by writing only. */
static void
check_storage_bgra(
	void)
{
	struct webgpu_device *device;

	device = open_device(0);
	expect_one("bgra8unorm without its feature", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_VIEW_2D), 0);
	release_device(device);
	test_close(&fixture);

	device = open_with_features(WEBGPU_FEATURE_BGRA8_STORAGE);
	expect_one("bgra8unorm written", device, storage_entry(0, 0, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_VIEW_2D), 1);
	expect_one("bgra8unorm read", device, storage_entry(0, 0, WEBGPU_ACCESS_READ_ONLY, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_VIEW_2D), 0);
	expect_one("bgra8unorm both", device, storage_entry(0, 0, WEBGPU_ACCESS_READ_WRITE, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_VIEW_2D), 0);
	release_device(device);
	test_close(&fixture);
}

/* Each limit of one stage, at it and one past it. */
static void
check_slots(
	void)
{
	struct webgpu_device *device;
	uint32_t count;

	device = open_device(0);

	count = fill_entries(0, 12, uniform_entry(0, WEBGPU_STAGE_COMPUTE));
	expect_layout("12 uniform buffers", device, entries, count, 1);
	count = fill_entries(0, 13, uniform_entry(0, WEBGPU_STAGE_COMPUTE));
	expect_layout("13 uniform buffers", device, entries, count, 0);

	count = fill_entries(0, 8, buffer_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_BINDING_STORAGE));
	expect_layout("8 storage buffers", device, entries, count, 1);
	count = fill_entries(0, 9, buffer_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_BINDING_STORAGE));
	expect_layout("9 storage buffers", device, entries, count, 0);

	count = fill_entries(0, 16, sampler_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("16 samplers", device, entries, count, 1);
	count = fill_entries(0, 17, sampler_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("17 samplers", device, entries, count, 0);

	count = fill_entries(0, 16, texture_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0));
	expect_layout("16 textures", device, entries, count, 1);
	count = fill_entries(0, 17, texture_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0));
	expect_layout("17 textures", device, entries, count, 0);

	count = fill_entries(0, 4, storage_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D));
	expect_layout("4 storage textures", device, entries, count, 1);
	count = fill_entries(0, 5, storage_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D));
	expect_layout("5 storage textures", device, entries, count, 0);

	/* What no stage sees takes no slot of a stage. */
	count = fill_entries(0, 100, uniform_entry(0, 0));
	expect_layout("100 uniform buffers no stage sees", device, entries, count, 1);

	release_device(device);
	test_close(&fixture);
}

/* The stages are counted apart, and the vertex and fragment stages have their storage limits. */
static void
check_slots_stages(
	void)
{
	struct webgpu_device *device;
	uint32_t count;

	device = open_device(0);

	count = fill_entries(0, 8, buffer_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_BINDING_STORAGE_READ));
	count = fill_entries(count, 8, buffer_entry(0, WEBGPU_STAGE_COMPUTE, WEBGPU_BINDING_STORAGE_READ));
	expect_layout("8 storage buffers in each of two stages", device, entries, count, 1);
	count = fill_entries(0, 8, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_STORAGE_READ));
	expect_layout("8 storage buffers in the vertex stage", device, entries, count, 1);
	count = fill_entries(0, 9, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_STORAGE_READ));
	expect_layout("9 storage buffers in the vertex stage", device, entries, count, 0);
	count = fill_entries(0, 9, buffer_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_BINDING_STORAGE));
	expect_layout("9 storage buffers in the fragment stage", device, entries, count, 0);
	count = fill_entries(0, 5, storage_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_ACCESS_READ_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D));
	expect_layout("5 storage textures in the vertex stage", device, entries, count, 0);
	count = fill_entries(0, 5, storage_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_ACCESS_WRITE_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D));
	expect_layout("5 storage textures in the fragment stage", device, entries, count, 0);

	release_device(device);
	test_close(&fixture);
}

/* An external texture takes four textures, a sampler and a uniform buffer. */
static void
check_slots_external(
	void)
{
	struct webgpu_device *device;
	uint32_t count;

	device = open_device(0);

	count = fill_entries(0, 4, external_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("4 external textures", device, entries, count, 1);
	count = fill_entries(0, 5, external_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("5 external textures", device, entries, count, 0);

	count = fill_entries(0, 4, external_entry(0, WEBGPU_STAGE_FRAGMENT));
	count = fill_entries(count, 1, texture_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0));
	expect_layout("4 external textures and a texture", device, entries, count, 0);

	count = fill_entries(0, 4, external_entry(0, WEBGPU_STAGE_FRAGMENT));
	count = fill_entries(count, 12, sampler_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("4 external textures and 12 samplers", device, entries, count, 1);
	count = fill_entries(count, 1, sampler_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("4 external textures and 13 samplers", device, entries, count, 0);

	count = fill_entries(0, 4, external_entry(0, WEBGPU_STAGE_FRAGMENT));
	count = fill_entries(count, 8, uniform_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("4 external textures and 8 uniform buffers", device, entries, count, 1);
	count = fill_entries(count, 1, uniform_entry(0, WEBGPU_STAGE_FRAGMENT));
	expect_layout("4 external textures and 9 uniform buffers", device, entries, count, 0);

	release_device(device);
	test_close(&fixture);
}

/* A compatibility device has no storage in the vertex stage. */
static void
check_slots_compatibility(
	void)
{
	struct webgpu_device *device;
	uint32_t count;

	device = open_device(1);

	expect_one("compatibility vertex storage buffer", device, buffer_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_BINDING_STORAGE_READ), 0);
	expect_one("compatibility vertex storage texture", device, storage_entry(0, WEBGPU_STAGE_VERTEX, WEBGPU_ACCESS_READ_ONLY, WEBGPU_FORMAT_R32UINT, WEBGPU_VIEW_2D), 0);
	count = fill_entries(0, 4, buffer_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_BINDING_STORAGE_READ));
	expect_layout("compatibility 4 fragment storage buffers", device, entries, count, 1);
	count = fill_entries(0, 5, buffer_entry(0, WEBGPU_STAGE_FRAGMENT, WEBGPU_BINDING_STORAGE_READ));
	expect_layout("compatibility 5 fragment storage buffers", device, entries, count, 0);

	release_device(device);
	test_close(&fixture);
}

/* The dynamic offsets of the uniform and storage buffers. */
static void
check_dynamic(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	struct webgpu_layout_entry entry;
	uint32_t count;

	device = open_device(0);

	/* Visible to no stage, so that only the dynamic limits are in question. */
	entry = uniform_entry(0, 0);
	entry.dynamic = 1;
	count = fill_entries(0, 8, entry);
	expect_layout("8 dynamic uniform buffers", device, entries, count, 1);
	count = fill_entries(0, 9, entry);
	expect_layout("9 dynamic uniform buffers", device, entries, count, 0);

	entry = buffer_entry(0, 0, WEBGPU_BINDING_STORAGE);
	entry.dynamic = 1;
	count = fill_entries(0, 4, entry);
	expect_layout("4 dynamic storage buffers", device, entries, count, 1);
	count = fill_entries(0, 5, entry);
	expect_layout("5 dynamic storage buffers", device, entries, count, 0);

	/* Read-only storage buffers are storage buffers, so they take the same dynamic slots. */
	entry = buffer_entry(0, 0, WEBGPU_BINDING_STORAGE_READ);
	entry.dynamic = 1;
	count = fill_entries(0, 4, entry);
	expect_layout("4 dynamic read-only storage buffers", device, entries, count, 1);
	count = fill_entries(0, 5, entry);
	expect_layout("5 dynamic read-only storage buffers", device, entries, count, 0);

	/* The count of dynamic offsets is over every buffer type. */
	entries[0] = uniform_entry(0, 0);
	entries[0].dynamic = 1;
	entries[1] = uniform_entry(1, 0);
	entries[1].dynamic = 1;
	entries[2] = buffer_entry(2, 0, WEBGPU_BINDING_STORAGE);
	entries[2].dynamic = 1;
	entries[3] = buffer_entry(3, 0, WEBGPU_BINDING_STORAGE_READ);
	entries[3].dynamic = 1;
	entries[4] = uniform_entry(4, 0);
	layout = make_layout(device, entries, 5);
	test_check("four dynamic offsets", layout->dynamic_count == 4);
	release_group(layout);

	release_device(device);
	test_close(&fixture);
}

/* Which group layouts a pipeline layout takes. */
static void
check_pipeline_groups(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_group_layout *groups[6];
	struct webgpu_group_layout *one;
	struct webgpu_group_layout *empty;
	struct webgpu_group_layout *owned;
	struct webgpu_group_layout *broken;
	struct webgpu_group_layout *foreign;
	struct webgpu_pipeline_layout *layout;
	uint32_t index;

	device = open_device(0);
	other = open_second(2);
	entries[0] = uniform_entry(0, WEBGPU_STAGE_COMPUTE);
	one = make_layout(device, entries, 1);
	empty = make_layout(device, NULL, 0);
	owned = make_owned(device, entries, 1, 7);
	foreign = make_layout(other, entries, 1);
	entries[1] = uniform_entry(0, 0);
	broken = make_layout(device, entries, 2);
	test_forget_replies(&fixture);
	for (index = 0; index < 6; index++)
		groups[index] = one;

	expect_pipeline("no group", device, NULL, 0, 0, 1);
	expect_pipeline("4 groups", device, groups, 4, 0, 1);
	expect_pipeline("5 groups", device, groups, 5, 0, 0);
	for (index = 0; index < 6; index++)
		groups[index] = NULL;
	expect_pipeline("5 null groups", device, groups, 5, 0, 0);

	/* The trailing nulls are not counted. */
	groups[0] = one;
	layout = make_pipeline(device, groups, 3, 0);
	test_check("trailing nulls", made_valid(&layout->object) && layout->count == 1 && layout->groups[0] == one && layout->groups[1] == NULL);
	release_pipeline(layout);
	groups[0] = NULL;
	layout = make_pipeline(device, groups, 2, 0);
	test_check("only nulls", made_valid(&layout->object) && layout->count == 0);
	release_pipeline(layout);

	/* An empty layout stands for no layout at all. */
	groups[0] = empty;
	layout = make_pipeline(device, groups, 1, 0);
	test_check("an empty group", made_valid(&layout->object) && layout->count == 0 && layout->groups[0] == NULL);
	release_pipeline(layout);
	groups[1] = one;
	layout = make_pipeline(device, groups, 2, 0);
	test_check("an empty group first", made_valid(&layout->object) && layout->count == 2 && layout->groups[0] == NULL && layout->groups[1] == one);
	release_pipeline(layout);

	groups[0] = owned;
	groups[1] = NULL;
	expect_pipeline("a default layout", device, groups, 1, 0, 0);
	groups[0] = broken;
	expect_pipeline("an invalid layout", device, groups, 1, 0, 0);
	groups[0] = foreign;
	expect_pipeline("a layout of another device", device, groups, 1, 0, 0);

	/* The immediate data is at most 64 bytes, in words of four. */
	expect_pipeline("immediate 4", device, NULL, 0, 4, 1);
	expect_pipeline("immediate 64", device, NULL, 0, 64, 1);
	expect_pipeline("immediate 68", device, NULL, 0, 68, 0);
	expect_pipeline("immediate 6", device, NULL, 0, 6, 0);
	layout = make_pipeline(device, NULL, 0, 32);
	test_check("the immediate size is kept", made_valid(&layout->object) && layout->immediate_size == 32);
	release_pipeline(layout);

	release_group(one);
	release_group(empty);
	release_group(owned);
	release_group(broken);
	release_group(foreign);
	release_device(other);
	release_device(device);
	test_check("no shape is left", fixture.session.shapes.count == 0);
	test_close(&fixture);
}

/* The slots of all the groups count together. */
static void
check_pipeline_slots(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *six;
	struct webgpu_group_layout *seven;
	struct webgpu_group_layout *dynamic_four;
	struct webgpu_group_layout *dynamic_five;
	struct webgpu_group_layout *groups[2];
	struct webgpu_layout_entry entry;
	uint32_t count;

	device = open_device(0);
	count = fill_entries(0, 6, uniform_entry(0, WEBGPU_STAGE_COMPUTE));
	six = make_layout(device, entries, count);
	count = fill_entries(0, 7, uniform_entry(0, WEBGPU_STAGE_COMPUTE));
	seven = make_layout(device, entries, count);
	entry = uniform_entry(0, 0);
	entry.dynamic = 1;
	count = fill_entries(0, 4, entry);
	dynamic_four = make_layout(device, entries, count);
	count = fill_entries(0, 5, entry);
	dynamic_five = make_layout(device, entries, count);
	test_forget_replies(&fixture);

	groups[0] = six;
	groups[1] = six;
	expect_pipeline("6 and 6 uniform buffers", device, groups, 2, 0, 1);
	groups[0] = seven;
	expect_pipeline("7 and 6 uniform buffers", device, groups, 2, 0, 0);
	groups[0] = dynamic_four;
	groups[1] = dynamic_four;
	expect_pipeline("4 and 4 dynamic uniform buffers", device, groups, 2, 0, 1);
	groups[1] = dynamic_five;
	expect_pipeline("4 and 5 dynamic uniform buffers", device, groups, 2, 0, 0);

	release_group(six);
	release_group(seven);
	release_group(dynamic_four);
	release_group(dynamic_five);
	release_device(device);
	test_close(&fixture);
}

/* A pipeline layout keeps its group layouts, and the last hold takes all of them. */
static void
check_holds(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;

	device = open_device(0);
	entries[0] = uniform_entry(0, 0);
	group = make_layout(device, entries, 1);
	layout = make_pipeline(device, &group, 1, 0);
	test_check("the group has two holds", group->object.holds == 2);
	release_group(group);
	test_check("the shape stays with the pipeline layout", fixture.session.shapes.count == 1);
	release_pipeline(layout);
	test_check("the shape goes with the last hold", fixture.session.shapes.count == 0);
	release_device(device);
	test_close(&fixture);
}

/* Which layouts share a shape number. */
static void
check_shapes(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_group_layout *first;
	struct webgpu_group_layout *reordered;
	struct webgpu_group_layout *least;
	struct webgpu_group_layout *visibility;
	struct webgpu_group_layout *owned;
	struct webgpu_group_layout *stale;
	struct webgpu_group_layout *elsewhere;
	struct webgpu_group_layout *longer;
	struct webgpu_layout_entry list[3];

	device = open_device(0);
	other = open_second(2);
	list[0] = uniform_entry(1, WEBGPU_STAGE_COMPUTE);
	list[1] = sampler_entry(2, WEBGPU_STAGE_FRAGMENT);
	list[2] = uniform_entry(3, 0);
	first = make_layout(device, list, 2);
	list[2] = list[0];
	list[0] = list[1];
	list[1] = list[2];
	reordered = make_layout(device, list, 2);
	test_check("the order of the entries does not matter", first->shape_id != 0 && first->shape_id == reordered->shape_id);

	list[0] = uniform_entry(1, WEBGPU_STAGE_COMPUTE);
	list[1] = sampler_entry(2, WEBGPU_STAGE_FRAGMENT);
	list[0].least = 16;
	least = make_layout(device, list, 2);
	test_check("minBindingSize makes another shape", least->shape_id != first->shape_id);
	list[0].least = 0;
	list[0].visibility = WEBGPU_STAGE_COMPUTE | WEBGPU_STAGE_FRAGMENT;
	visibility = make_layout(device, list, 2);
	test_check("visibility makes another shape", visibility->shape_id != first->shape_id);
	list[0].visibility = WEBGPU_STAGE_COMPUTE;
	owned = make_owned(device, list, 2, 5);
	test_check("a pipeline's layout has another shape", owned->shape_id != first->shape_id);
	longer = make_layout(device, list, 1);
	test_check("fewer entries make another shape", longer->shape_id != first->shape_id);

	/* Members that the kind does not use are not part of the shape. */
	list[0].format = 3;
	list[0].access = WEBGPU_ACCESS_READ_WRITE;
	list[0].sample = WEBGPU_SAMPLE_UINT;
	list[1].dynamic = 1;
	list[1].least = 99;
	stale = make_layout(device, list, 2);
	test_check("unused members do not matter", stale->shape_id == first->shape_id);

	list[0] = uniform_entry(1, WEBGPU_STAGE_COMPUTE);
	list[1] = sampler_entry(2, WEBGPU_STAGE_FRAGMENT);
	elsewhere = make_layout(other, list, 2);
	test_check("another device's layout has the same shape", elsewhere->shape_id == first->shape_id);
	test_check("five shapes are in use", fixture.session.shapes.count == 5);

	release_group(first);
	release_group(reordered);
	release_group(least);
	release_group(visibility);
	release_group(owned);
	release_group(longer);
	release_group(stale);
	release_group(elsewhere);
	test_check("all the shapes are gone", fixture.session.shapes.count == 0);
	release_device(other);
	release_device(device);
	test_close(&fixture);
}

/* A lost device only makes invalid layouts and says nothing. */
static void
check_lost(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout *group;
	struct webgpu_pipeline_layout *layout;

	device = open_device(0);
	webgpu_device_lose(device, 0, "gone");
	test_forget_replies(&fixture);
	entries[0] = uniform_entry(0, 0);
	group = make_layout(device, entries, 1);
	test_check("a layout of a lost device", group->object.invalid != 0 && fixture.reply_count == 0 && group->shape_id == 0);
	layout = make_pipeline(device, &group, 1, 0);
	test_check("a pipeline layout of a lost device", layout->object.invalid != 0 && fixture.reply_count == 0);
	release_pipeline(layout);
	release_group(group);
	release_device(device);
	test_close(&fixture);
}

/* Many large layouts are made in a short time. */
static void
check_large(
	void)
{
	struct webgpu_device *device;
	struct webgpu_group_layout **layouts;
	struct webgpu_group_layout *again;
	struct timespec started;
	struct timespec ended;
	double seconds;
	uint32_t index;
	uint32_t count;
	int right;

	device = open_device(0);
	layouts = calloc(LARGE_LAYOUTS, sizeof(*layouts));
	count = fill_entries(0, LARGE_ENTRIES, uniform_entry(0, 0));

	/* Each layout differs from the others only in the last entry, the worst case for comparing. */
	clock_gettime(CLOCK_MONOTONIC, &started);
	right = 1;
	for (index = 0; index < LARGE_LAYOUTS; index++) {
		entries[LARGE_ENTRIES - 1U].least = (uint64_t)index * 4U + 4U;
		layouts[index] = make_layout(device, entries, count);
		if (layouts[index] == NULL || layouts[index]->object.invalid != 0)
			right = 0;
	}

	clock_gettime(CLOCK_MONOTONIC, &ended);
	seconds = (double)(ended.tv_sec - started.tv_sec) + (double)(ended.tv_nsec - started.tv_nsec) / 1000000000.0;
	printf("large layouts: %.3f s\n", seconds);
	test_check("2000 layouts of 1000 entries are made", right);
	test_check("2000 layouts of 1000 entries take at most 5 seconds", seconds <= 5.0);
	test_check("2000 shapes", fixture.session.shapes.count == LARGE_LAYOUTS);

	entries[LARGE_ENTRIES - 1U].least = 4;
	again = make_layout(device, entries, count);
	test_check("a layout made again has the first's shape", again->shape_id == layouts[0]->shape_id);
	release_group(again);

	for (index = 0; index < LARGE_LAYOUTS; index++) {
		if (layouts[index] != NULL)
			release_group(layouts[index]);
	}

	free(layouts);
	test_check("the large shapes are gone", fixture.session.shapes.count == 0);
	release_device(device);
	test_close(&fixture);
}

/* Creates a device, two layouts and a pipeline layout, and releases them, whatever fails on the way. */
static void
run_layout_scenario(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_layout_entry list[2];
	struct webgpu_group_layout *groups[2];
	struct webgpu_pipeline_layout *layout;
	struct webgpu_device *device;
	uint32_t index;
	size_t reply;
	int told;

	/* The device; a refused one is lost and only has to be released. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.label = "scenario";
	webgpu_device_open(&fixture.session, device, 1, 1, &descriptor);
	test_forget_replies(&fixture);

	list[0] = uniform_entry(0, WEBGPU_STAGE_COMPUTE);
	list[1] = sampler_entry(1, WEBGPU_STAGE_COMPUTE);
	groups[0] = make_layout(device, list, 2);
	groups[1] = make_layout(device, list, 1);
	layout = make_pipeline(device, groups, 2, 4);

	/* Whatever became invalid was said, unless the device was lost or a reply could not be made. */
	told = 0;
	for (reply = 0; reply < fixture.reply_count; reply++) {
		if (fixture.replies[reply].kind == WEBGPU_REPLY_ERROR)
			told = 1;
	}

	for (index = 0; index < 2; index++) {
		if (groups[index] != NULL && groups[index]->object.invalid != 0)
			test_check("an invalid layout was told", told != 0 || device->lost != 0 || fixture.session.broken != 0);
	}

	/* The handles go in any order. */
	if (layout != NULL)
		release_pipeline(layout);
	for (index = 0; index < 2; index++) {
		if (groups[index] != NULL)
			release_group(groups[index]);
	}

	release_device(device);
}

/* The failure of any one allocation leaves nothing behind. */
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
		run_layout_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_check("no shape is left after a failure", fixture.session.shapes.count == 0);
		test_check("nothing is made for the backend", fixture.null.alive == 0);
		test_close(&fixture);
		if (pending != 0)
			break;
	}

	test_check("the sweep of allocations ran to its end", countdown < SWEEP_MOST);
}
