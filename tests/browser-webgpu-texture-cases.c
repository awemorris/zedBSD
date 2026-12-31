/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the textures, views, samplers and query sets of WebGPU's
 * device layer: what createTexture, createView, createSampler and
 * createQuerySet make and refuse, the view a texture stands for, destroy, the
 * holds and the failures of memory and of the backend.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/command.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	1000

/* The uses of a texture by short names. */
#define COPY_DST	WEBGPU_TEXTURE_COPY_DST
#define BINDING		WEBGPU_TEXTURE_TEXTURE_BINDING
#define RENDER		WEBGPU_TEXTURE_RENDER_ATTACHMENT
#define TRANSIENT	WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT

/* A texture that createTexture accepts, and what its default view is. */
struct texture_case {
	const char *label;
	enum webgpu_dimension dimension;
	enum webgpu_format format;
	uint32_t width, height, layers, levels, samples, usage;
	enum webgpu_view_dimension view_dimension;
	uint32_t view_layers;
	uint32_t parts_layers, parts_aspects;
};

/* A range of levels of detail and anisotropy of a sampler, and whether it is allowed. */
struct sampler_case {
	float lod_min, lod_max;
	uint16_t anisotropy;
	int allowed;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

static struct webgpu_device *open_device(uint32_t features, int compatibility, uint64_t token);
static struct webgpu_texture *make_texture(struct webgpu_device *device, const struct webgpu_texture_descriptor *descriptor);
static struct webgpu_texture_descriptor describe(enum webgpu_dimension dimension, enum webgpu_format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t usage);
static struct webgpu_view_descriptor describe_view(void);
static struct webgpu_view *make_view(struct webgpu_texture *texture, const struct webgpu_view_descriptor *descriptor);
static int error_is(size_t index, enum webgpu_error error, uint64_t token);
static void check_creation(void);
static void check_render_size(void);
static void check_refused(void);
static void check_texture_view(void);
static void check_destroyed(void);
static void check_view_formats_copied(void);
static void check_compatibility_binding(void);
static void check_samplers(void);
static void check_filters(void);
static void check_query_sets(void);
static void check_make_failures(void);
static void check_memory(void);
static void run_scenario(void);
static void check_commands(void);
static void put_command(struct webgpu_stream *stream, enum webgpu_op op, const void *command, size_t size, const struct webgpu_tail *tails, uint32_t count);
static void run_commands(struct webgpu_stream *stream);

/*
 * Runs the checks of the textures, samplers and query sets.
 */
void
test_texture_cases(
	void)
{
	/* Each rule in turn. */
	check_creation();
	check_render_size();
	check_refused();
	check_texture_view();
	check_destroyed();
	check_view_formats_copied();
	check_compatibility_binding();
	check_samplers();
	check_filters();
	check_query_sets();
	check_make_failures();
	check_memory();
	check_commands();
}

/* Opens a device of the fixture's session with features, the token being the one its errors carry; NULL without memory. */
static struct webgpu_device *
open_device(
	uint32_t features,
	int compatibility,
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;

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

/* Makes a texture as createTexture does; NULL without memory. */
static struct webgpu_texture *
make_texture(
	struct webgpu_device *device,
	const struct webgpu_texture_descriptor *descriptor)
{
	struct webgpu_object *object;
	struct webgpu_texture *texture;

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_TEXTURE);
	if (object == NULL)
		return NULL;

	texture = (struct webgpu_texture *)object;
	webgpu_texture_create(device, texture, descriptor);
	return texture;
}

/* A descriptor of a texture of one level and one sample. */
static struct webgpu_texture_descriptor
describe(
	enum webgpu_dimension dimension,
	enum webgpu_format format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t usage)
{
	struct webgpu_texture_descriptor descriptor;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = dimension;
	descriptor.shape.format = format;
	descriptor.shape.size.width = width;
	descriptor.shape.size.height = height;
	descriptor.shape.size.layers = layers;
	descriptor.shape.levels = 1;
	descriptor.shape.samples = 1;
	descriptor.shape.usage = usage;

	/* The descriptor. */
	return descriptor;
}

/* The descriptor of createView() with nothing in it. */
static struct webgpu_view_descriptor
describe_view(
	void)
{
	struct webgpu_view_descriptor descriptor;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.levels = WEBGPU_WHOLE;
	descriptor.shape.layers = WEBGPU_WHOLE;

	/* Every member left out. */
	return descriptor;
}

/* Makes a view as createView does; NULL without memory. */
static struct webgpu_view *
make_view(
	struct webgpu_texture *texture,
	const struct webgpu_view_descriptor *descriptor)
{
	struct webgpu_object *object;
	struct webgpu_view *view;

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_VIEW);
	if (object == NULL)
		return NULL;

	view = (struct webgpu_view *)object;
	webgpu_view_create(texture, view, descriptor);
	return view;
}

/* Tells whether a reply is an uncaptured error of a kind for the device of a token. */
static int
error_is(
	size_t index,
	enum webgpu_error error,
	uint64_t token)
{
	const struct webgpu_reply *reply;

	/* There is a reply at the index. */
	if (index >= fixture.reply_count)
		return 0;

	reply = &fixture.replies[index];
	if (reply->kind != WEBGPU_REPLY_ERROR || reply->error != error)
		return 0;
	if (reply->token != token)
		return 0;

	/* The reply is the one expected. */
	return 1;
}

/*
 * Checks each kind of texture and its default view: made with no error, the
 * default view of the dimension the rules give, the parts the track has, and
 * nothing left after both are released.
 */
static void
check_creation(
	void)
{
	static const struct texture_case cases[] = {
		{"1d", WEBGPU_DIMENSION_1D, WEBGPU_FORMAT_RGBA8UNORM, 16, 1, 1, 1, 1, BINDING, WEBGPU_VIEW_1D, 1, 1, 1},
		{"2d array", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 32, 4, 7, 1, BINDING, WEBGPU_VIEW_2D_ARRAY, 4, 4, 1},
		{"3d", WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 16, 5, 1, BINDING, WEBGPU_VIEW_3D, 1, 1, 1},
		{"six layers", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 32, 32, 6, 1, 1, BINDING, WEBGPU_VIEW_2D_ARRAY, 6, 6, 1},
		{"bc", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 16, 16, 1, 3, 1, COPY_DST | BINDING, WEBGPU_VIEW_2D, 1, 1, 1},
		{"depth and stencil", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 8, 8, 1, 1, 1, RENDER | BINDING, WEBGPU_VIEW_2D, 1, 1, 2},
		{"multisampled", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, RENDER, WEBGPU_VIEW_2D, 1, 1, 1},
		{"transient", WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, RENDER | TRANSIENT, WEBGPU_VIEW_2D, 1, 1, 1}
	};
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	uint32_t index;

	test_open(&fixture);
	device = open_device(WEBGPU_FEATURE_COMPRESSION_BC, 0, 1);
	if (device == NULL)
		return;

	view_descriptor = describe_view();
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		descriptor = describe(cases[index].dimension, cases[index].format, cases[index].width, cases[index].height,
				      cases[index].layers, cases[index].usage);
		descriptor.shape.levels = cases[index].levels;
		descriptor.shape.samples = cases[index].samples;
		texture = make_texture(device, &descriptor);
		if (texture == NULL)
			return;

		test_check(cases[index].label, texture->object.invalid == 0 && fixture.reply_count == 0 && fixture.null.alive == 1);
		test_check("a core device binds in any dimension", texture->bound_as == WEBGPU_VIEW_DEFAULT);
		test_check("the parts of the track", texture->track.shape.levels == cases[index].levels &&
			   texture->track.shape.layers == cases[index].parts_layers &&
			   texture->track.shape.aspects == cases[index].parts_aspects);
		test_check("nothing is written yet", texture->cleared != NULL && texture->cleared[0] == 0);

		view = make_view(texture, &view_descriptor);
		if (view == NULL)
			return;

		test_check("its default view", view->object.invalid == 0 && fixture.reply_count == 0 && fixture.null.alive == 2);
		test_check("the dimension of the view", view->shape.dimension == cases[index].view_dimension);
		test_check("the layers of the view", view->shape.layers == cases[index].view_layers && view->shape.base_layer == 0);
		test_check("all the levels", view->shape.levels == cases[index].levels && view->shape.base_level == 0);
		test_check("the format and usage of the texture", view->shape.format == cases[index].format && view->shape.usage == cases[index].usage);
		test_check("the view holds the texture", texture->object.holds == 2);

		webgpu_object_release(&view->object);
		webgpu_object_release(&texture->object);
		test_check("nothing is kept", fixture.null.alive == 0);
	}

	/* A cube view of six layers, and a cube array of twelve. */
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 32, 32, 12, BINDING);
	texture = make_texture(device, &descriptor);
	if (texture == NULL)
		return;

	view_descriptor.shape.dimension = WEBGPU_VIEW_CUBE;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a cube takes six layers", view->object.invalid == 0 && view->shape.layers == 6);
	webgpu_object_release(&view->object);

	view_descriptor.shape.dimension = WEBGPU_VIEW_CUBE_ARRAY;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a cube array takes them all", view->object.invalid == 0 && view->shape.layers == 12);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks the size a view that can be drawn into remembers, at the base level. */
static void
check_render_size(
	void)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	/* Level 2 of 64 by 32 is 16 by 8, and one layer. */
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 64, 32, 4, RENDER | BINDING);
	descriptor.shape.levels = 3;
	texture = make_texture(device, &descriptor);
	if (texture == NULL)
		return;

	view_descriptor = describe_view();
	view_descriptor.shape.dimension = WEBGPU_VIEW_2D;
	view_descriptor.shape.base_level = 2;
	view_descriptor.shape.levels = 1;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("the render size of level 2", view->object.invalid == 0 && view->render.width == 16 && view->render.height == 8 && view->render.layers == 1);
	webgpu_object_release(&view->object);

	/* A view that cannot be drawn into has none. */
	view_descriptor.shape.usage = BINDING;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("no render size without RENDER_ATTACHMENT", view->object.invalid == 0 && view->render.width == 0);
	webgpu_object_release(&view->object);

	webgpu_object_release(&texture->object);
	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks refused textures and views, a lost device and the objects of another device. */
static void
check_refused(
	void)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *first;
	struct webgpu_device *second;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	int usable_first;
	int usable_second;
	const char *found;

	test_open(&fixture);
	first = open_device(0, 0, 1);
	second = open_device(0, 0, 2);
	if (first == NULL || second == NULL)
		return;

	/* A texture with no usage, named by its label. */
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 0);
	descriptor.label = "atlas";
	texture = make_texture(first, &descriptor);
	if (texture == NULL)
		return;

	test_check("a texture with no usage is refused", texture->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
	test_check("the message has the label", fixture.reply_count == 1 && fixture.replies[0].text != NULL && strstr(fixture.replies[0].text, "\"atlas\"") != NULL);
	test_check("the backend made nothing", fixture.null.alive == 0);
	test_forget_replies(&fixture);

	/* A view of it is invalid, and says so once. */
	view_descriptor = describe_view();
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a view of an invalid texture", view->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
	test_check("the backend made no view", fixture.null.alive == 0);
	webgpu_object_release(&view->object);
	test_forget_replies(&fixture);

	/* The same through the view a texture stands for. */
	view = webgpu_texture_view(texture);
	if (view == NULL)
		return;

	test_check("the view an invalid texture stands for", view->object.invalid != 0 && fixture.reply_count == 1);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);
	test_forget_replies(&fixture);

	/* A format that needs a feature the device lacks. */
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 16, 16, 1, BINDING);
	texture = make_texture(first, &descriptor);
	if (texture == NULL)
		return;

	test_check("bc without the feature", texture->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
	webgpu_object_release(&texture->object);
	test_forget_replies(&fixture);

	/* A view the texture cannot give, and a swizzle no feature offers. */
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, BINDING);
	texture = make_texture(first, &descriptor);
	if (texture == NULL)
		return;

	view_descriptor.shape.base_level = 1;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a base level past the levels", view->object.invalid != 0 && fixture.reply_count == 1);
	found = NULL;
	if (fixture.reply_count == 1 && fixture.replies[0].text != NULL)
		found = strstr(fixture.replies[0].text, "mipLevel");
	test_check("the message says why", found != NULL);
	webgpu_object_release(&view->object);
	test_forget_replies(&fixture);

	view_descriptor = describe_view();
	view_descriptor.swizzled = 1;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a swizzle is refused", view->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);
	test_forget_replies(&fixture);

	/* A texture of another device, and its view. */
	texture = make_texture(second, &descriptor);
	if (texture == NULL)
		return;

	view_descriptor = describe_view();
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	usable_first = webgpu_object_usable(&texture->object, first);
	usable_second = webgpu_object_usable(&texture->object, second);
	test_check("a texture is of its device only", usable_first == 0 && usable_second == 1);
	usable_first = webgpu_object_usable(&view->object, first);
	usable_second = webgpu_object_usable(&view->object, second);
	test_check("and so is its view", usable_first == 0 && usable_second == 1 && view->object.invalid == 0 && fixture.reply_count == 0);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);

	/* A lost device makes invalid objects and raises nothing. */
	webgpu_device_lose(first, 1, "destroyed");
	test_forget_replies(&fixture);
	texture = make_texture(first, &descriptor);
	if (texture == NULL)
		return;

	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a lost device raises nothing", texture->object.invalid != 0 && view->object.invalid != 0 && fixture.reply_count == 0 && fixture.null.alive == 0);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);

	webgpu_object_release(&first->object);
	webgpu_object_release(&second->object);
	test_close(&fixture);
}

/* Checks the view a texture stands for, and releasing a texture and its view in either order. */
static void
check_texture_view(
	void)
{
	static const enum webgpu_format formats[] = {WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8};
	static const uint32_t layers[] = {4, 1};
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *created;
	struct webgpu_view *stood;
	uint32_t index;
	int same;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	view_descriptor = describe_view();
	for (index = 0; index < 2; index++) {
		descriptor = describe(WEBGPU_DIMENSION_2D, formats[index], 16, 16, layers[index], RENDER | BINDING);
		texture = make_texture(device, &descriptor);
		if (texture == NULL)
			return;

		created = make_view(texture, &view_descriptor);
		stood = webgpu_texture_view(texture);
		if (created == NULL || stood == NULL)
			return;

		same = 0;
		if (created->shape.format == stood->shape.format &&
		    created->shape.dimension == stood->shape.dimension &&
		    created->shape.aspect == stood->shape.aspect &&
		    created->shape.usage == stood->shape.usage &&
		    created->shape.base_level == stood->shape.base_level &&
		    created->shape.levels == stood->shape.levels &&
		    created->shape.base_layer == stood->shape.base_layer &&
		    created->shape.layers == stood->shape.layers &&
		    created->render.width == stood->render.width &&
		    created->render.height == stood->render.height)
			same = 1;
		test_check("the view a texture stands for is its default view", same == 1 && stood->object.invalid == 0 && fixture.reply_count == 0);
		test_check("it is a new object with one hold", stood != created && stood->object.holds == 1);
		webgpu_object_release(&created->object);

		/* The texture goes first: the view keeps it. */
		if (index == 0) {
			webgpu_object_release(&texture->object);
			test_check("a view keeps its texture", fixture.null.alive == 2);
			webgpu_object_release(&stood->object);
		} else {
			webgpu_object_release(&stood->object);
			test_check("releasing the view leaves the texture", fixture.null.alive == 1);
			webgpu_object_release(&texture->object);
		}

		test_check("nothing is kept", fixture.null.alive == 0);
	}

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks destroy, and a view of a destroyed texture, which is not an error. */
static void
check_destroyed(
	void)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *before;
	struct webgpu_view *after;
	uint32_t releases;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, BINDING);
	texture = make_texture(device, &descriptor);
	if (texture == NULL)
		return;

	view_descriptor = describe_view();
	before = make_view(texture, &view_descriptor);
	if (before == NULL)
		return;

	webgpu_texture_destroy(texture);
	test_check("a destroyed texture", texture->object.destroyed != 0 && texture->object.invalid == 0 && fixture.null.alive == 1);
	releases = fixture.null.releases;
	webgpu_texture_destroy(texture);
	test_check("destroy twice is fine", fixture.null.releases == releases + 1U && fixture.reply_count == 0);

	after = make_view(texture, &view_descriptor);
	if (after == NULL)
		return;

	test_check("a view of a destroyed texture is no error", after->object.invalid == 0 && fixture.reply_count == 0);
	test_check("the backend makes nothing of it", fixture.null.alive == 1);
	webgpu_object_release(&before->object);
	webgpu_object_release(&after->object);
	webgpu_object_release(&texture->object);
	test_check("nothing is kept", fixture.null.alive == 0);

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks that a texture keeps its own copy of the view formats, and that they can be viewed. */
static void
check_view_formats_copied(
	void)
{
	enum webgpu_format formats[1];
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	formats[0] = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, BINDING);
	descriptor.shape.view_formats = formats;
	descriptor.shape.view_format_count = 1;
	texture = make_texture(device, &descriptor);
	if (texture == NULL)
		return;

	/* The caller's list changes; the texture's does not. */
	formats[0] = WEBGPU_FORMAT_BGRA8UNORM;
	test_check("the texture has its own list", texture->shape.view_formats != formats && texture->shape.view_format_count == 1);
	view_descriptor = describe_view();
	view_descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	view = make_view(texture, &view_descriptor);
	if (view == NULL)
		return;

	test_check("a view in a listed format", view->object.invalid == 0 && fixture.reply_count == 0);
	webgpu_object_release(&view->object);
	webgpu_object_release(&texture->object);
	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks textureBindingViewDimension on a compatibility device: what it defaults to and what it refuses. */
static void
check_compatibility_binding(
	void)
{
	static const struct {
		enum webgpu_dimension dimension;
		uint32_t layers;
		enum webgpu_view_dimension asked;
		enum webgpu_view_dimension bound;
		int allowed;
	} cases[] = {
		{WEBGPU_DIMENSION_1D, 1, WEBGPU_VIEW_DEFAULT, WEBGPU_VIEW_1D, 1},
		{WEBGPU_DIMENSION_2D, 1, WEBGPU_VIEW_DEFAULT, WEBGPU_VIEW_2D, 1},
		{WEBGPU_DIMENSION_2D, 6, WEBGPU_VIEW_DEFAULT, WEBGPU_VIEW_2D_ARRAY, 1},
		{WEBGPU_DIMENSION_3D, 4, WEBGPU_VIEW_DEFAULT, WEBGPU_VIEW_3D, 1},
		{WEBGPU_DIMENSION_2D, 6, WEBGPU_VIEW_CUBE, WEBGPU_VIEW_CUBE, 1},
		{WEBGPU_DIMENSION_2D, 1, WEBGPU_VIEW_2D_ARRAY, WEBGPU_VIEW_2D_ARRAY, 1},
		{WEBGPU_DIMENSION_2D, 2, WEBGPU_VIEW_2D, WEBGPU_VIEW_DEFAULT, 0},
		{WEBGPU_DIMENSION_2D, 5, WEBGPU_VIEW_CUBE, WEBGPU_VIEW_DEFAULT, 0},
		{WEBGPU_DIMENSION_2D, 6, WEBGPU_VIEW_CUBE_ARRAY, WEBGPU_VIEW_DEFAULT, 0}
	};
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	uint32_t index;
	uint32_t height;

	test_open(&fixture);
	device = open_device(0, 1, 1);
	if (device == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		height = 16;
		if (cases[index].dimension == WEBGPU_DIMENSION_1D)
			height = 1;
		descriptor = describe(cases[index].dimension, WEBGPU_FORMAT_RGBA8UNORM, 16, height, cases[index].layers, BINDING);
		descriptor.bound_as = cases[index].asked;
		texture = make_texture(device, &descriptor);
		if (texture == NULL)
			return;

		if (cases[index].allowed != 0) {
			test_check("compatibility: the bound dimension", texture->object.invalid == 0 && fixture.reply_count == 0 && texture->bound_as == cases[index].bound);
		} else {
			test_check("compatibility: a refused bound dimension", texture->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
		}

		webgpu_object_release(&texture->object);
		test_forget_replies(&fixture);
	}

	webgpu_object_release(&device->object);
	test_close(&fixture);

	/* A core device ignores it. */
	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 6, BINDING);
	descriptor.bound_as = WEBGPU_VIEW_CUBE_ARRAY;
	texture = make_texture(device, &descriptor);
	if (texture == NULL)
		return;

	test_check("a core device ignores textureBindingViewDimension", texture->object.invalid == 0 && fixture.reply_count == 0 && texture->bound_as == WEBGPU_VIEW_DEFAULT);
	webgpu_object_release(&texture->object);
	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks the levels of detail and the anisotropy of createSampler, with every filter linear. */
static void
check_samplers(
	void)
{
	static const struct sampler_case cases[] = {
		{0.0f, 32.0f, 1, 1},
		{-0.0f, 0.0f, 1, 1},
		{1.5f, 1.5f, 1, 1},
		{0.0f, INFINITY, 1, 1},
		{-0.5f, 32.0f, 1, 0},
		{1.0f, 0.5f, 1, 0},
		{NAN, 32.0f, 1, 0},
		{0.0f, NAN, 1, 0},
		{0.0f, 32.0f, 0, 0},
		{0.0f, 32.0f, 2, 1},
		{0.0f, 32.0f, 16, 1},
		{0.0f, 32.0f, 65535, 1}
	};
	struct webgpu_sampler_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_object *object;
	struct webgpu_sampler *sampler;
	uint32_t index;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		object = webgpu_object_make(WEBGPU_KIND_SAMPLER);
		if (object == NULL)
			return;

		sampler = (struct webgpu_sampler *)object;
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.values.mag_filter = WEBGPU_FILTER_LINEAR;
		descriptor.values.min_filter = WEBGPU_FILTER_LINEAR;
		descriptor.values.mipmap_filter = WEBGPU_FILTER_LINEAR;
		descriptor.values.lod_min_clamp = cases[index].lod_min;
		descriptor.values.lod_max_clamp = cases[index].lod_max;
		descriptor.values.max_anisotropy = cases[index].anisotropy;
		webgpu_sampler_create(device, sampler, &descriptor);

		if (cases[index].allowed != 0) {
			test_check("an allowed sampler", sampler->object.invalid == 0 && fixture.reply_count == 0 && fixture.null.alive == 1);
		} else {
			test_check("a refused sampler", sampler->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0 && fixture.null.alive == 0);
		}

		webgpu_object_release(&sampler->object);
		test_check("nothing is kept", fixture.null.alive == 0);
		test_forget_replies(&fixture);
	}

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks each of the eight sets of filters with anisotropy 1 and 2, and the marks of a sampler. */
static void
check_filters(
	void)
{
	struct webgpu_sampler_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_object *object;
	struct webgpu_sampler *sampler;
	uint32_t filters;
	uint32_t anisotropy;
	int filtering;
	int allowed;
	int agrees;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	for (filters = 0; filters < 8U; filters++) {
		for (anisotropy = 1; anisotropy <= 2U; anisotropy++) {
			object = webgpu_object_make(WEBGPU_KIND_SAMPLER);
			if (object == NULL)
				return;

			sampler = (struct webgpu_sampler *)object;
			memset(&descriptor, 0, sizeof(descriptor));
			descriptor.values.mag_filter = (enum webgpu_filter)(filters & 1U);
			descriptor.values.min_filter = (enum webgpu_filter)((filters >> 1) & 1U);
			descriptor.values.mipmap_filter = (enum webgpu_filter)((filters >> 2) & 1U);
			descriptor.values.lod_max_clamp = 32.0f;
			descriptor.values.max_anisotropy = (uint16_t)anisotropy;
			webgpu_sampler_create(device, sampler, &descriptor);

			/* Only all linear allows anisotropy; any linear filter makes it filtering. */
			allowed = 0;
			if (anisotropy == 1 || filters == 7U)
				allowed = 1;
			filtering = 0;
			if (filters != 0)
				filtering = 1;

			agrees = 0;
			if (allowed != 0 && sampler->object.invalid == 0 && fixture.reply_count == 0)
				agrees = 1;
			if (allowed == 0 && sampler->object.invalid != 0 && fixture.reply_count == 1)
				agrees = 1;
			test_check("the filters and the anisotropy", agrees == 1);
			test_check("filtering", sampler->filtering == filtering && sampler->comparison == 0);
			webgpu_object_release(&sampler->object);
			test_forget_replies(&fixture);
		}
	}

	/* A compare function makes a comparison sampler. */
	object = webgpu_object_make(WEBGPU_KIND_SAMPLER);
	if (object == NULL)
		return;

	sampler = (struct webgpu_sampler *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.values.compare = WEBGPU_COMPARE_NEVER;
	descriptor.values.max_anisotropy = 1;
	webgpu_sampler_create(device, sampler, &descriptor);
	test_check("a comparison sampler", sampler->object.invalid == 0 && sampler->comparison == 1 && sampler->filtering == 0);
	webgpu_object_release(&sampler->object);

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks createQuerySet and the destroy of a query set. */
static void
check_query_sets(
	void)
{
	static const struct {
		enum webgpu_query_type type;
		uint32_t count;
		int allowed;
	} cases[] = {
		{WEBGPU_QUERY_OCCLUSION, 0, 1},
		{WEBGPU_QUERY_OCCLUSION, 1, 1},
		{WEBGPU_QUERY_OCCLUSION, 4096, 1},
		{WEBGPU_QUERY_OCCLUSION, 4097, 0},
		{WEBGPU_QUERY_OCCLUSION, UINT32_MAX, 0},
		{WEBGPU_QUERY_TIMESTAMP, 1, 0}
	};
	struct webgpu_query_set_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_object *object;
	struct webgpu_query_set *query_set;
	uint32_t index;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		object = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
		if (object == NULL)
			return;

		query_set = (struct webgpu_query_set *)object;
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.type = cases[index].type;
		descriptor.count = cases[index].count;
		webgpu_query_set_create(device, query_set, &descriptor);

		if (cases[index].allowed != 0) {
			test_check("an allowed query set", query_set->object.invalid == 0 && fixture.reply_count == 0 && fixture.null.alive == 1);
			webgpu_query_set_destroy(query_set);
			webgpu_query_set_destroy(query_set);
			test_check("destroy twice", query_set->object.destroyed != 0 && fixture.null.alive == 0 && fixture.reply_count == 0);
		} else {
			test_check("a refused query set", query_set->object.invalid != 0 && fixture.reply_count == 1 && error_is(0, WEBGPU_ERROR_VALIDATION, 1) != 0);
		}

		webgpu_object_release(&query_set->object);
		test_check("nothing is kept", fixture.null.alive == 0);
		test_forget_replies(&fixture);
	}

	webgpu_object_release(&device->object);
	test_close(&fixture);
}

/* Checks what each failure of the backend's make does to each kind of object. */
static void
check_make_failures(
	void)
{
	static const int errors[] = {ENOMEM, ENOTSUP, EIO};
	static const enum webgpu_error raised[] = {WEBGPU_ERROR_MEMORY, WEBGPU_ERROR_INTERNAL, WEBGPU_ERROR_NONE};
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_sampler_descriptor sampler_descriptor;
	struct webgpu_query_set_descriptor query_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_object *object;
	struct webgpu_sampler *sampler;
	struct webgpu_query_set *query_set;
	uint32_t kind;
	uint32_t index;
	uint8_t invalid;

	for (kind = 0; kind < 4U; kind++) {
		for (index = 0; index < 3U; index++) {
			test_open(&fixture);
			device = open_device(0, 0, 1);
			if (device == NULL)
				return;

			descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, BINDING);
			texture = make_texture(device, &descriptor);
			if (texture == NULL)
				return;

			null_fail(&fixture.null, NULL_MAKE, 1, errors[index]);
			object = NULL;
			invalid = 0;
			if (kind == 0) {
				webgpu_object_release(&texture->object);
				texture = make_texture(device, &descriptor);
				if (texture == NULL)
					return;

				invalid = texture->object.invalid;
			} else if (kind == 1) {
				view_descriptor = describe_view();
				view = make_view(texture, &view_descriptor);
				if (view == NULL)
					return;

				object = &view->object;
				invalid = view->object.invalid;
			} else if (kind == 2) {
				object = webgpu_object_make(WEBGPU_KIND_SAMPLER);
				if (object == NULL)
					return;

				sampler = (struct webgpu_sampler *)object;
				memset(&sampler_descriptor, 0, sizeof(sampler_descriptor));
				sampler_descriptor.values.max_anisotropy = 1;
				webgpu_sampler_create(device, sampler, &sampler_descriptor);
				invalid = sampler->object.invalid;
			} else {
				object = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
				if (object == NULL)
					return;

				query_set = (struct webgpu_query_set *)object;
				memset(&query_descriptor, 0, sizeof(query_descriptor));
				query_descriptor.count = 4;
				webgpu_query_set_create(device, query_set, &query_descriptor);
				invalid = query_set->object.invalid;
			}

			test_check("an object not made is invalid", invalid != 0);
			if (errors[index] == EIO) {
				test_check("make: the session is lost", fixture.session.lost == 1 && fixture.reply_count == 1 && fixture.replies[0].kind == WEBGPU_REPLY_LOST);
			} else {
				test_check("make: the error", fixture.reply_count == 1 && error_is(0, raised[index], 1) != 0);
			}

			if (object != NULL)
				webgpu_object_release(object);
			webgpu_object_release(&texture->object);
			webgpu_object_release(&device->object);
			test_close(&fixture);
			test_check("the backend keeps nothing", fixture.null.alive == 0);
		}
	}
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
		test_check("the backend keeps nothing after the textures", fixture.null.alive == 0);
		if (pending != 0)
			break;
	}

	test_check("the texture scenario ran through", countdown < SWEEP_MOST && countdown > 10);
}

/*
 * Runs one session that makes a texture with view formats, its views, a sampler
 * and a query set, ends them all, and leaves no hold behind whatever fails.
 */
static void
run_scenario(
	void)
{
	static const enum webgpu_format formats[] = {WEBGPU_FORMAT_RGBA8UNORM_SRGB};
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_view_descriptor view_descriptor;
	struct webgpu_sampler_descriptor sampler_descriptor;
	struct webgpu_query_set_descriptor query_descriptor;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_view *stood;
	struct webgpu_object *sampler;
	struct webgpu_object *query_set;

	/* The device; without it nothing is made. */
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 16, 16, 2, RENDER | BINDING);
	descriptor.shape.view_formats = formats;
	descriptor.shape.view_format_count = 1;
	descriptor.label = "scene";
	texture = make_texture(device, &descriptor);
	if (texture != NULL) {
		view_descriptor = describe_view();
		view_descriptor.shape.dimension = WEBGPU_VIEW_2D;
		view_descriptor.label = "first layer";
		view = make_view(texture, &view_descriptor);
		stood = webgpu_texture_view(texture);
		webgpu_texture_destroy(texture);
		if (view != NULL)
			webgpu_object_release(&view->object);
		if (stood != NULL)
			webgpu_object_release(&stood->object);
		webgpu_object_release(&texture->object);
	}

	sampler = webgpu_object_make(WEBGPU_KIND_SAMPLER);
	if (sampler != NULL) {
		memset(&sampler_descriptor, 0, sizeof(sampler_descriptor));
		sampler_descriptor.values.max_anisotropy = 1;
		webgpu_sampler_create(device, (struct webgpu_sampler *)sampler, &sampler_descriptor);
		webgpu_object_release(sampler);
	}

	query_set = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
	if (query_set != NULL) {
		memset(&query_descriptor, 0, sizeof(query_descriptor));
		query_descriptor.count = 8;
		webgpu_query_set_create(device, (struct webgpu_query_set *)query_set, &query_descriptor);
		webgpu_query_set_destroy((struct webgpu_query_set *)query_set);
		webgpu_object_release(query_set);
	}

	webgpu_object_release(&device->object);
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
 * Checks the commands of textures, views, samplers and query sets: what the
 * page's memory holds is copied into the stream, so changing it before the
 * commands run changes nothing.
 */
static void
check_commands(
	void)
{
	struct webgpu_command_texture texture_command;
	struct webgpu_command_texture_destroy texture_destroy;
	struct webgpu_command_view view_command;
	struct webgpu_command_sampler sampler_command;
	struct webgpu_command_query_set query_command;
	struct webgpu_command_query_set_destroy query_destroy;
	struct webgpu_command_release release;
	struct webgpu_stream stream;
	struct webgpu_tail tails[2];
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_sampler *sampler;
	struct webgpu_query_set *query_set;
	struct webgpu_object *handles[4];
	enum webgpu_format formats[1];
	char label[8];
	uint32_t index;
	int same;

	test_open(&fixture);
	device = open_device(0, 0, 1);
	if (device == NULL)
		return;

	handles[0] = webgpu_object_make(WEBGPU_KIND_TEXTURE);
	handles[1] = webgpu_object_make(WEBGPU_KIND_VIEW);
	handles[2] = webgpu_object_make(WEBGPU_KIND_SAMPLER);
	handles[3] = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
	for (index = 0; index < 4; index++) {
		if (handles[index] == NULL)
			return;
	}

	texture = (struct webgpu_texture *)handles[0];
	view = (struct webgpu_view *)handles[1];
	sampler = (struct webgpu_sampler *)handles[2];
	query_set = (struct webgpu_query_set *)handles[3];
	webgpu_stream_init(&stream);

	/* createTexture with view formats and a label, both in memory the page then changes. */
	formats[0] = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	memcpy(label, "stream", 7);
	memset(&texture_command, 0, sizeof(texture_command));
	texture_command.device = device;
	texture_command.texture = texture;
	texture_command.descriptor = describe(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, BINDING);
	texture_command.descriptor.shape.view_formats = formats;
	texture_command.descriptor.shape.view_format_count = 1;
	texture_command.descriptor.label = label;
	tails[0].bytes = formats;
	tails[0].size = sizeof(formats);
	tails[0].place = (uint32_t)(offsetof(struct webgpu_command_texture, descriptor) + offsetof(struct webgpu_texture_descriptor, shape) + offsetof(struct webgpu_texture_shape, view_formats));
	tails[1].bytes = label;
	tails[1].size = 7;
	tails[1].place = (uint32_t)(offsetof(struct webgpu_command_texture, descriptor) + offsetof(struct webgpu_texture_descriptor, label));
	put_command(&stream, WEBGPU_OP_TEXTURE, &texture_command, sizeof(texture_command), tails, 2);

	memset(&view_command, 0, sizeof(view_command));
	view_command.texture = texture;
	view_command.view = view;
	view_command.descriptor = describe_view();
	view_command.descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM_SRGB;
	put_command(&stream, WEBGPU_OP_VIEW, &view_command, sizeof(view_command), NULL, 0);

	memset(&sampler_command, 0, sizeof(sampler_command));
	sampler_command.device = device;
	sampler_command.sampler = sampler;
	sampler_command.descriptor.values.max_anisotropy = 1;
	put_command(&stream, WEBGPU_OP_SAMPLER, &sampler_command, sizeof(sampler_command), NULL, 0);

	memset(&query_command, 0, sizeof(query_command));
	query_command.device = device;
	query_command.query_set = query_set;
	query_command.descriptor.count = 2;
	put_command(&stream, WEBGPU_OP_QUERY_SET, &query_command, sizeof(query_command), NULL, 0);

	formats[0] = WEBGPU_FORMAT_BGRA8UNORM;
	memset(label, 0, sizeof(label));
	run_commands(&stream);
	test_check("the commands raise nothing", fixture.reply_count == 0 && fixture.null.alive == 4);
	test_check("all four are made", texture->object.invalid == 0 && view->object.invalid == 0 && sampler->object.invalid == 0 && query_set->object.invalid == 0);
	same = 0;
	if (texture->object.label != NULL && strcmp(texture->object.label, "stream") == 0 &&
	    texture->shape.view_format_count == 1 && texture->shape.view_formats[0] == WEBGPU_FORMAT_RGBA8UNORM_SRGB)
		same = 1;
	test_check("the texture has what the page gave when it asked", same == 1);

	/* destroy of the texture and of the query set, then the page's holds. */
	texture_destroy.texture = texture;
	put_command(&stream, WEBGPU_OP_TEXTURE_DESTROY, &texture_destroy, sizeof(texture_destroy), NULL, 0);
	query_destroy.query_set = query_set;
	put_command(&stream, WEBGPU_OP_QUERY_SET_DESTROY, &query_destroy, sizeof(query_destroy), NULL, 0);
	run_commands(&stream);
	test_check("both are destroyed", texture->object.destroyed != 0 && query_set->object.destroyed != 0 && fixture.null.alive == 2);

	for (index = 0; index < 4; index++) {
		release.object = handles[index];
		put_command(&stream, WEBGPU_OP_RELEASE, &release, sizeof(release), NULL, 0);
	}

	run_commands(&stream);
	test_check("the releases leave nothing", fixture.null.alive == 0 && fixture.reply_count == 0);
	webgpu_object_release(&device->object);
	test_close(&fixture);
}
