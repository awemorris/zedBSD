/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's render pass (libbrowser/webgpu: beginRenderPass with
 * its attachments, the viewport, scissor, blend constant and stencil
 * reference commands, the occlusion queries and end), run on the backend that
 * touches no GPU.  The expected answers are written by hand from the rules of
 * WebGPU.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/render-pass.h"
#include "webgpu/texture.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The token of the device of the checks. */
#define RENDER_TOKEN	37U

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	4000

/* The usages of the textures of the checks. */
#define RENDER		WEBGPU_TEXTURE_RENDER_ATTACHMENT
#define BINDING		WEBGPU_TEXTURE_TEXTURE_BINDING
#define TRANSIENT	WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture on;

static struct webgpu_device *open_device(void);
static void close_device(struct webgpu_device *device);
static void release_object(struct webgpu_object *object);
static int errors_are(size_t count, const char *text);
static struct webgpu_texture *make_texture(struct webgpu_device *device, enum webgpu_dimension dimension, enum webgpu_format format, uint32_t size, uint32_t layers, uint32_t levels, uint32_t samples, uint32_t usage);
static struct webgpu_texture *make_2d(struct webgpu_device *device, enum webgpu_format format, uint32_t samples, uint32_t usage);
static struct webgpu_view *make_view(struct webgpu_texture *texture, enum webgpu_view_dimension dimension, uint32_t level, uint32_t layer, uint32_t layers);
static struct webgpu_query_set *make_query_set(struct webgpu_device *device, uint32_t count);
static struct webgpu_color_attachment color_of(struct webgpu_object *view);
static struct webgpu_render_pass_descriptor pass_of(const struct webgpu_color_attachment *colors, uint32_t count);
static struct webgpu_encoder *make_encoder(struct webgpu_device *device);
static struct webgpu_render_pass *begin_pass(struct webgpu_encoder *encoder, const struct webgpu_render_pass_descriptor *descriptor);
static struct webgpu_commands *finish(struct webgpu_encoder *encoder);
static void expect_commands(const char *label, struct webgpu_commands *commands, const char *refusal);
static void expect_pass(const char *label, struct webgpu_device *device, const struct webgpu_render_pass_descriptor *descriptor, const char *refusal);
static const struct webgpu_pass_record *record_of(const struct webgpu_commands *commands);
static void check_states(void);
static void check_color(void);
static void check_clear(void);
static void check_limits_of_colors(void);
static void check_resolve(void);
static void check_shapes(void);
static void check_depth(void);
static void check_depth_rules(void);
static void check_overlap(void);
static void check_state_commands(void);
static void check_queries(void);
static void check_scope(void);
static void check_recorded(void);
static void check_stream(void);
static void check_memory(void);
static void run_scenario(void);
static void stream_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the render pass.
 */
void
test_render_pass_cases(
	void)
{
	/* Each rule in turn. */
	check_states();
	check_color();
	check_clear();
	check_limits_of_colors();
	check_resolve();
	check_shapes();
	check_depth();
	check_depth_rules();
	check_overlap();
	check_state_commands();
	check_queries();
	check_scope();
	check_recorded();
	check_stream();
	check_memory();
}

/* Prepares a session with one open device and no replies kept. */
static struct webgpu_device *
open_device(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;

	test_open(&on);

	/* The page's handle. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return NULL;

	/* A device with the defaults of its level. */
	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&on.session, device, RENDER_TOKEN, 1, &descriptor);
	test_forget_replies(&on);
	return device;
}

/* Releases the device and ends the session. */
static void
close_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
	test_check("render pass: nothing is left for the backend", on.null.alive == 0);
	test_close(&on);
}

/* Releases the page's hold of an object. */
static void
release_object(
	struct webgpu_object *object)
{
	if (object != NULL)
		webgpu_object_release(object);
}

/* Whether the replies are count validation errors holding text, forgetting them. */
static int
errors_are(
	size_t count,
	const char *text)
{
	const struct webgpu_reply *reply;
	size_t index;
	int is;

	is = 1;
	if (on.reply_count != count)
		is = 0;

	for (index = 0; is != 0 && index < count; index++) {
		reply = &on.replies[index];
		if (reply->kind != WEBGPU_REPLY_ERROR || reply->error != WEBGPU_ERROR_VALIDATION)
			is = 0;
		else if (text != NULL && (reply->text == NULL || strstr(reply->text, text) == NULL))
			is = 0;
	}

	if (is == 0 && on.reply_count != 0 && on.replies[0].text != NULL)
		printf("  got: %s\n", on.replies[0].text);

	test_forget_replies(&on);
	return is;
}

/* A square texture. */
static struct webgpu_texture *
make_texture(
	struct webgpu_device *device,
	enum webgpu_dimension dimension,
	enum webgpu_format format,
	uint32_t size,
	uint32_t layers,
	uint32_t levels,
	uint32_t samples,
	uint32_t usage)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_texture *texture;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = dimension;
	descriptor.shape.format = format;
	descriptor.shape.size.width = size;
	descriptor.shape.size.height = size;
	descriptor.shape.size.layers = layers;
	descriptor.shape.levels = levels;
	descriptor.shape.samples = samples;
	descriptor.shape.usage = usage;
	texture = (struct webgpu_texture *)webgpu_object_make(WEBGPU_KIND_TEXTURE);
	if (texture != NULL)
		webgpu_texture_create(device, texture, &descriptor);

	return texture;
}

/* A 2d texture of 8 by 8 texels. */
static struct webgpu_texture *
make_2d(
	struct webgpu_device *device,
	enum webgpu_format format,
	uint32_t samples,
	uint32_t usage)
{
	return make_texture(device, WEBGPU_DIMENSION_2D, format, 8, 1, 1, samples, usage);
}

/* A view of one level of a texture, with layers of it (WEBGPU_WHOLE: the default). */
static struct webgpu_view *
make_view(
	struct webgpu_texture *texture,
	enum webgpu_view_dimension dimension,
	uint32_t level,
	uint32_t layer,
	uint32_t layers)
{
	struct webgpu_view_descriptor descriptor;
	struct webgpu_view *view;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.dimension = dimension;
	descriptor.shape.aspect = WEBGPU_ASPECT_ALL;
	descriptor.shape.base_level = level;
	descriptor.shape.levels = 1;
	descriptor.shape.base_layer = layer;
	descriptor.shape.layers = layers;
	view = (struct webgpu_view *)webgpu_object_make(WEBGPU_KIND_VIEW);
	if (view != NULL)
		webgpu_view_create(texture, view, &descriptor);

	return view;
}

/* A set of occlusion queries. */
static struct webgpu_query_set *
make_query_set(
	struct webgpu_device *device,
	uint32_t count)
{
	struct webgpu_query_set_descriptor descriptor;
	struct webgpu_query_set *query_set;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.type = WEBGPU_QUERY_OCCLUSION;
	descriptor.count = count;
	query_set = (struct webgpu_query_set *)webgpu_object_make(WEBGPU_KIND_QUERY_SET);
	if (query_set != NULL)
		webgpu_query_set_create(device, query_set, &descriptor);

	return query_set;
}

/* A color attachment that clears to zeros and stores. */
static struct webgpu_color_attachment
color_of(
	struct webgpu_object *view)
{
	struct webgpu_color_attachment color;

	memset(&color, 0, sizeof(color));
	color.view = view;
	color.load = WEBGPU_LOAD_CLEAR;
	color.store = WEBGPU_STORE_STORE;
	return color;
}

/* A pass of color attachments. */
static struct webgpu_render_pass_descriptor
pass_of(
	const struct webgpu_color_attachment *colors,
	uint32_t count)
{
	struct webgpu_render_pass_descriptor descriptor;

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.colors = colors;
	descriptor.color_count = count;
	descriptor.max_draws = 50000000;
	return descriptor;
}

/* A command encoder. */
static struct webgpu_encoder *
make_encoder(
	struct webgpu_device *device)
{
	struct webgpu_encoder *encoder;

	encoder = (struct webgpu_encoder *)webgpu_object_make(WEBGPU_KIND_ENCODER);
	if (encoder != NULL)
		webgpu_encoder_create(device, encoder, NULL);

	return encoder;
}

/* A render pass of an encoder. */
static struct webgpu_render_pass *
begin_pass(
	struct webgpu_encoder *encoder,
	const struct webgpu_render_pass_descriptor *descriptor)
{
	struct webgpu_render_pass *pass;

	pass = (struct webgpu_render_pass *)webgpu_object_make(WEBGPU_KIND_RENDER_PASS);
	if (pass != NULL)
		webgpu_render_pass_begin(encoder, pass, descriptor, NULL);

	return pass;
}

/* Finishes an encoder into a new command buffer. */
static struct webgpu_commands *
finish(
	struct webgpu_encoder *encoder)
{
	struct webgpu_commands *commands;

	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	if (commands != NULL)
		webgpu_encoder_finish(encoder, commands, NULL);

	return commands;
}

/* Checks that finish gave a good command buffer, or the one error with refusal in it. */
static void
expect_commands(
	const char *label,
	struct webgpu_commands *commands,
	const char *refusal)
{
	int is;

	if (refusal == NULL) {
		is = errors_are(0, NULL);
		test_check(label, commands != NULL && is != 0 && commands->object.invalid == 0);
		return;
	}

	is = errors_are(1, refusal);
	test_check(label, commands != NULL && is != 0 && commands->object.invalid != 0);
}

/* Begins and ends a pass of a new encoder, finishes it and checks the outcome. */
static void
expect_pass(
	const char *label,
	struct webgpu_device *device,
	const struct webgpu_render_pass_descriptor *descriptor,
	const char *refusal)
{
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;

	encoder = make_encoder(device);
	pass = begin_pass(encoder, descriptor);
	if (pass != NULL)
		webgpu_render_pass_end(pass);

	commands = finish(encoder);
	expect_commands(label, commands, refusal);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
}

/* The record of the first step of a command buffer, or NULL. */
static const struct webgpu_pass_record *
record_of(
	const struct webgpu_commands *commands)
{
	const struct webgpu_step *step;

	if (commands == NULL || commands->steps.steps.count == 0)
		return NULL;

	step = wb_vector_at(&commands->steps.steps, 0);
	if (step->kind != WEBGPU_STEP_BEGIN_RENDER)
		return NULL;

	return step->u.begin_render.record;
}

/* The life of the pass and its encoder. */
static void
check_states(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_render_pass *second;
	struct webgpu_commands *commands;

	device = open_device();
	texture = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	color = color_of(&texture->object);
	descriptor = pass_of(&color, 1);
	expect_pass("render pass: a plain pass", device, &descriptor, NULL);

	/* timestampWrites needs a feature no device has. */
	descriptor.timestamps = 1;
	expect_pass("render pass: timestampWrites", device, &descriptor, "timestampWrites");
	descriptor.timestamps = 0;

	/* A second pass of a locked encoder breaks it; the first ends, the second has nothing to unlock. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	second = begin_pass(encoder, &descriptor);
	webgpu_render_pass_end(pass);
	test_check("render pass: the first end of two is quiet", errors_are(0, NULL) != 0);
	webgpu_render_pass_end(second);
	test_check("render pass: the second end of two raises", errors_are(1, "the pass is not open") != 0);
	commands = finish(encoder);
	expect_commands("render pass: a second pass at once", commands, "while a pass is open");
	release_object(&commands->object);
	release_object(&second->recorder.object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* After end, every command raises at once. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_end(pass);
	webgpu_render_pass_end(pass);
	test_check("render pass: end twice", errors_are(1, "the pass is not open") != 0);
	webgpu_render_pass_set_stencil_reference(pass, 1);
	test_check("render pass: a command after end", errors_are(1, "after the end") != 0);
	commands = finish(encoder);
	expect_commands("render pass: the encoder is still good", commands, NULL);
	release_object(&commands->object);
	release_object(&pass->recorder.object);

	/* A pass of an ended encoder raises on its first command. */
	pass = begin_pass(encoder, &descriptor);
	test_check("render pass: begin on an ended encoder", errors_are(1, "after the end") != 0);
	webgpu_render_pass_set_stencil_reference(pass, 1);
	test_check("render pass: its commands are quiet", errors_are(0, NULL) != 0);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* A debug group left open breaks the encoder. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_recorder_push_group(&pass->recorder);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: an open debug group", commands, "debug group of the render pass");
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* More draws than maxDrawCount. */
	descriptor.max_draws = 2;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	pass->drawer.draws = 3;
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: draws past maxDrawCount", commands, "maxDrawCount");
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
	descriptor.max_draws = 50000000;

	/* A lost device raises nothing. */
	webgpu_device_lose(device, 0, "lost");
	test_forget_replies(&on);
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	test_check("render pass: a lost device is quiet", errors_are(0, NULL) != 0);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	release_object(&texture->object);
	close_device(device);
}

/* A color attachment's view: its format, its shape, its slice, its ops. */
static void
check_color(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *plain;
	struct webgpu_texture *sampled;
	struct webgpu_texture *snorm;
	struct webgpu_texture *levels;
	struct webgpu_texture *layered;
	struct webgpu_texture *volume;
	struct webgpu_texture *transient;
	struct webgpu_view *views[6];
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	uint32_t index;

	device = open_device();
	plain = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	sampled = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, BINDING);
	snorm = make_2d(device, WEBGPU_FORMAT_RGBA8SNORM, 1, BINDING);
	levels = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 1, 2, 1, RENDER);
	layered = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 2, 1, 1, RENDER);
	volume = make_texture(device, WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 4, 2, 1, RENDER);
	transient = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER | TRANSIENT);
	test_forget_replies(&on);
	descriptor = pass_of(&color, 1);

	/* The format must be one that is drawn into, and the view must allow it. */
	color = color_of(&sampled->object);
	expect_pass("render pass: no RENDER_ATTACHMENT", device, &descriptor, "cannot be drawn into");
	color = color_of(&snorm->object);
	expect_pass("render pass: rgba8snorm", device, &descriptor, "cannot be drawn into");

	/* One level and one layer. */
	color = color_of(&levels->object);
	expect_pass("render pass: a view of two levels", device, &descriptor, "cannot be drawn into");
	views[0] = make_view(levels, WEBGPU_VIEW_2D, 1, 0, 1);
	color = color_of(&views[0]->object);
	expect_pass("render pass: one level of two", device, &descriptor, NULL);
	views[1] = make_view(layered, WEBGPU_VIEW_2D_ARRAY, 0, 0, 2);
	color = color_of(&views[1]->object);
	expect_pass("render pass: a 2d-array view of two layers", device, &descriptor, "cannot be drawn into");
	views[2] = make_view(layered, WEBGPU_VIEW_2D_ARRAY, 0, 1, 1);
	color = color_of(&views[2]->object);
	expect_pass("render pass: a 2d-array view of one layer", device, &descriptor, NULL);

	/* A 3d view takes a slice within the depth of its level; others take none. */
	views[3] = make_view(volume, WEBGPU_VIEW_3D, 0, 0, 1);
	views[4] = make_view(volume, WEBGPU_VIEW_3D, 1, 0, 1);
	color = color_of(&views[3]->object);
	expect_pass("render pass: a 3d view with no depthSlice", device, &descriptor, "depthSlice");
	color.has_slice = 1;
	color.slice = 3;
	expect_pass("render pass: the last slice", device, &descriptor, NULL);
	color.slice = 4;
	expect_pass("render pass: a slice past the depth", device, &descriptor, "depthSlice");
	color = color_of(&views[4]->object);
	color.has_slice = 1;
	color.slice = 1;
	expect_pass("render pass: the last slice of level 1", device, &descriptor, NULL);
	color.slice = 2;
	expect_pass("render pass: a slice past level 1's depth", device, &descriptor, "depthSlice");
	color = color_of(&plain->object);
	color.has_slice = 1;
	expect_pass("render pass: a depthSlice of a 2d view", device, &descriptor, "takes no depthSlice");

	/* The ops; a transient attachment is cleared and discarded. */
	color = color_of(&plain->object);
	color.load = WEBGPU_LOAD_NONE;
	expect_pass("render pass: no loadOp", device, &descriptor, "needs a loadOp");
	color = color_of(&plain->object);
	color.store = WEBGPU_STORE_NONE;
	expect_pass("render pass: no storeOp", device, &descriptor, "needs a loadOp");
	color = color_of(&transient->object);
	color.store = WEBGPU_STORE_DISCARD;
	expect_pass("render pass: a transient attachment", device, &descriptor, NULL);
	color.load = WEBGPU_LOAD_LOAD;
	expect_pass("render pass: a transient attachment loaded", device, &descriptor, "transient");
	color = color_of(&transient->object);
	expect_pass("render pass: a transient attachment stored", device, &descriptor, "transient");

	/* A view of another device. */
	views[5] = make_view(plain, WEBGPU_VIEW_2D, 0, 0, 1);
	views[5]->object.invalid = 1;
	color = color_of(&views[5]->object);
	expect_pass("render pass: an invalid view", device, &descriptor, "invalid or of another device");

	for (index = 0; index < 6; index++)
		release_object(&views[index]->object);

	release_object(&plain->object);
	release_object(&sampled->object);
	release_object(&snorm->object);
	release_object(&levels->object);
	release_object(&layered->object);
	release_object(&volume->object);
	release_object(&transient->object);
	close_device(device);
}

/* The clearValue turned into values of the formats. */
static void
check_clear(
	void)
{
	/* The formats, the value given and the value kept (or whether it is refused). */
	static const struct {
		const char *label;
		enum webgpu_format format;
		double given[4];
		double kept[4];
		int refused;
	} cases[] = {
		{"render pass: r8uint clamps", WEBGPU_FORMAT_R8UINT, {300.0, 2.7, -0.5, 0.0}, {255.0, 2.0, 0.0, 0.0}, 0},
		{"render pass: a negative uint", WEBGPU_FORMAT_R8UINT, {-1.0, 0.0, 0.0, 0.0}, {0}, 1},
		{"render pass: the last u32", WEBGPU_FORMAT_R32UINT, {4294967295.0, 0.0, 0.0, 0.0}, {4294967295.0, 0.0, 0.0, 0.0}, 0},
		{"render pass: past u32", WEBGPU_FORMAT_R32UINT, {4294967296.0, 0.0, 0.0, 0.0}, {0}, 1},
		{"render pass: r8sint clamps", WEBGPU_FORMAT_R8SINT, {-129.0, 128.0, -2.7, 0.0}, {-128.0, 127.0, -2.0, 0.0}, 0},
		{"render pass: past i32", WEBGPU_FORMAT_R32SINT, {-2147483649.0, 0.0, 0.0, 0.0}, {0}, 1},
		{"render pass: the alpha of a missing channel", WEBGPU_FORMAT_R8UINT, {0.0, 0.0, 0.0, -1.0}, {0}, 1},
		{"render pass: rgb10a2uint clamps", WEBGPU_FORMAT_RGB10A2UINT, {2000.0, 1023.0, 0.0, 7.0}, {1023.0, 1023.0, 0.0, 3.0}, 0},
		{"render pass: the largest float", WEBGPU_FORMAT_RGBA32FLOAT, {3.4028234663852886e38, -1.5, 0.0, 1.0}, {3.4028234663852886e38, -1.5, 0.0, 1.0}, 0},
		{"render pass: past f32", WEBGPU_FORMAT_RGBA8UNORM, {1e39, 0.0, 0.0, 0.0}, {0}, 1},
		{"render pass: an infinite value", WEBGPU_FORMAT_RGBA8UNORM, {HUGE_VAL, 0.0, 0.0, 0.0}, {0}, 1},
		{"render pass: a float kept", WEBGPU_FORMAT_RGBA8UNORM, {0.5, 2.0, -1.0, 1.0}, {0.5, 2.0, -1.0, 1.0}, 0},
	};
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_pass_record *record;
	size_t index;

	device = open_device();
	descriptor = pass_of(&color, 1);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		texture = make_2d(device, cases[index].format, 1, RENDER);
		color = color_of(&texture->object);
		memcpy(color.clear, cases[index].given, sizeof(color.clear));
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		if (cases[index].refused != 0) {
			expect_commands(cases[index].label, commands, "clearValue");
		} else {
			expect_commands(cases[index].label, commands, NULL);
			record = record_of(commands);
			test_check(cases[index].label, record != NULL && memcmp(record->colors[0].clear, cases[index].kept, sizeof(cases[index].kept)) == 0);
		}

		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
		release_object(&texture->object);
	}

	/* A load that does not clear does not look at the value. */
	texture = make_2d(device, WEBGPU_FORMAT_R8UINT, 1, RENDER);
	color = color_of(&texture->object);
	color.clear[0] = -1.0;
	color.load = WEBGPU_LOAD_LOAD;
	expect_pass("render pass: load ignores the clearValue", device, &descriptor, NULL);
	release_object(&texture->object);
	close_device(device);
}

/* The number of color places and the bytes of a sample. */
static void
check_limits_of_colors(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *wide[2];
	struct webgpu_texture *narrow;
	struct webgpu_color_attachment colors[9];
	struct webgpu_render_pass_descriptor descriptor;

	device = open_device();
	narrow = make_2d(device, WEBGPU_FORMAT_R8UNORM, 1, RENDER);
	wide[0] = make_2d(device, WEBGPU_FORMAT_RGBA32FLOAT, 1, RENDER);
	wide[1] = make_2d(device, WEBGPU_FORMAT_RGBA32FLOAT, 1, RENDER);
	memset(colors, 0, sizeof(colors));
	colors[7] = color_of(&narrow->object);
	descriptor = pass_of(colors, 8);
	expect_pass("render pass: eight places", device, &descriptor, NULL);
	descriptor = pass_of(colors, 9);
	expect_pass("render pass: nine places", device, &descriptor, "maxColorAttachments");

	/* A pass of only empty places draws into nothing. */
	colors[7].view = NULL;
	descriptor = pass_of(colors, 8);
	expect_pass("render pass: no attachment", device, &descriptor, "no attachment");
	descriptor = pass_of(colors, 0);
	expect_pass("render pass: an empty list", device, &descriptor, "no attachment");

	/* 16 + 16 bytes are the most; one more byte is past. */
	colors[0] = color_of(&wide[0]->object);
	colors[1] = color_of(&wide[1]->object);
	descriptor = pass_of(colors, 2);
	expect_pass("render pass: 32 bytes a sample", device, &descriptor, NULL);
	colors[2] = color_of(&narrow->object);
	descriptor = pass_of(colors, 3);
	expect_pass("render pass: 33 bytes a sample", device, &descriptor, "maxColorAttachmentBytesPerSample");

	release_object(&narrow->object);
	release_object(&wide[0]->object);
	release_object(&wide[1]->object);
	close_device(device);
}

/* The resolve target of a multisampled attachment. */
static void
check_resolve(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *integers;
	struct webgpu_texture *target;
	struct webgpu_texture *single;
	struct webgpu_texture *samples;
	struct webgpu_texture *small;
	struct webgpu_texture *other;
	struct webgpu_texture *volume;
	struct webgpu_texture *integer_target;
	struct webgpu_texture *transient;
	struct webgpu_view *slice;
	struct webgpu_color_attachment colors[2];
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_pass_record *record;

	device = open_device();
	source = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 4, RENDER);
	integers = make_2d(device, WEBGPU_FORMAT_RGBA8UINT, 4, RENDER);
	target = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	single = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	samples = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 4, RENDER);
	small = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 1, 1, 1, RENDER);
	other = make_2d(device, WEBGPU_FORMAT_BGRA8UNORM, 1, RENDER);
	volume = make_texture(device, WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 2, 1, 1, RENDER);
	integer_target = make_2d(device, WEBGPU_FORMAT_RGBA8UINT, 1, RENDER);
	transient = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER | TRANSIENT);
	slice = make_view(volume, WEBGPU_VIEW_3D, 0, 0, 1);
	test_forget_replies(&on);
	descriptor = pass_of(colors, 1);

	/* A good resolve, recorded with its views. */
	colors[0] = color_of(&source->object);
	colors[0].resolve = &target->object;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a resolve", commands, NULL);
	record = record_of(commands);
	test_check("render pass: the resolve is recorded", record != NULL && record->colors[0].resolve != NULL && record->colors[0].resolve->texture == target && record->targets.samples == 4);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* Each rule of the target. */
	colors[0] = color_of(&single->object);
	colors[0].resolve = &target->object;
	expect_pass("render pass: resolving one sample", device, &descriptor, "nothing to resolve");
	colors[0] = color_of(&source->object);
	colors[0].resolve = &samples->object;
	expect_pass("render pass: a multisampled target", device, &descriptor, "more than one sample");
	colors[0].resolve = &small->object;
	expect_pass("render pass: a target of another size", device, &descriptor, "not of its size");
	colors[0].resolve = &other->object;
	expect_pass("render pass: a target of another format", device, &descriptor, "not of its format");
	colors[0].resolve = &slice->object;
	expect_pass("render pass: a 3d target", device, &descriptor, "cannot be resolved into");
	colors[0].resolve = &transient->object;
	expect_pass("render pass: a transient target", device, &descriptor, "is transient");
	colors[0] = color_of(&integers->object);
	colors[0].resolve = &integer_target->object;
	expect_pass("render pass: a format that does not resolve", device, &descriptor, "cannot be resolved");

	/* Two attachments into one target overlap. */
	colors[0] = color_of(&source->object);
	colors[0].resolve = &target->object;
	colors[1] = color_of(&samples->object);
	colors[1].resolve = &target->object;
	descriptor = pass_of(colors, 2);
	expect_pass("render pass: two resolves into one target", device, &descriptor, "same part");

	release_object(&slice->object);
	release_object(&source->object);
	release_object(&integers->object);
	release_object(&target->object);
	release_object(&single->object);
	release_object(&samples->object);
	release_object(&small->object);
	release_object(&other->object);
	release_object(&volume->object);
	release_object(&integer_target->object);
	release_object(&transient->object);
	close_device(device);
}

/* One size and one sample count, and the shape of the pass. */
static void
check_shapes(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *color;
	struct webgpu_texture *small;
	struct webgpu_texture *depth;
	struct webgpu_texture *sampled_depth;
	struct webgpu_color_attachment colors[3];
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_pass_record *record;

	device = open_device();
	color = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	small = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 1, 1, 1, RENDER);
	depth = make_2d(device, WEBGPU_FORMAT_DEPTH32FLOAT, 1, RENDER);
	sampled_depth = make_2d(device, WEBGPU_FORMAT_DEPTH32FLOAT, 4, RENDER);
	memset(colors, 0, sizeof(colors));
	colors[0] = color_of(&color->object);
	colors[1] = color_of(&small->object);
	descriptor = pass_of(colors, 2);
	expect_pass("render pass: two sizes", device, &descriptor, "not have one size");

	/* A depth attachment of another sample count. */
	descriptor = pass_of(colors, 1);
	descriptor.depth.view = &sampled_depth->object;
	descriptor.depth.depth_load = WEBGPU_LOAD_CLEAR;
	descriptor.depth.depth_store = WEBGPU_STORE_STORE;
	descriptor.depth.has_depth = 1;
	expect_pass("render pass: two sample counts", device, &descriptor, "not have one sample count");

	/* An empty place between two, one at the end, and a depth format. */
	memset(colors, 0, sizeof(colors));
	colors[1] = color_of(&color->object);
	descriptor = pass_of(colors, 3);
	descriptor.depth.view = &depth->object;
	descriptor.depth.depth_load = WEBGPU_LOAD_CLEAR;
	descriptor.depth.depth_store = WEBGPU_STORE_STORE;
	descriptor.depth.has_depth = 1;
	descriptor.depth.depth = 1.0f;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	test_check("render pass: the shape of the pass", pass->targets.count == 2 && pass->targets.formats[0] == WEBGPU_FORMAT_NONE &&
	           pass->targets.formats[1] == WEBGPU_FORMAT_RGBA8UNORM && pass->targets.depth == WEBGPU_FORMAT_DEPTH32FLOAT &&
	           pass->targets.samples == 1 && pass->size.width == 8 && pass->size.height == 8);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a color in the middle and depth", commands, NULL);
	record = record_of(commands);
	test_check("render pass: the record's places", record != NULL && record->color_count == 3 && record->colors[0].view == NULL && record->colors[1].view != NULL && record->colors[2].view == NULL);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	release_object(&color->object);
	release_object(&small->object);
	release_object(&depth->object);
	release_object(&sampled_depth->object);
	close_device(device);
}

/* Every combination of read-only and given ops of every depth and stencil format. */
static void
check_depth(
	void)
{
	static const struct {
		enum webgpu_format format;
		int depth, stencil;
	} formats[] = {
		{WEBGPU_FORMAT_STENCIL8, 0, 1},
		{WEBGPU_FORMAT_DEPTH16UNORM, 1, 0},
		{WEBGPU_FORMAT_DEPTH24PLUS, 1, 0},
		{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 1, 1},
		{WEBGPU_FORMAT_DEPTH32FLOAT, 1, 0},
	};
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_render_pass_descriptor descriptor;
	char label[96];
	uint32_t bits;
	size_t index;
	int depth_only;
	int stencil_only;
	int depth_given;
	int stencil_given;
	int good;

	device = open_device();
	for (index = 0; index < sizeof(formats) / sizeof(formats[0]); index++) {
		texture = make_2d(device, formats[index].format, 1, RENDER);
		for (bits = 0; bits < 16U; bits++) {
			depth_only = (bits & 1U) != 0U;
			stencil_only = (bits & 2U) != 0U;
			depth_given = (bits & 4U) != 0U;
			stencil_given = (bits & 8U) != 0U;
			descriptor = pass_of(NULL, 0);
			descriptor.depth.view = &texture->object;
			descriptor.depth.depth_read_only = (uint8_t)depth_only;
			descriptor.depth.stencil_read_only = (uint8_t)stencil_only;
			if (depth_given != 0) {
				descriptor.depth.depth_load = WEBGPU_LOAD_LOAD;
				descriptor.depth.depth_store = WEBGPU_STORE_STORE;
			}

			if (stencil_given != 0) {
				descriptor.depth.stencil_load = WEBGPU_LOAD_LOAD;
				descriptor.depth.stencil_store = WEBGPU_STORE_DISCARD;
			}

			/* An aspect that is there and written needs its ops, and only then. */
			good = depth_given == (formats[index].depth != 0 && depth_only == 0) &&
			       stencil_given == (formats[index].stencil != 0 && stencil_only == 0);
			snprintf(label, sizeof(label), "render pass: depth format %d, case %u", (int)index, (unsigned int)bits);
			expect_pass(label, device, &descriptor, good != 0 ? NULL : "Op");
		}

		release_object(&texture->object);
	}

	close_device(device);
}

/* The other rules of the depth-stencil attachment. */
static void
check_depth_rules(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *depth;
	struct webgpu_texture *both;
	struct webgpu_texture *color;
	struct webgpu_texture *sampled;
	struct webgpu_texture *transient;
	struct webgpu_color_attachment attachment;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_render_pass_descriptor base;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_pass_record *record;

	device = open_device();
	depth = make_2d(device, WEBGPU_FORMAT_DEPTH32FLOAT, 1, RENDER);
	both = make_2d(device, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 1, RENDER);
	color = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	sampled = make_2d(device, WEBGPU_FORMAT_DEPTH32FLOAT, 1, BINDING);
	transient = make_2d(device, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 1, RENDER | TRANSIENT);
	test_forget_replies(&on);
	base = pass_of(NULL, 0);
	base.depth.view = &depth->object;
	base.depth.depth_load = WEBGPU_LOAD_CLEAR;
	base.depth.depth_store = WEBGPU_STORE_STORE;
	base.depth.has_depth = 1;

	/* The clear value of depth is needed and lies in 0 to 1. */
	descriptor = base;
	expect_pass("render pass: a depth of 0", device, &descriptor, NULL);
	descriptor.depth.depth = 1.0f;
	expect_pass("render pass: a depth of 1", device, &descriptor, NULL);
	descriptor.depth.depth = 1.5f;
	expect_pass("render pass: a depth of 1.5", device, &descriptor, "depthClearValue");
	descriptor.depth.depth = -0.25f;
	expect_pass("render pass: a negative depth", device, &descriptor, "depthClearValue");
	descriptor = base;
	descriptor.depth.has_depth = 0;
	expect_pass("render pass: no depthClearValue", device, &descriptor, "depthClearValue");
	descriptor.depth.depth_load = WEBGPU_LOAD_LOAD;
	descriptor.depth.depth = 5.0f;
	expect_pass("render pass: load ignores the depth value", device, &descriptor, NULL);

	/* The view. */
	descriptor = base;
	descriptor.depth.view = &color->object;
	expect_pass("render pass: a color format as depth", device, &descriptor, "holds no depth");
	descriptor.depth.view = &sampled->object;
	expect_pass("render pass: a depth view with no RENDER_ATTACHMENT", device, &descriptor, "cannot be drawn into");
	memset(&attachment, 0, sizeof(attachment));
	attachment = color_of(&depth->object);
	descriptor = pass_of(&attachment, 1);
	expect_pass("render pass: a depth format as color", device, &descriptor, "cannot be drawn into");

	/* A transient depth-stencil attachment is cleared and discarded on both aspects. */
	descriptor = base;
	descriptor.depth.view = &transient->object;
	descriptor.depth.depth_store = WEBGPU_STORE_DISCARD;
	descriptor.depth.stencil_load = WEBGPU_LOAD_CLEAR;
	descriptor.depth.stencil_store = WEBGPU_STORE_DISCARD;
	expect_pass("render pass: a transient depth-stencil", device, &descriptor, NULL);
	descriptor.depth.stencil_store = WEBGPU_STORE_STORE;
	expect_pass("render pass: a transient stencil stored", device, &descriptor, "transient stencil");
	descriptor.depth.stencil_store = WEBGPU_STORE_DISCARD;
	descriptor.depth.depth_load = WEBGPU_LOAD_LOAD;
	expect_pass("render pass: a transient depth loaded", device, &descriptor, "transient depth");

	/* The stencil's clear value is cut to 8 bits. */
	descriptor = base;
	descriptor.depth.view = &both->object;
	descriptor.depth.stencil_load = WEBGPU_LOAD_CLEAR;
	descriptor.depth.stencil_store = WEBGPU_STORE_STORE;
	descriptor.depth.stencil = 0x1ffU;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a stencil clear", commands, NULL);
	record = record_of(commands);
	test_check("render pass: the stencil is 8 bits", record != NULL && record->depth.stencil == 0xffU && record->targets.count == 0 && record->targets.depth == WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	release_object(&depth->object);
	release_object(&both->object);
	release_object(&color->object);
	release_object(&sampled->object);
	release_object(&transient->object);
	close_device(device);
}

/* No part of a texture is drawn into twice. */
static void
check_overlap(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *plain;
	struct webgpu_texture *layered;
	struct webgpu_texture *volume;
	struct webgpu_view *views[4];
	struct webgpu_color_attachment colors[2];
	struct webgpu_render_pass_descriptor descriptor;
	uint32_t index;

	device = open_device();
	plain = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	layered = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 2, 1, 1, RENDER);
	volume = make_texture(device, WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 2, 1, 1, RENDER);
	views[0] = make_view(plain, WEBGPU_VIEW_2D, 0, 0, 1);
	views[1] = make_view(layered, WEBGPU_VIEW_2D, 0, 0, 1);
	views[2] = make_view(layered, WEBGPU_VIEW_2D, 0, 1, 1);
	views[3] = make_view(volume, WEBGPU_VIEW_3D, 0, 0, 1);
	descriptor = pass_of(colors, 2);

	colors[0] = color_of(&views[0]->object);
	colors[1] = color_of(&plain->object);
	expect_pass("render pass: one view and the texture itself", device, &descriptor, "same part");
	colors[0] = color_of(&views[1]->object);
	colors[1] = color_of(&views[2]->object);
	expect_pass("render pass: two layers", device, &descriptor, NULL);
	colors[1] = color_of(&views[1]->object);
	expect_pass("render pass: one layer twice", device, &descriptor, "same part");

	/* Two slices of one level of a 3d texture do not overlap. */
	colors[0] = color_of(&views[3]->object);
	colors[1] = color_of(&views[3]->object);
	colors[0].has_slice = 1;
	colors[1].has_slice = 1;
	colors[1].slice = 1;
	expect_pass("render pass: two slices", device, &descriptor, NULL);
	colors[1].slice = 0;
	expect_pass("render pass: one slice twice", device, &descriptor, "same part");

	for (index = 0; index < 4; index++)
		release_object(&views[index]->object);

	release_object(&plain->object);
	release_object(&layered->object);
	release_object(&volume->object);
	close_device(device);
}

/* The viewport, the scissor rect, the blend constant and the stencil reference. */
static void
check_state_commands(
	void)
{
	/* The viewport's values and whether they pass; a device's largest texture is 8192 texels. */
	static const struct {
		const char *label;
		float x, y, width, height, min_depth, max_depth;
		int good;
	} viewports[] = {
		{"render pass: the whole attachment", 0, 0, 8, 8, 0, 1, 1},
		{"render pass: the least corner", -16384, -16384, 0, 0, 0, 0, 1},
		{"render pass: x below the range", -16385, 0, 8, 8, 0, 1, 0},
		{"render pass: y below the range", 0, -16385, 8, 8, 0, 1, 0},
		{"render pass: the widest", 8191, 0, 8192, 8, 0, 1, 1},
		{"render pass: past the right edge", 8192, 0, 8192, 8, 0, 1, 0},
		{"render pass: past the bottom edge", 0, 8192, 8, 8192, 0, 1, 0},
		{"render pass: wider than a texture", 0, 0, 8193, 8, 0, 1, 0},
		{"render pass: taller than a texture", 0, 0, 8, 8193, 0, 1, 0},
		{"render pass: a negative width", 0, 0, -1, 8, 0, 1, 0},
		{"render pass: a negative height", 0, 0, 8, -1, 0, 1, 0},
		{"render pass: a least depth past most", 0, 0, 8, 8, 0.75f, 0.5f, 0},
		{"render pass: a depth above 1", 0, 0, 8, 8, 0, 1.5f, 0},
		{"render pass: a depth below 0", 0, 0, 8, 8, -0.5f, 1, 0},
		{"render pass: a NaN", NAN, 0, 8, 8, 0, 1, 0},
	};
	static const struct {
		const char *label;
		uint32_t x, y, width, height;
		int good;
	} scissors[] = {
		{"render pass: a scissor of everything", 0, 0, 8, 8, 1},
		{"render pass: an empty scissor at the corner", 8, 8, 0, 0, 1},
		{"render pass: a scissor one past the right", 1, 0, 8, 8, 0},
		{"render pass: a scissor one past the bottom", 0, 1, 8, 8, 0},
		{"render pass: a scissor that wraps around", UINT32_MAX, 0, 1, 1, 0},
	};
	static const double blue[4] = {0.0, 0.25, 1.0, 1.0};
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	const struct webgpu_step *step;
	size_t index;

	device = open_device();
	texture = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	color = color_of(&texture->object);
	descriptor = pass_of(&color, 1);
	for (index = 0; index < sizeof(viewports) / sizeof(viewports[0]); index++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		webgpu_render_pass_set_viewport(pass, viewports[index].x, viewports[index].y, viewports[index].width, viewports[index].height, viewports[index].min_depth, viewports[index].max_depth);
		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		expect_commands(viewports[index].label, commands, viewports[index].good != 0 ? NULL : "setViewport");
		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	for (index = 0; index < sizeof(scissors) / sizeof(scissors[0]); index++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		webgpu_render_pass_set_scissor(pass, scissors[index].x, scissors[index].y, scissors[index].width, scissors[index].height);
		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		expect_commands(scissors[index].label, commands, scissors[index].good != 0 ? NULL : "setScissorRect");
		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	/* The steps hold the values given. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_set_viewport(pass, 1, 2, 3, 4, 0.25f, 0.75f);
	webgpu_render_pass_set_blend_constant(pass, blue);
	webgpu_render_pass_set_stencil_reference(pass, 0x123U);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: the state commands", commands, NULL);
	test_check("render pass: five steps", commands->steps.steps.count == 5);
	if (commands->steps.steps.count == 5) {
		step = wb_vector_at(&commands->steps.steps, 1);
		test_check("render pass: the viewport step", step->kind == WEBGPU_STEP_SET_VIEWPORT && step->u.viewport.x == 1.0f && step->u.viewport.height == 4.0f && step->u.viewport.max_depth == 0.75f);
		step = wb_vector_at(&commands->steps.steps, 2);
		test_check("render pass: the blend constant step", step->kind == WEBGPU_STEP_SET_BLEND_CONSTANT && step->u.blend.color[1] == 0.25 && step->u.blend.color[2] == 1.0);
		step = wb_vector_at(&commands->steps.steps, 3);
		test_check("render pass: the reference step", step->kind == WEBGPU_STEP_SET_STENCIL_REFERENCE && step->u.reference == 0x123U);
		step = wb_vector_at(&commands->steps.steps, 4);
		test_check("render pass: the end step", step->kind == WEBGPU_STEP_END_RENDER);
	}

	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
	release_object(&texture->object);
	close_device(device);
}

/* The occlusion queries. */
static void
check_queries(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_query_set *queries;
	struct webgpu_query_set *none;
	struct webgpu_query_set *timestamps;
	struct webgpu_query_set_descriptor timestamp_descriptor;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *list[1];
	const struct webgpu_pass_record *record;
	uint32_t round;
	static const struct {
		const char *label;
		const char *refusal;
	} rounds[] = {
		{"render pass: two queries", NULL},
		{"render pass: an index past the set", "past the query set"},
		{"render pass: an index used twice", "used in this pass already"},
		{"render pass: a query inside a query", "open already"},
		{"render pass: an end with no query", "no query is open"},
		{"render pass: a query left open", "still open"},
	};

	device = open_device();
	texture = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	queries = make_query_set(device, 9);
	none = make_query_set(device, 0);
	memset(&timestamp_descriptor, 0, sizeof(timestamp_descriptor));
	timestamp_descriptor.type = WEBGPU_QUERY_TIMESTAMP;
	timestamp_descriptor.count = 2;
	timestamps = (struct webgpu_query_set *)webgpu_object_make(WEBGPU_KIND_QUERY_SET);
	webgpu_query_set_create(device, timestamps, &timestamp_descriptor);
	test_forget_replies(&on);
	color = color_of(&texture->object);
	descriptor = pass_of(&color, 1);
	descriptor.occlusion = queries;
	for (round = 0; round < sizeof(rounds) / sizeof(rounds[0]); round++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		if (round == 0) {
			webgpu_render_pass_begin_occlusion(pass, 8);
			webgpu_render_pass_end_occlusion(pass);
			webgpu_render_pass_begin_occlusion(pass, 0);
			webgpu_render_pass_end_occlusion(pass);
		} else if (round == 1) {
			webgpu_render_pass_begin_occlusion(pass, 9);
		} else if (round == 2) {
			webgpu_render_pass_begin_occlusion(pass, 3);
			webgpu_render_pass_end_occlusion(pass);
			webgpu_render_pass_begin_occlusion(pass, 3);
		} else if (round == 3) {
			webgpu_render_pass_begin_occlusion(pass, 1);
			webgpu_render_pass_begin_occlusion(pass, 2);
		} else if (round == 4) {
			webgpu_render_pass_end_occlusion(pass);
		} else {
			webgpu_render_pass_begin_occlusion(pass, 1);
		}

		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		expect_commands(rounds[round].label, commands, rounds[round].refusal);
		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	/* A set with no query, one of timestamps (invalid without the feature) and none at all. */
	descriptor.occlusion = none;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_begin_occlusion(pass, 0);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a set of no query", commands, "past the query set");
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
	descriptor.occlusion = timestamps;
	expect_pass("render pass: a set that is not of occlusion", device, &descriptor, "occlusionQuerySet");
	descriptor.occlusion = NULL;
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	webgpu_render_pass_begin_occlusion(pass, 0);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: no query set", commands, "has no occlusionQuerySet");
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	/* A destroyed set is only used once a query of it begins. */
	descriptor.occlusion = queries;
	for (round = 0; round < 2; round++) {
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		if (round == 1) {
			webgpu_render_pass_begin_occlusion(pass, 0);
			webgpu_render_pass_end_occlusion(pass);
		}

		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		record = record_of(commands);
		test_check("render pass: the record names the set once used", record != NULL && record->query_set == (round == 1 ? queries : NULL));
		if (round == 1)
			webgpu_query_set_destroy(queries);
		else
			queries->object.destroyed = 1;

		list[0] = commands;
		webgpu_queue_submit(device, list, 1);
		if (round == 0) {
			test_check("render pass: a set no query used may be destroyed", errors_are(0, NULL) != 0);
			queries->object.destroyed = 0;
		} else {
			test_check("render pass: a set a query used may not be", errors_are(1, "destroyed") != 0);
		}

		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	/* The page may drop the set while the pass is open; the pass keeps it. */
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	release_object(&queries->object);
	webgpu_render_pass_begin_occlusion(pass, 8);
	webgpu_render_pass_end_occlusion(pass);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a set the page dropped", commands, NULL);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	release_object(&texture->object);
	release_object(&none->object);
	release_object(&timestamps->object);
	close_device(device);
}

/* The uses of the whole pass: the attachments, and what a group bound in it adds. */
static void
check_scope(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *depth;
	struct webgpu_texture *volume;
	struct webgpu_view *slice;
	struct webgpu_layout_entry entry;
	struct webgpu_group_layout_descriptor layout_descriptor;
	struct webgpu_group_layout *layouts[2];
	struct webgpu_binding_value value;
	struct webgpu_group *groups[2];
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_conflict conflict;
	uint32_t round;
	int error;

	device = open_device();
	depth = make_2d(device, WEBGPU_FORMAT_DEPTH32FLOAT, 1, RENDER | BINDING);
	volume = make_texture(device, WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 2, 1, 1, RENDER | BINDING);
	slice = make_view(volume, WEBGPU_VIEW_3D, 0, 0, 1);

	/* A group that samples the depth texture, and one that samples the 3d one. */
	memset(&entry, 0, sizeof(entry));
	entry.visibility = WEBGPU_STAGE_FRAGMENT;
	entry.kind = WEBGPU_BINDING_TEXTURE;
	entry.named = 1;
	entry.sample = WEBGPU_SAMPLE_DEPTH;
	entry.dimension = WEBGPU_VIEW_2D;
	memset(&layout_descriptor, 0, sizeof(layout_descriptor));
	layout_descriptor.entries = &entry;
	layout_descriptor.count = 1;
	layouts[0] = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_group_layout_create(device, layouts[0], &layout_descriptor);
	entry.sample = WEBGPU_SAMPLE_FLOAT;
	entry.dimension = WEBGPU_VIEW_3D;
	layouts[1] = (struct webgpu_group_layout *)webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
	webgpu_group_layout_create(device, layouts[1], &layout_descriptor);
	memset(&value, 0, sizeof(value));
	value.size = UINT64_MAX;
	value.resource = &depth->object;
	groups[0] = (struct webgpu_group *)webgpu_object_make(WEBGPU_KIND_GROUP);
	webgpu_group_create(device, groups[0], layouts[0], &value, 1, "depth");
	value.resource = &slice->object;
	groups[1] = (struct webgpu_group *)webgpu_object_make(WEBGPU_KIND_GROUP);
	webgpu_group_create(device, groups[1], layouts[1], &value, 1, "volume");
	test_check("render pass: the groups are made", errors_are(0, NULL) != 0);

	/* A read-only depth attachment may be sampled; a written one may not. */
	descriptor = pass_of(NULL, 0);
	descriptor.depth.view = &depth->object;
	for (round = 0; round < 2; round++) {
		descriptor.depth.depth_read_only = round == 0 ? 1 : 0;
		descriptor.depth.depth_load = round == 0 ? WEBGPU_LOAD_NONE : WEBGPU_LOAD_LOAD;
		descriptor.depth.depth_store = round == 0 ? WEBGPU_STORE_NONE : WEBGPU_STORE_STORE;
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		error = webgpu_group_uses(groups[0], pass->drawer.scope, &conflict);
		test_check("render pass: sampling the depth attachment", error == 0 ? round == 0 : round == 1);
		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		expect_commands("render pass: sampled depth at end", commands, round == 0 ? NULL : "two ways");
		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	/* A level of a 3d texture drawn into cannot be sampled in the pass. */
	color = color_of(&slice->object);
	color.has_slice = 1;
	descriptor = pass_of(&color, 1);
	encoder = make_encoder(device);
	pass = begin_pass(encoder, &descriptor);
	error = webgpu_group_uses(groups[1], pass->drawer.scope, &conflict);
	test_check("render pass: sampling a drawn 3d level", error != 0);
	webgpu_render_pass_end(pass);
	commands = finish(encoder);
	expect_commands("render pass: a drawn 3d level sampled", commands, "two ways");
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);

	release_object(&groups[0]->object);
	release_object(&groups[1]->object);
	release_object(&layouts[0]->object);
	release_object(&layouts[1]->object);
	release_object(&slice->object);
	release_object(&depth->object);
	release_object(&volume->object);
	close_device(device);
}

/* What the list holds of a pass, and what a submit checks of it. */
static void
check_recorded(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *list[1];
	const struct webgpu_pass_record *record;
	uint32_t round;

	device = open_device();
	for (round = 0; round < 2; round++) {
		texture = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
		color = color_of(&texture->object);
		descriptor = pass_of(&color, 1);
		encoder = make_encoder(device);
		pass = begin_pass(encoder, &descriptor);
		webgpu_render_pass_end(pass);
		commands = finish(encoder);
		expect_commands("render pass: recorded", commands, NULL);
		record = record_of(commands);
		test_check("render pass: the scope of the record", record != NULL && record->scope != NULL && webgpu_scope_count(record->scope) == 1 && pass->drawer.scope == NULL);

		/* The page may drop the texture; the list keeps it. */
		if (round == 1)
			webgpu_texture_destroy(texture);

		release_object(&texture->object);
		list[0] = commands;
		webgpu_queue_submit(device, list, 1);
		if (round == 0)
			test_check("render pass: submitted", errors_are(0, NULL) != 0);
		else
			test_check("render pass: a destroyed attachment", errors_are(1, "destroyed") != 0);

		release_object(&commands->object);
		release_object(&pass->recorder.object);
		release_object(&encoder->recorder.object);
	}

	close_device(device);
}

/* The same commands through the command stream. */
static void
check_stream(
	void)
{
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_query_set *queries;
	struct webgpu_color_attachment color;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_command_render_pass begin;
	struct webgpu_command_viewport viewport;
	struct webgpu_command_scissor scissor;
	struct webgpu_command_blend_constant blend;
	struct webgpu_command_render_value value;
	struct webgpu_command_render_name name;
	struct webgpu_command_finish finished;
	struct webgpu_tail tail;
	const struct webgpu_pass_record *record;

	device = open_device();
	texture = make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER);
	queries = make_query_set(device, 2);
	encoder = make_encoder(device);
	pass = (struct webgpu_render_pass *)webgpu_object_make(WEBGPU_KIND_RENDER_PASS);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_client_init(&client, stream_flush, &on);

	color = color_of(&texture->object);
	memset(&begin, 0, sizeof(begin));
	begin.encoder = encoder;
	begin.pass = pass;
	begin.descriptor = pass_of(NULL, 1);
	begin.descriptor.occlusion = queries;
	tail.bytes = &color;
	tail.size = sizeof(color);
	tail.place = (uint32_t)(offsetof(struct webgpu_command_render_pass, descriptor) + offsetof(struct webgpu_render_pass_descriptor, colors));
	webgpu_client_put(&client, WEBGPU_OP_RENDER_PASS, &begin, sizeof(begin), &tail, 1);
	memset(&color, 0, sizeof(color));
	memset(&viewport, 0, sizeof(viewport));
	viewport.pass = pass;
	viewport.width = 8;
	viewport.height = 8;
	viewport.max_depth = 1;
	webgpu_client_put(&client, WEBGPU_OP_SET_VIEWPORT, &viewport, sizeof(viewport), NULL, 0);
	memset(&scissor, 0, sizeof(scissor));
	scissor.pass = pass;
	scissor.width = 4;
	scissor.height = 4;
	webgpu_client_put(&client, WEBGPU_OP_SET_SCISSOR, &scissor, sizeof(scissor), NULL, 0);
	memset(&blend, 0, sizeof(blend));
	blend.pass = pass;
	blend.color[3] = 0.5;
	webgpu_client_put(&client, WEBGPU_OP_SET_BLEND_CONSTANT, &blend, sizeof(blend), NULL, 0);
	memset(&value, 0, sizeof(value));
	value.pass = pass;
	value.value = 7;
	webgpu_client_put(&client, WEBGPU_OP_SET_STENCIL_REFERENCE, &value, sizeof(value), NULL, 0);
	value.value = 1;
	webgpu_client_put(&client, WEBGPU_OP_BEGIN_OCCLUSION, &value, sizeof(value), NULL, 0);
	memset(&name, 0, sizeof(name));
	name.pass = pass;
	webgpu_client_put(&client, WEBGPU_OP_END_OCCLUSION, &name, sizeof(name), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_RENDER_END, &name, sizeof(name), NULL, 0);
	memset(&finished, 0, sizeof(finished));
	finished.encoder = encoder;
	finished.commands = commands;
	webgpu_client_put(&client, WEBGPU_OP_ENCODER_FINISH, &finished, sizeof(finished), NULL, 0);
	webgpu_client_flush(&client);

	test_check("render pass: the stream ran the pass", errors_are(0, NULL) != 0 && commands->steps.steps.count == 8 && commands->object.invalid == 0);
	record = record_of(commands);
	test_check("render pass: the tail's attachment", record != NULL && record->color_count == 1 && record->colors[0].view != NULL && record->colors[0].view->texture == texture);

	webgpu_client_finish(&client);
	release_object(&commands->object);
	release_object(&pass->recorder.object);
	release_object(&encoder->recorder.object);
	release_object(&queries->object);
	release_object(&texture->object);
	close_device(device);
}

/* Fails each allocation in turn through a whole pass; nothing may leak or crash. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	pending = 0;
	for (countdown = 1; countdown < SWEEP_MOST && pending == 0; countdown++) {
		test_allocation_fail(countdown);
		run_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
	}

	test_check("render pass: every allocation of a pass failed once", pending != 0);
}

/* A pass of a multisampled color with a resolve, a depth attachment and a query, then a submit. */
static void
run_scenario(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *target;
	struct webgpu_texture *depth;
	struct webgpu_query_set *queries;
	struct webgpu_color_attachment color;
	struct webgpu_render_pass_descriptor descriptor;
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_commands *commands;
	struct webgpu_commands *list[1];

	device = open_device();
	source = device != NULL ? make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 4, RENDER) : NULL;
	target = device != NULL ? make_2d(device, WEBGPU_FORMAT_RGBA8UNORM, 1, RENDER) : NULL;
	depth = device != NULL ? make_2d(device, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 4, RENDER) : NULL;
	queries = device != NULL ? make_query_set(device, 4) : NULL;
	encoder = device != NULL ? make_encoder(device) : NULL;
	pass = NULL;
	commands = NULL;
	if (source != NULL && target != NULL && depth != NULL && queries != NULL && encoder != NULL) {
		color = color_of(&source->object);
		color.resolve = &target->object;
		descriptor = pass_of(&color, 1);
		descriptor.depth.view = &depth->object;
		descriptor.depth.depth_read_only = 1;
		descriptor.depth.stencil_load = WEBGPU_LOAD_CLEAR;
		descriptor.depth.stencil_store = WEBGPU_STORE_STORE;
		descriptor.occlusion = queries;
		pass = begin_pass(encoder, &descriptor);
		if (pass != NULL) {
			webgpu_render_pass_set_stencil_reference(pass, 1);
			webgpu_render_pass_begin_occlusion(pass, 2);
			webgpu_render_pass_end_occlusion(pass);
			webgpu_render_pass_end(pass);
		}

		commands = finish(encoder);
		if (commands != NULL) {
			list[0] = commands;
			webgpu_queue_submit(device, list, 1);
		}
	}

	release_object(commands != NULL ? &commands->object : NULL);
	release_object(pass != NULL ? &pass->recorder.object : NULL);
	release_object(encoder != NULL ? &encoder->recorder.object : NULL);
	release_object(queries != NULL ? &queries->object : NULL);
	release_object(depth != NULL ? &depth->object : NULL);
	release_object(target != NULL ? &target->object : NULL);
	release_object(source != NULL ? &source->object : NULL);
	release_object(device != NULL ? &device->object : NULL);
	test_close(&on);
}

/* Runs the chunks of the stream on the session of the checks. */
static void
stream_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct test_fixture *run;
	struct webgpu_chunk *next;

	run = context;
	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&run->session, chunks);
	}

	if (failed != 0)
		webgpu_session_lose(&run->session, "the client failed");
}
