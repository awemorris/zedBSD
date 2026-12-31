/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the errors, the objects, the setters and the queries of
 * WebGL's layer (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and
 * OpenGL ES over the host's Vulkan (lavapipe).  A Vulkan instance of its own
 * stands for the page's renderer, to make the maker of shared images.  Built
 * and run by webgl-state-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the reports of refused calls come to. */
struct reports {
	unsigned count;
	GLenum last;
	const char *function;
};

/* One query of a new context and what it must give: its kind, count and first values. */
struct initial {
	GLenum name;
	enum webgl_value_kind kind;
	unsigned count;
	double values[4];
};

/* The checks that failed. */
static unsigned failures;

/* The vertex and fragment shaders of a triangle over everything in one colour. */
static const char *const fill_vertex =
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const fill_fragment =
	"precision mediump float;\n"
	"void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }\n";

static void check(int passed, const char *name);
static int context_new(struct gpu_share *share, unsigned version, const struct webgl_attributes *wanted, struct webgl_session **session, struct webgl_context **context);
static void context_end(struct webgl_session *session, struct webgl_context *context);
static void attributes_all(struct webgl_attributes *attributes);
static void report_note(void *owner, const char *function, GLenum error, const char *message);
static int value_is(const struct webgl_value *value, enum webgl_value_kind kind, unsigned count, const double *wanted);
static double value_number(const struct webgl_value *value, unsigned index);
static int parameter_is(struct webgl_context *context, GLenum name, double first);
static int parameter_four(struct webgl_context *context, GLenum name, double a, double b, double c, double d);
static int error_is(struct webgl_context *context, GLenum wanted);
static int pixel_is(GLint x, GLint y, int red, int green, int blue, int alpha);
static struct webgl_object *object_new(struct webgl_context *context, GLuint *name);
static void test_errors(struct gpu_share *share);
static void test_gathered(struct gpu_share *share);
static void test_objects(struct gpu_share *share);
static void test_dead_names(struct gpu_share *share);
static void test_capabilities(struct gpu_share *share);
static void test_setters(struct gpu_share *share);
static void test_blending(struct gpu_share *share);
static void test_stencil(struct gpu_share *share);
static void test_pixel_setters(struct gpu_share *share);
static void test_clears(struct gpu_share *share);
static void test_presented_state(struct gpu_share *share);
static void test_initial(struct gpu_share *share);
static void test_extension_names(struct gpu_share *share);
static int parameter_text_is(struct webgl_context *context, GLenum name, const char *wanted);
static int parameter_refused(struct webgl_context *context, GLenum name);
static void test_lost(struct gpu_share *share);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	VkInstance instance;
	VkPhysicalDevice physical;
	struct gpu_share *share;
	uint32_t count;
	VkResult result;
	int error;

	/* The program's threads, with which the process's table of GPU sessions is locked. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("browser_threads_set: %s\n", strerror(error));
		return 1;
	}

	/* The page's instance and the maker on its first device. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, &instance);
	if (result != VK_SUCCESS) {
		printf("no usable Vulkan instance\n");
		return 1;
	}
	count = 1U;
	result = vkEnumeratePhysicalDevices(instance, &count, &physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	error = gpu_share_open(instance, physical, &share);
	if (error != 0) {
		printf("gpu_share_open: %s\n", strerror(error));
		return 1;
	}

	/* The cases. */
	test_errors(share);
	test_gathered(share);
	test_objects(share);
	test_dead_names(share);
	test_capabilities(share);
	test_setters(share);
	test_blending(share);
	test_stencil(share);
	test_pixel_setters(share);
	test_clears(share);
	test_presented_state(share);
	test_initial(share);
	test_extension_names(share);
	test_lost(share);

	/* The end. */
	gpu_share_close(share);
	vkDestroyInstance(instance, NULL);
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/* Counts a check that failed and names it. */
static void
check(
	int passed,
	const char *name)
{
	/* One line a check. */
	if (passed) {
		printf("ok: %s\n", name);
		return;
	}
	failures++;
	printf("FAIL: %s\n", name);
}

/* A session and a context of the version, begun.  0 or an errno value. */
static int
context_new(
	struct gpu_share *share,
	unsigned version,
	const struct webgl_attributes *wanted,
	struct webgl_session **session,
	struct webgl_context **context)
{
	int error;

	error = webgl_session_open(share, share, "https://a.example", session);
	if (error != 0)
		return error;
	error = webgl_context_create(*session, version, wanted, 16U, 16U, context);
	if (error == 0)
		error = webgl_context_begin(*context);
	if (error != 0) {
		webgl_session_close(*session);
		return error;
	}

	/* Succeeded: it is current. */
	return 0;
}

/* Ends a context and its session. */
static void
context_end(
	struct webgl_session *session,
	struct webgl_context *context)
{
	webgl_context_destroy(context);
	webgl_session_close(session);
}

/* Attributes that ask for everything but antialiasing. */
static void
attributes_all(
	struct webgl_attributes *attributes)
{
	memset(attributes, 0, sizeof(*attributes));
	attributes->alpha = 1;
	attributes->depth = 1;
	attributes->stencil = 1;
	attributes->premultiplied_alpha = 1;
}

/* Notes a report. */
static void
report_note(
	void *owner,
	const char *function,
	GLenum error,
	const char *message)
{
	struct reports *reports;

	(void)message;
	reports = owner;
	reports->count++;
	reports->last = error;
	reports->function = function;
}

/* The number at an index of a value, whatever its kind. */
static double
value_number(
	const struct webgl_value *value,
	unsigned index)
{
	switch (value->kind) {
	case WEBGL_VALUE_UINT:
	case WEBGL_VALUE_UINTS:
		return (double)value->as.unsigneds[index];
	case WEBGL_VALUE_FLOAT:
	case WEBGL_VALUE_FLOATS:
		return (double)value->as.floats[index];
	default:
		break;
	}

	/* Booleans and integers. */
	return (double)value->as.integers[index];
}

/* Whether a value has the kind, the count and the numbers. */
static int
value_is(
	const struct webgl_value *value,
	enum webgl_value_kind kind,
	unsigned count,
	const double *wanted)
{
	unsigned index;
	double far;

	if (value->kind != kind || value->count != count)
		return 0;
	for (index = 0U; index < count && index < 4U; index++) {
		far = value_number(value, index) - wanted[index];
		if (far < -0.01 || far > 0.01)
			return 0;
	}

	/* Succeeded: it is that. */
	return 1;
}

/* Whether a parameter's first value is a number. */
static int
parameter_is(
	struct webgl_context *context,
	GLenum name,
	double first)
{
	struct webgl_value value;
	double far;

	webgl_get_parameter(context, name, &value);
	if (value.kind == WEBGL_VALUE_NULL)
		return 0;
	far = value_number(&value, 0U) - first;
	if (far < -0.01 || far > 0.01)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Whether a parameter's four values are those. */
static int
parameter_four(
	struct webgl_context *context,
	GLenum name,
	double a,
	double b,
	double c,
	double d)
{
	struct webgl_value value;
	double wanted[4];
	double far;
	unsigned index;

	wanted[0] = a;
	wanted[1] = b;
	wanted[2] = c;
	wanted[3] = d;
	webgl_get_parameter(context, name, &value);
	if (value.count != 4U)
		return 0;
	for (index = 0U; index < 4U; index++) {
		far = value_number(&value, index) - wanted[index];
		if (far < -0.01 || far > 0.01)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/* Whether the next error is the one, and there is no other after it. */
static int
error_is(
	struct webgl_context *context,
	GLenum wanted)
{
	GLenum first;
	GLenum second;

	first = webgl_get_error(context);
	second = webgl_get_error(context);
	if (first != wanted || second != GL_NO_ERROR)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Whether a pixel of the bound framebuffer is the colour, within one step. */
static int
pixel_is(
	GLint x,
	GLint y,
	int red,
	int green,
	int blue,
	int alpha)
{
	unsigned char pixel[4];
	int wanted[4];
	unsigned channel;
	int far;

	memset(pixel, 0x7f, 4U);
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (channel = 0U; channel < 4U; channel++) {
		far = (int)pixel[channel] - wanted[channel];
		if (far < -1 || far > 1) {
			printf("pixel %d,%d is %u %u %u %u\n", x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
			return 0;
		}
	}

	/* Succeeded. */
	return 1;
}

/* A buffer object of the context, made as the calls that make one will. */
static struct webgl_object *
object_new(
	struct webgl_context *context,
	GLuint *name)
{
	struct webgl_object *object;

	(void)webgl_context_begin(context);
	*name = 0U;
	glGenBuffers(1, name);
	object = webgl_object_make(context, WEBGL_BUFFER, sizeof(struct webgl_buffer), *name);
	return object;
}

/* One error of a kind, the smallest first, and reports to a limit. */
static void
test_errors(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct reports reports;
	unsigned index;
	GLenum first;
	GLenum second;
	GLenum third;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the errors");
		return;
	}
	memset(&reports, 0, sizeof(reports));
	webgl_context_report(context, report_note, &reports);

	/* Two kinds from three calls are two errors, the smaller number first. */
	webgl_scissor(context, 0, 0, -1, 1);
	webgl_enable(context, 0x0DE1U);
	webgl_enable(context, 0x0DE1U);
	first = webgl_get_error(context);
	second = webgl_get_error(context);
	third = webgl_get_error(context);
	check(first == GL_INVALID_ENUM, "the first error is the invalid enum");
	check(second == GL_INVALID_VALUE, "the second is the invalid value");
	check(third == GL_NO_ERROR, "each kind is remembered once");
	check(reports.count == 3U, "each refused call is reported");

	/* Forty refusals make thirty-two reports. */
	memset(&reports, 0, sizeof(reports));
	context->reports = 0U;
	for (index = 0U; index < 40U; index++)
		webgl_line_width(context, 0.0f);
	check(reports.count == 32U, "a context reports thirty-two times at most");
	check(reports.last == GL_INVALID_VALUE, "the report names the error");
	check(strcmp(reports.function, "lineWidth") == 0, "the report names the function");
	(void)webgl_get_error(context);
	context_end(session, context);
}

/* What OpenGL ES recorded for the page's calls is not lost to the layer's own. */
static void
test_gathered(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the gathering");
		return;
	}

	/* An error of OpenGL ES itself is given by getError. */
	glBindTexture(0x1234U, 0U);
	check(error_is(context, GL_INVALID_ENUM), "an error of OpenGL ES is given");

	/* One waiting before a resize survives it. */
	glBindTexture(0x1234U, 0U);
	error = webgl_context_resize(context, 32U, 32U);
	check(error == 0 && error_is(context, GL_INVALID_ENUM), "an error waiting before a resize is kept");

	/* One waiting before a present survives it. */
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	glBindTexture(0x1234U, 0U);
	error = webgl_context_present(context, &image);
	check(error == 0 && error_is(context, GL_INVALID_ENUM), "an error waiting before a present is kept");
	if (error == 0)
		paint_shared_image_drop(image);
	context_end(session, context);
}

/* What may use an object, and objects that outlive their context or go before it. */
static void
test_objects(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_attributes wanted;
	struct webgl_object *object;
	struct webgl_object *early;
	struct webgl_object *late;
	GLuint name;
	int usable;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the objects");
		return;
	}
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &other);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}

	/* Its own, of its kind, is usable; another context's, of another kind or deleted is not. */
	object = object_new(context, &name);
	check(object != NULL, "an object is made");
	usable = webgl_object_check(context, object, WEBGL_BUFFER, "test");
	check(usable == 1 && error_is(context, GL_NO_ERROR), "its own object is usable");
	usable = webgl_object_check(other, object, WEBGL_BUFFER, "test");
	check(usable == 0 && error_is(other, GL_INVALID_OPERATION), "another context's object is refused");
	usable = webgl_object_check(context, object, WEBGL_TEXTURE, "test");
	check(usable == 0 && error_is(context, GL_INVALID_OPERATION), "an object of another kind is refused");
	usable = webgl_object_check(context, NULL, WEBGL_BUFFER, "test");
	check(usable == 0 && error_is(context, GL_INVALID_OPERATION), "no object is refused");
	object->deleted = 1;
	usable = webgl_object_check(context, object, WEBGL_BUFFER, "test");
	check(usable == 0 && error_is(context, GL_INVALID_OPERATION), "a deleted object is refused");

	/* An extra hold keeps it past the first drop. */
	webgl_object_retain(object);
	webgl_object_drop(object);
	check(object->holds == 1U, "a held object stays");
	webgl_object_drop(object);

	/* Dropped before the context ends, and after. */
	early = object_new(context, &name);
	late = object_new(context, &name);
	webgl_object_drop(early);
	webgl_context_destroy(context);
	check(late->context == NULL, "an object of a context that ended has no context");
	usable = webgl_object_check(other, late, WEBGL_BUFFER, "test");
	check(usable == 0 && error_is(other, GL_INVALID_OPERATION), "it is refused elsewhere");
	webgl_object_drop(late);
	webgl_context_destroy(other);
	webgl_session_close(session);
}

/* A name dropped while another context is current is deleted at its own context's next use. */
static void
test_dead_names(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_attributes wanted;
	struct webgl_object *object;
	GLuint name;
	GLboolean there;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the dead names");
		return;
	}
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &other);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}
	object = object_new(context, &name);
	glBindBuffer(GL_ARRAY_BUFFER, name);
	glBindBuffer(GL_ARRAY_BUFFER, 0U);

	/* The other context is current while the object goes. */
	(void)webgl_context_begin(other);
	webgl_object_drop(object);
	(void)webgl_session_current(context);
	there = glIsBuffer(name);
	check(there == GL_TRUE, "a dropped name stays until the context is used");
	(void)webgl_context_begin(context);
	there = glIsBuffer(name);
	check(there == GL_FALSE, "it goes at the next use");
	webgl_context_destroy(other);
	context_end(session, context);
}

/* enable, disable and isEnabled. */
static void
test_capabilities(
	struct gpu_share *share)
{
	static const GLenum capabilities[] = {
		GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_DITHER, GL_POLYGON_OFFSET_FILL,
		GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE, GL_SCISSOR_TEST, GL_STENCIL_TEST
	};
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	unsigned version;
	unsigned index;
	int on;
	int off;
	int all;
	int error;
	char name[80];

	attributes_all(&wanted);
	for (version = 1U; version <= 2U; version++) {
		error = context_new(share, version, &wanted, &session, &context);
		if (error != 0) {
			check(0, "a context for the capabilities");
			return;
		}
		all = 1;
		for (index = 0U; index < 9U; index++) {
			webgl_enable(context, capabilities[index]);
			on = webgl_is_enabled(context, capabilities[index]);
			if (glIsEnabled(capabilities[index]) != GL_TRUE)
				on = 0;
			webgl_disable(context, capabilities[index]);
			off = webgl_is_enabled(context, capabilities[index]);
			if (glIsEnabled(capabilities[index]) != GL_FALSE)
				off = 1;
			if (on != 1 || off != 0)
				all = 0;
		}
		snprintf(name, sizeof(name), "WebGL %u turns the nine capabilities on and off", version);
		check(all && error_is(context, GL_NO_ERROR), name);

		/* Rasterizer discard is WebGL 2's. */
		webgl_enable(context, GL_RASTERIZER_DISCARD);
		if (version == 1U) {
			check(error_is(context, GL_INVALID_ENUM), "WebGL 1 has no rasterizer discard");
		} else {
			on = webgl_is_enabled(context, GL_RASTERIZER_DISCARD);
			check(on == 1 && error_is(context, GL_NO_ERROR), "WebGL 2 has rasterizer discard");
			webgl_disable(context, GL_RASTERIZER_DISCARD);
		}

		/* Another name. */
		webgl_disable(context, 0x0DE1U);
		check(error_is(context, GL_INVALID_ENUM), "disable of another name is an invalid enum");
		on = webgl_is_enabled(context, 0x0DE1U);
		check(on == 0 && error_is(context, GL_INVALID_ENUM), "isEnabled of another name is an invalid enum");
		context_end(session, context);
	}
}

/* The clear values, the masks, culling, depth, rectangles, lines, offsets and coverage. */
static void
test_setters(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_value value;
	GLint limit[2];
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the setters");
		return;
	}

	/* The blend colour and depth are held to 0..1, the clear colour is kept as it is. */
	webgl_blend_color(context, 2.0f, -1.0f, 0.5f, 3.0f);
	check(parameter_four(context, GL_BLEND_COLOR, 1.0, 0.0, 0.5, 1.0), "blendColor is held to 0..1");
	webgl_blend_color(context, NAN, 0.25f, NAN, 1.0f);
	check(parameter_four(context, GL_BLEND_COLOR, 0.0, 0.25, 0.0, 1.0), "blendColor takes what is no number as 0");
	webgl_extension_enable(context, WEBGL_EXT_COLOR_HALF_FLOAT);
	webgl_blend_color(context, 2.0f, -1.0f, 0.5f, 3.0f);
	check(parameter_four(context, GL_BLEND_COLOR, 2.0, -1.0, 0.5, 3.0), "blendColor is kept as given with a float target extension");
	webgl_clear_color(context, 0.25f, 0.5f, 0.75f, 1.0f);
	check(parameter_four(context, GL_COLOR_CLEAR_VALUE, 0.25, 0.5, 0.75, 1.0), "clearColor");
	webgl_clear_depth(context, 2.0f);
	check(parameter_is(context, GL_DEPTH_CLEAR_VALUE, 1.0), "clearDepth above 1 is 1");
	webgl_clear_depth(context, -1.0f);
	check(parameter_is(context, GL_DEPTH_CLEAR_VALUE, 0.0), "clearDepth below 0 is 0");
	webgl_clear_stencil(context, 9);
	check(parameter_is(context, GL_STENCIL_CLEAR_VALUE, 9.0), "clearStencil");
	webgl_color_mask(context, 1, 0, 7, 0);
	check(parameter_four(context, GL_COLOR_WRITEMASK, 1.0, 0.0, 1.0, 0.0), "colorMask");
	webgl_depth_mask(context, 0);
	check(parameter_is(context, GL_DEPTH_WRITEMASK, 0.0), "depthMask");

	/* Faces and windings. */
	webgl_cull_face(context, GL_FRONT_AND_BACK);
	check(parameter_is(context, GL_CULL_FACE_MODE, GL_FRONT_AND_BACK) && error_is(context, GL_NO_ERROR), "cullFace");
	webgl_cull_face(context, GL_CW);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_CULL_FACE_MODE, GL_FRONT_AND_BACK), "cullFace of no face changes nothing");
	webgl_front_face(context, GL_CW);
	check(parameter_is(context, GL_FRONT_FACE, GL_CW) && error_is(context, GL_NO_ERROR), "frontFace");
	webgl_front_face(context, GL_FRONT);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_FRONT_FACE, GL_CW), "frontFace of no winding changes nothing");

	/* Depth. */
	webgl_depth_func(context, GL_ALWAYS);
	check(parameter_is(context, GL_DEPTH_FUNC, GL_ALWAYS) && error_is(context, GL_NO_ERROR), "depthFunc");
	webgl_depth_func(context, 0x0208U);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_DEPTH_FUNC, GL_ALWAYS), "depthFunc of no comparison changes nothing");
	webgl_depth_range(context, -1.0f, 2.0f);
	webgl_get_parameter(context, GL_DEPTH_RANGE, &value);
	check(value.count == 2U && value.as.floats[0] == 0.0f && value.as.floats[1] == 1.0f, "depthRange is held to 0..1");
	webgl_depth_range(context, 0.25f, 0.75f);
	webgl_depth_range(context, 0.8f, 0.2f);
	webgl_get_parameter(context, GL_DEPTH_RANGE, &value);
	check(value.as.floats[0] == 0.25f && value.as.floats[1] == 0.75f && error_is(context, GL_INVALID_OPERATION), "depthRange backwards is refused");

	/* Lines, offsets and coverage. */
	webgl_line_width(context, 2.0f);
	check(parameter_is(context, GL_LINE_WIDTH, 2.0) && error_is(context, GL_NO_ERROR), "lineWidth");
	webgl_line_width(context, 0.0f);
	check(error_is(context, GL_INVALID_VALUE), "lineWidth 0 is an invalid value");
	webgl_line_width(context, -1.0f);
	check(error_is(context, GL_INVALID_VALUE), "a negative lineWidth is an invalid value");
	webgl_line_width(context, NAN);
	check(error_is(context, GL_INVALID_VALUE) && parameter_is(context, GL_LINE_WIDTH, 2.0), "lineWidth NaN is refused");
	webgl_polygon_offset(context, 1.5f, 2.5f);
	check(parameter_is(context, GL_POLYGON_OFFSET_FACTOR, 1.5) && parameter_is(context, GL_POLYGON_OFFSET_UNITS, 2.5), "polygonOffset");
	webgl_sample_coverage(context, 2.0f, 7);
	check(parameter_is(context, GL_SAMPLE_COVERAGE_VALUE, 1.0) && parameter_is(context, GL_SAMPLE_COVERAGE_INVERT, 1.0), "sampleCoverage is held");

	/* The rectangles. */
	webgl_scissor(context, 1, 2, 3, 4);
	webgl_viewport(context, 5, 6, 7, 8);
	webgl_scissor(context, 0, 0, -1, 1);
	webgl_viewport(context, 0, 0, 1, -1);
	check(error_is(context, GL_INVALID_VALUE), "a negative size is an invalid value");
	check(parameter_four(context, GL_SCISSOR_BOX, 1.0, 2.0, 3.0, 4.0), "scissor");
	check(parameter_four(context, GL_VIEWPORT, 5.0, 6.0, 7.0, 8.0), "viewport");
	glGetIntegerv(GL_MAX_VIEWPORT_DIMS, limit);
	webgl_viewport(context, 0, 0, 100000000, 100000000);
	check(parameter_four(context, GL_VIEWPORT, 0.0, 0.0, limit[0], limit[1]), "viewport is held to the largest");
	context_end(session, context);
}

/* Equations, factors and the hints. */
static void
test_blending(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *two;
	struct webgl_attributes wanted;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for blending");
		return;
	}
	error = webgl_context_create(session, 2U, &wanted, 16U, 16U, &two);
	if (error != 0) {
		check(0, "a WebGL 2 context");
		context_end(session, context);
		return;
	}

	/* Equations. */
	webgl_blend_equation(context, GL_FUNC_SUBTRACT);
	webgl_blend_equation_separate(context, GL_FUNC_ADD, GL_FUNC_REVERSE_SUBTRACT);
	check(parameter_is(context, GL_BLEND_EQUATION_ALPHA, GL_FUNC_REVERSE_SUBTRACT) && error_is(context, GL_NO_ERROR), "blendEquationSeparate");
	webgl_blend_equation(context, GL_MIN);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_BLEND_EQUATION_RGB, GL_FUNC_ADD), "WebGL 1 has no minimum equation");
	webgl_blend_equation_separate(context, GL_FUNC_ADD, 0x1234U);
	check(error_is(context, GL_INVALID_ENUM), "an equation there is not");
	webgl_blend_equation(two, GL_MIN);
	check(parameter_is(two, GL_BLEND_EQUATION_RGB, GL_MIN) && error_is(two, GL_NO_ERROR), "WebGL 2 has the minimum");

	/* Factors. */
	webgl_blend_func(context, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	check(parameter_is(context, GL_BLEND_SRC_RGB, GL_SRC_ALPHA) && parameter_is(context, GL_BLEND_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA) && error_is(context, GL_NO_ERROR), "blendFunc");
	webgl_blend_func_separate(context, GL_SRC_ALPHA_SATURATE, GL_ZERO, GL_ONE, GL_ONE);
	check(parameter_is(context, GL_BLEND_SRC_RGB, GL_SRC_ALPHA_SATURATE) && error_is(context, GL_NO_ERROR), "saturate is a source");
	webgl_blend_func(context, GL_ONE, GL_SRC_ALPHA_SATURATE);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_BLEND_DST_RGB, GL_ZERO), "saturate is no destination in WebGL 1");
	webgl_blend_func(two, GL_ONE, GL_SRC_ALPHA_SATURATE);
	check(parameter_is(two, GL_BLEND_DST_RGB, GL_SRC_ALPHA_SATURATE) && error_is(two, GL_NO_ERROR), "it is one in WebGL 2");
	webgl_blend_func(context, 0x1234U, GL_ONE);
	check(error_is(context, GL_INVALID_ENUM), "a factor there is not");
	webgl_blend_func(context, GL_CONSTANT_COLOR, GL_CONSTANT_ALPHA);
	check(error_is(context, GL_INVALID_OPERATION) && parameter_is(context, GL_BLEND_SRC_RGB, GL_SRC_ALPHA_SATURATE), "constant colour with constant alpha is refused");
	webgl_blend_func(context, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_COLOR);
	check(error_is(context, GL_INVALID_OPERATION), "the other way round too");
	webgl_blend_func_separate(context, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR, GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
	check(error_is(context, GL_NO_ERROR), "the alpha pair may differ from the colour pair");

	/* Hints. */
	webgl_hint(context, GL_GENERATE_MIPMAP_HINT, GL_NICEST);
	check(parameter_is(context, GL_GENERATE_MIPMAP_HINT, GL_NICEST) && error_is(context, GL_NO_ERROR), "hint");
	webgl_hint(context, GL_GENERATE_MIPMAP_HINT, 0x1234U);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_GENERATE_MIPMAP_HINT, GL_NICEST), "a mode there is not");
	webgl_hint(context, GL_FRAGMENT_SHADER_DERIVATIVE_HINT, GL_FASTEST);
	check(error_is(context, GL_INVALID_ENUM), "WebGL 1 has no derivative hint");
	webgl_hint(two, GL_FRAGMENT_SHADER_DERIVATIVE_HINT, GL_FASTEST);
	check(parameter_is(two, GL_FRAGMENT_SHADER_DERIVATIVE_HINT, GL_FASTEST) && error_is(two, GL_NO_ERROR), "WebGL 2 has it, with no error of OpenGL ES");
	webgl_context_destroy(two);
	context_end(session, context);
}

/* The stencil setters and what OpenGL ES is given. */
static void
test_stencil(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	GLint front;
	GLint back;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for stencils");
		return;
	}
	webgl_stencil_func(context, GL_LEQUAL, 3, 0x0fU);
	webgl_stencil_func_separate(context, GL_BACK, GL_GREATER, 5, 0xf0U);
	check(parameter_is(context, GL_STENCIL_FUNC, GL_LEQUAL) && parameter_is(context, GL_STENCIL_BACK_FUNC, GL_GREATER) && error_is(context, GL_NO_ERROR), "stencilFunc and separate");
	check(parameter_is(context, GL_STENCIL_REF, 3.0) && parameter_is(context, GL_STENCIL_BACK_VALUE_MASK, 0xf0), "the reference and mask");
	glGetIntegerv(GL_STENCIL_FUNC, &front);
	glGetIntegerv(GL_STENCIL_BACK_FUNC, &back);
	check(front == GL_LEQUAL && back == GL_GREATER, "OpenGL ES has them");
	webgl_stencil_func(context, 0x1234U, 1, 1U);
	webgl_stencil_func_separate(context, GL_CW, GL_LESS, 1, 1U);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_STENCIL_FUNC, GL_LEQUAL), "no comparison or face changes nothing");

	webgl_stencil_mask(context, 0x5aU);
	webgl_stencil_mask_separate(context, GL_BACK, 0xa5U);
	check(parameter_is(context, GL_STENCIL_WRITEMASK, 0x5a) && parameter_is(context, GL_STENCIL_BACK_WRITEMASK, 0xa5), "stencilMask and separate");
	webgl_stencil_mask_separate(context, GL_CCW, 1U);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_STENCIL_WRITEMASK, 0x5a), "a mask of no face changes nothing");

	webgl_stencil_op(context, GL_INCR, GL_DECR, GL_INVERT);
	webgl_stencil_op_separate(context, GL_BACK, GL_INCR_WRAP, GL_DECR_WRAP, GL_REPLACE);
	check(parameter_is(context, GL_STENCIL_FAIL, GL_INCR) && parameter_is(context, GL_STENCIL_BACK_PASS_DEPTH_FAIL, GL_DECR_WRAP) && error_is(context, GL_NO_ERROR), "stencilOp and separate");
	webgl_stencil_op(context, GL_KEEP, GL_KEEP, GL_ONE);
	webgl_stencil_op_separate(context, GL_CW, GL_KEEP, GL_KEEP, GL_KEEP);
	check(error_is(context, GL_INVALID_ENUM) && parameter_is(context, GL_STENCIL_FAIL, GL_INCR), "no operation or face changes nothing");
	context_end(session, context);
}

/* pixelStorei. */
static void
test_pixel_setters(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	GLint given;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for pixel storage");
		return;
	}
	webgl_pixel_storei(context, GL_PACK_ALIGNMENT, 8);
	webgl_pixel_storei(context, GL_UNPACK_ALIGNMENT, 1);
	check(parameter_is(context, GL_PACK_ALIGNMENT, 8.0) && parameter_is(context, GL_UNPACK_ALIGNMENT, 1.0) && error_is(context, GL_NO_ERROR), "alignments");
	glGetIntegerv(GL_PACK_ALIGNMENT, &given);
	check(given == 8, "OpenGL ES has the pack alignment");
	webgl_pixel_storei(context, GL_PACK_ALIGNMENT, 3);
	check(error_is(context, GL_INVALID_VALUE) && parameter_is(context, GL_PACK_ALIGNMENT, 8.0), "an alignment of 3 is refused");
	webgl_pixel_storei(context, GL_UNPACK_ROW_LENGTH, 4);
	check(error_is(context, GL_INVALID_ENUM), "WebGL 1 has no row length");

	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 5);
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1);
	check(parameter_is(context, WEBGL_UNPACK_FLIP_Y, 1.0) && parameter_is(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1.0), "flip and premultiply");
	webgl_pixel_storei(context, WEBGL_UNPACK_COLORSPACE_CONVERSION, GL_NONE);
	check(parameter_is(context, WEBGL_UNPACK_COLORSPACE_CONVERSION, 0.0) && error_is(context, GL_NO_ERROR), "no colorspace conversion");
	webgl_pixel_storei(context, WEBGL_UNPACK_COLORSPACE_CONVERSION, 1);
	check(error_is(context, GL_INVALID_VALUE) && parameter_is(context, WEBGL_UNPACK_COLORSPACE_CONVERSION, 0.0), "another conversion is refused");
	context_end(session, context);
}

/* clear and what it obeys, seen in the picture. */
static void
test_clears(
	struct gpu_share *share)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLuint buffer;
	GLuint program;
	GLuint vertex;
	GLuint fragment;
	GLboolean written[4];
	int enabled;
	int error;

	/* Without alpha a clear of alpha 0 reads 1, with the whole mask. */
	attributes_all(&wanted);
	wanted.alpha = 0;
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context without alpha");
		return;
	}
	webgl_color_mask(context, 1, 1, 1, 1);
	webgl_clear_color(context, 0.5f, 0.25f, 0.0f, 0.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	check(pixel_is(3, 3, 128, 64, 0, 255), "without alpha a clear of alpha 0 reads alpha 1");
	glGetBooleanv(GL_COLOR_WRITEMASK, written);
	check(written[0] == GL_TRUE && written[1] == GL_TRUE && written[2] == GL_TRUE && written[3] == GL_FALSE, "the alpha mask is closed again after the clear");
	error = webgl_context_present(context, &image);
	check(error == 0, "a clear makes a picture");
	if (error == 0)
		paint_shared_image_drop(image);
	webgl_clear(context, 0x1U);
	check(error_is(context, GL_INVALID_VALUE), "a bit of no buffer is an invalid value");
	webgl_clear(context, 0U);
	error = webgl_context_present(context, &image);
	check(error == EALREADY, "a clear of nothing makes no picture");
	context_end(session, context);

	/* Inside the scissor box alone. */
	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the scissor");
		return;
	}
	webgl_clear_color(context, 0.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_enable(context, GL_SCISSOR_TEST);
	webgl_scissor(context, 0, 0, 4, 4);
	webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	check(pixel_is(1, 1, 255, 0, 0, 255) && pixel_is(10, 10, 0, 0, 0, 255), "the scissor box bounds a clear");
	context_end(session, context);

	/* A depth-only context: the stencil test the page turns on does nothing. */
	attributes_all(&wanted);
	wanted.stencil = 0;
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context with depth alone");
		return;
	}
	webgl_enable(context, GL_STENCIL_TEST);
	webgl_stencil_func(context, GL_NEVER, 0, 1U);
	enabled = webgl_is_enabled(context, GL_STENCIL_TEST);
	check(enabled == 1 && glIsEnabled(GL_STENCIL_TEST) == GL_FALSE, "the page sees it on and OpenGL ES has it off");
	webgl_clear_color(context, 0.0f, 1.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	check(pixel_is(3, 3, 0, 255, 0, 255), "a clear is not changed by it");
	vertex = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(vertex, 1, &fill_vertex, NULL);
	glCompileShader(vertex);
	fragment = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(fragment, 1, &fill_fragment, NULL);
	glCompileShader(fragment);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glBindAttribLocation(program, 0U, "position");
	glLinkProgram(program);
	glUseProgram(program);
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STREAM_DRAW);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glBindBuffer(GL_ARRAY_BUFFER, 0U);
	glEnableVertexAttribArray(0U);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check(pixel_is(3, 3, 255, 0, 0, 255), "nor is a draw");
	glDisableVertexAttribArray(0U);
	glDeleteBuffers(1, &buffer);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	glDeleteProgram(program);
	context_end(session, context);
}

/* A presented picture leaves the page's state, and the layer's own drawing is not discarded. */
static void
test_presented_state(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLint numbers[4];
	GLfloat floats[4];
	GLint given;
	int error;
	int copied;

	attributes_all(&wanted);
	error = context_new(share, 2U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the present");
		return;
	}
	webgl_enable(context, GL_BLEND);
	webgl_blend_func_separate(context, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE);
	webgl_blend_equation_separate(context, GL_MAX, GL_FUNC_SUBTRACT);
	webgl_blend_color(context, 0.125f, 0.25f, 0.5f, 0.75f);
	webgl_scissor(context, 1, 2, 3, 4);
	webgl_viewport(context, 4, 5, 6, 7);
	webgl_depth_func(context, GL_GREATER);
	webgl_depth_range(context, 0.25f, 0.75f);
	webgl_stencil_func(context, GL_NOTEQUAL, 3, 0x0fU);
	webgl_stencil_op(context, GL_INCR, GL_REPLACE, GL_DECR);
	webgl_line_width(context, 2.0f);
	webgl_polygon_offset(context, 1.5f, 2.5f);
	webgl_pixel_storei(context, GL_PACK_ALIGNMENT, 2);

	/* A clear, then discard on: the copy draws even so, and the unpreserved buffer is cleared at the next use. */
	webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_disable(context, GL_SCISSOR_TEST);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_enable(context, GL_RASTERIZER_DISCARD);
	error = webgl_context_present(context, &image);
	check(error == 0, "a picture with the rasterizer discarded");
	if (error != 0) {
		context_end(session, context);
		return;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, context->images[0].framebuffer);
	copied = pixel_is(3, 3, 255, 0, 0, 255);
	glBindFramebuffer(GL_FRAMEBUFFER, context->drawbuffer.framebuffer);
	check(copied, "the copy was drawn");
	paint_shared_image_drop(image);
	error = webgl_context_begin(context);
	check(error == 0 && pixel_is(3, 3, 0, 0, 0, 0), "the buffer is cleared for the next frame");

	/* What the page set is still there, in what it asks and in OpenGL ES. */
	check(parameter_is(context, GL_BLEND, 1.0) && parameter_is(context, GL_RASTERIZER_DISCARD, 1.0), "the capabilities");
	check(glIsEnabled(GL_BLEND) == GL_TRUE && glIsEnabled(GL_RASTERIZER_DISCARD) == GL_TRUE, "OpenGL ES's capabilities");
	check(parameter_is(context, GL_BLEND_SRC_ALPHA, GL_DST_ALPHA) && parameter_is(context, GL_BLEND_EQUATION_RGB, GL_MAX), "the blend state");
	glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &given);
	check(given == GL_FUNC_SUBTRACT, "OpenGL ES's equation");
	glGetFloatv(GL_BLEND_COLOR, floats);
	check(floats[3] == 0.75f, "OpenGL ES's blend colour");
	glGetIntegerv(GL_SCISSOR_BOX, numbers);
	check(numbers[0] == 1 && numbers[3] == 4, "OpenGL ES's scissor box");
	glGetIntegerv(GL_VIEWPORT, numbers);
	check(numbers[0] == 4 && numbers[3] == 7, "OpenGL ES's viewport");
	glGetIntegerv(GL_STENCIL_PASS_DEPTH_PASS, &given);
	check(given == GL_DECR, "OpenGL ES's stencil operation");
	glGetIntegerv(GL_PACK_ALIGNMENT, &given);
	check(given == 2 && parameter_is(context, GL_PACK_ALIGNMENT, 2.0), "the pack alignment");
	check(parameter_is(context, GL_LINE_WIDTH, 2.0) && parameter_is(context, GL_DEPTH_FUNC, GL_GREATER), "the rest");
	check(error_is(context, GL_NO_ERROR), "no error is left");
	context_end(session, context);
}

/* Every parameter of a new context, and names there are not. */
static void
test_initial(
	struct gpu_share *share)
{
	static const struct initial table[] = {
		{ GL_BLEND, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_CULL_FACE, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_DEPTH_TEST, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_DITHER, WEBGL_VALUE_BOOL, 1U, { 1 } },
		{ GL_POLYGON_OFFSET_FILL, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_SAMPLE_ALPHA_TO_COVERAGE, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_SAMPLE_COVERAGE, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_SCISSOR_TEST, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_STENCIL_TEST, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_VIEWPORT, WEBGL_VALUE_INTS, 4U, { 0, 0, 16, 16 } },
		{ GL_SCISSOR_BOX, WEBGL_VALUE_INTS, 4U, { 0, 0, 16, 16 } },
		{ GL_COLOR_CLEAR_VALUE, WEBGL_VALUE_FLOATS, 4U, { 0, 0, 0, 0 } },
		{ GL_DEPTH_CLEAR_VALUE, WEBGL_VALUE_FLOAT, 1U, { 1 } },
		{ GL_STENCIL_CLEAR_VALUE, WEBGL_VALUE_INT, 1U, { 0 } },
		{ GL_COLOR_WRITEMASK, WEBGL_VALUE_BOOLS, 4U, { 1, 1, 1, 1 } },
		{ GL_DEPTH_WRITEMASK, WEBGL_VALUE_BOOL, 1U, { 1 } },
		{ GL_BLEND_SRC_RGB, WEBGL_VALUE_UINT, 1U, { GL_ONE } },
		{ GL_BLEND_SRC_ALPHA, WEBGL_VALUE_UINT, 1U, { GL_ONE } },
		{ GL_BLEND_DST_RGB, WEBGL_VALUE_UINT, 1U, { GL_ZERO } },
		{ GL_BLEND_DST_ALPHA, WEBGL_VALUE_UINT, 1U, { GL_ZERO } },
		{ GL_BLEND_EQUATION_RGB, WEBGL_VALUE_UINT, 1U, { GL_FUNC_ADD } },
		{ GL_BLEND_EQUATION_ALPHA, WEBGL_VALUE_UINT, 1U, { GL_FUNC_ADD } },
		{ GL_BLEND_COLOR, WEBGL_VALUE_FLOATS, 4U, { 0, 0, 0, 0 } },
		{ GL_DEPTH_FUNC, WEBGL_VALUE_UINT, 1U, { GL_LESS } },
		{ GL_DEPTH_RANGE, WEBGL_VALUE_FLOATS, 2U, { 0, 1 } },
		{ GL_STENCIL_FUNC, WEBGL_VALUE_UINT, 1U, { GL_ALWAYS } },
		{ GL_STENCIL_REF, WEBGL_VALUE_INT, 1U, { 0 } },
		{ GL_STENCIL_VALUE_MASK, WEBGL_VALUE_UINT, 1U, { 4294967295.0 } },
		{ GL_STENCIL_WRITEMASK, WEBGL_VALUE_UINT, 1U, { 4294967295.0 } },
		{ GL_STENCIL_FAIL, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_STENCIL_PASS_DEPTH_FAIL, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_STENCIL_PASS_DEPTH_PASS, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_STENCIL_BACK_FUNC, WEBGL_VALUE_UINT, 1U, { GL_ALWAYS } },
		{ GL_STENCIL_BACK_REF, WEBGL_VALUE_INT, 1U, { 0 } },
		{ GL_STENCIL_BACK_VALUE_MASK, WEBGL_VALUE_UINT, 1U, { 4294967295.0 } },
		{ GL_STENCIL_BACK_WRITEMASK, WEBGL_VALUE_UINT, 1U, { 4294967295.0 } },
		{ GL_STENCIL_BACK_FAIL, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_STENCIL_BACK_PASS_DEPTH_FAIL, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_STENCIL_BACK_PASS_DEPTH_PASS, WEBGL_VALUE_UINT, 1U, { GL_KEEP } },
		{ GL_CULL_FACE_MODE, WEBGL_VALUE_UINT, 1U, { GL_BACK } },
		{ GL_FRONT_FACE, WEBGL_VALUE_UINT, 1U, { GL_CCW } },
		{ GL_LINE_WIDTH, WEBGL_VALUE_FLOAT, 1U, { 1 } },
		{ GL_POLYGON_OFFSET_FACTOR, WEBGL_VALUE_FLOAT, 1U, { 0 } },
		{ GL_POLYGON_OFFSET_UNITS, WEBGL_VALUE_FLOAT, 1U, { 0 } },
		{ GL_SAMPLE_COVERAGE_VALUE, WEBGL_VALUE_FLOAT, 1U, { 1 } },
		{ GL_SAMPLE_COVERAGE_INVERT, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ GL_GENERATE_MIPMAP_HINT, WEBGL_VALUE_UINT, 1U, { GL_DONT_CARE } },
		{ GL_PACK_ALIGNMENT, WEBGL_VALUE_INT, 1U, { 4 } },
		{ GL_UNPACK_ALIGNMENT, WEBGL_VALUE_INT, 1U, { 4 } },
		{ WEBGL_UNPACK_FLIP_Y, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ WEBGL_UNPACK_PREMULTIPLY_ALPHA, WEBGL_VALUE_BOOL, 1U, { 0 } },
		{ WEBGL_UNPACK_COLORSPACE_CONVERSION, WEBGL_VALUE_UINT, 1U, { WEBGL_BROWSER_DEFAULT } },
		{ GL_ARRAY_BUFFER_BINDING, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_ELEMENT_ARRAY_BUFFER_BINDING, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_CURRENT_PROGRAM, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_FRAMEBUFFER_BINDING, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_RENDERBUFFER_BINDING, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_TEXTURE_BINDING_2D, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_TEXTURE_BINDING_CUBE_MAP, WEBGL_VALUE_NULL, 0U, { 0 } },
		{ GL_ACTIVE_TEXTURE, WEBGL_VALUE_UINT, 1U, { GL_TEXTURE0 } },
		{ GL_RED_BITS, WEBGL_VALUE_INT, 1U, { 8 } },
		{ GL_GREEN_BITS, WEBGL_VALUE_INT, 1U, { 8 } },
		{ GL_BLUE_BITS, WEBGL_VALUE_INT, 1U, { 8 } },
		{ GL_ALPHA_BITS, WEBGL_VALUE_INT, 1U, { 8 } },
		{ GL_DEPTH_BITS, WEBGL_VALUE_INT, 1U, { 24 } },
		{ GL_STENCIL_BITS, WEBGL_VALUE_INT, 1U, { 8 } },
		{ GL_SAMPLES, WEBGL_VALUE_INT, 1U, { 0 } },
		{ GL_SAMPLE_BUFFERS, WEBGL_VALUE_INT, 1U, { 0 } },
		{ GL_COMPRESSED_TEXTURE_FORMATS, WEBGL_VALUE_UINTS, 0U, { 0 } },
		{ GL_IMPLEMENTATION_COLOR_READ_FORMAT, WEBGL_VALUE_UINT, 1U, { GL_RGBA } },
		{ GL_IMPLEMENTATION_COLOR_READ_TYPE, WEBGL_VALUE_UINT, 1U, { GL_UNSIGNED_BYTE } }
	};
	static const GLenum unknown[] = {
		0U, 0x0DE1U, 0x1234U, 0x1403U, 0x8892U, GL_UNPACK_ROW_LENGTH, GL_PACK_ROW_LENGTH, GL_MAX_3D_TEXTURE_SIZE,
		GL_MAX_DRAW_BUFFERS, GL_VERTEX_ARRAY_BINDING, GL_RASTERIZER_DISCARD, GL_FRAGMENT_SHADER_DERIVATIVE_HINT,
		GL_NUM_EXTENSIONS, GL_EXTENSIONS, GL_MAJOR_VERSION, GL_MAX_SAMPLES, GL_UNPACK_SKIP_ROWS, GL_READ_BUFFER,
		GL_COPY_READ_BUFFER_BINDING, 0xffffffffU
	};
	static const GLenum least_names[] = {
		GL_MAX_TEXTURE_SIZE, GL_MAX_CUBE_MAP_TEXTURE_SIZE, GL_MAX_RENDERBUFFER_SIZE, GL_MAX_VERTEX_ATTRIBS,
		GL_MAX_VERTEX_UNIFORM_VECTORS, GL_MAX_FRAGMENT_UNIFORM_VECTORS, GL_MAX_VARYING_VECTORS,
		GL_MAX_TEXTURE_IMAGE_UNITS, GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS,
		GL_SUBPIXEL_BITS
	};
	static const int least_values[] = { 2048, 2048, 2048, 8, 128, 16, 8, 8, 8, 0, 4 };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_value value;
	unsigned version;
	unsigned index;
	unsigned bad;
	unsigned kept;
	int same;
	int refused;
	int error;
	char name[96];

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the first values");
		return;
	}

	/* Each first value. */
	bad = 0U;
	for (index = 0U; index < sizeof(table) / sizeof(table[0]); index++) {
		webgl_get_parameter(context, table[index].name, &value);
		same = value_is(&value, table[index].kind, table[index].count, table[index].values);
		if (!same) {
			printf("parameter 0x%04x: kind %d count %u first %g\n", table[index].name, (int)value.kind, value.count, value_number(&value, 0U));
			bad++;
		}
	}
	check(bad == 0U && error_is(context, GL_NO_ERROR), "the first values of WebGL 1");

	/* The limits, at least what the specification asks. */
	bad = 0U;
	for (index = 0U; index < 11U; index++) {
		webgl_get_parameter(context, least_names[index], &value);
		if (value.kind != WEBGL_VALUE_INT || value.as.integers[0] < least_values[index]) {
			printf("limit 0x%04x: %d\n", least_names[index], value.as.integers[0]);
			bad++;
		}
	}
	check(bad == 0U, "the limits");
	webgl_get_parameter(context, GL_MAX_TEXTURE_IMAGE_UNITS, &value);
	check(value.as.integers[0] <= 16, "the texture units are sixteen at most");
	webgl_get_parameter(context, GL_MAX_VERTEX_ATTRIBS, &value);
	check(value.as.integers[0] <= 16, "the attributes are sixteen at most");
	webgl_get_parameter(context, GL_MAX_VIEWPORT_DIMS, &value);
	check(value.kind == WEBGL_VALUE_INTS && value.count == 2U && value.as.integers[0] >= 16, "the largest viewport");
	webgl_get_parameter(context, GL_ALIASED_LINE_WIDTH_RANGE, &value);
	check(value.kind == WEBGL_VALUE_FLOATS && value.count == 2U && value.as.floats[0] <= 1.0f && value.as.floats[1] >= 1.0f, "the line widths");
	webgl_get_parameter(context, GL_ALIASED_POINT_SIZE_RANGE, &value);
	check(value.kind == WEBGL_VALUE_FLOATS && value.count == 2U && value.as.floats[0] <= 1.0f && value.as.floats[1] >= 1.0f, "the point sizes");

	/* The strings. */
	webgl_get_parameter(context, GL_VERSION, &value);
	check(value.kind == WEBGL_VALUE_STRING && strcmp(value.as.string, "WebGL 1.0") == 0, "the version");
	webgl_get_parameter(context, GL_SHADING_LANGUAGE_VERSION, &value);
	check(value.kind == WEBGL_VALUE_STRING && strcmp(value.as.string, "WebGL GLSL ES 1.0") == 0, "the language version");
	webgl_get_parameter(context, GL_VENDOR, &value);
	check(value.kind == WEBGL_VALUE_STRING && strcmp(value.as.string, "WebKit") == 0, "the vendor");
	webgl_get_parameter(context, GL_RENDERER, &value);
	check(value.kind == WEBGL_VALUE_STRING && strcmp(value.as.string, "WebKit WebGL") == 0, "the renderer");
	check(error_is(context, GL_NO_ERROR), "no error from the queries");

	/* Names there are not. */
	refused = 1;
	for (index = 0U; index < sizeof(unknown) / sizeof(unknown[0]); index++) {
		webgl_get_parameter(context, unknown[index], &value);
		kept = (unsigned)error_is(context, GL_INVALID_ENUM);
		if (value.kind != WEBGL_VALUE_NULL || !kept) {
			printf("unknown 0x%04x was taken\n", unknown[index]);
			refused = 0;
		}
	}
	check(refused, "twenty unknown names are invalid enums");
	context_end(session, context);

	/* Each attribute's bits, and WebGL 2's strings. */
	for (version = 1U; version <= 2U; version++) {
		memset(&wanted, 0, sizeof(wanted));
		wanted.antialias = 1;
		error = context_new(share, version, &wanted, &session, &context);
		if (error != 0) {
			check(0, "a context for the bits");
			return;
		}
		snprintf(name, sizeof(name), "WebGL %u without alpha, depth and stencil has no bits of them", version);
		check(parameter_is(context, GL_ALPHA_BITS, 0.0) && parameter_is(context, GL_DEPTH_BITS, 0.0) && parameter_is(context, GL_STENCIL_BITS, 0.0), name);
		if (context->attributes.antialias)
			check(parameter_is(context, GL_SAMPLES, 4.0) && parameter_is(context, GL_SAMPLE_BUFFERS, 1.0), "antialiasing has four samples");
		if (version == 2U) {
			webgl_get_parameter(context, GL_VERSION, &value);
			check(strcmp(value.as.string, "WebGL 2.0") == 0, "WebGL 2's version");
			webgl_get_parameter(context, GL_SHADING_LANGUAGE_VERSION, &value);
			check(strcmp(value.as.string, "WebGL GLSL ES 3.00") == 0, "WebGL 2's language version");
			check(parameter_is(context, GL_RASTERIZER_DISCARD, 0.0) && parameter_is(context, GL_FRAGMENT_SHADER_DERIVATIVE_HINT, GL_DONT_CARE) && error_is(context, GL_NO_ERROR), "WebGL 2's two more");
		}
		context_end(session, context);
	}
}

/* The names getParameter takes once an extension is on: the anisotropy's limit and the renderer's two strings. */
static void
test_extension_names(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	int offered;
	int refused;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context for the extensions' names");
		return;
	}

	/* Before the extensions the three names are no parameters. */
	refused = parameter_refused(context, GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT);
	refused &= parameter_refused(context, WEBGL_UNMASKED_VENDOR);
	refused &= parameter_refused(context, WEBGL_UNMASKED_RENDERER);
	check(refused, "the extensions' names are refused before them");

	/* After: lavapipe's most anisotropy, and the same strings as VENDOR and RENDERER. */
	webgl_extension_enable(context, WEBGL_EXT_ANISOTROPIC);
	webgl_extension_enable(context, WEBGL_EXT_RENDERER_INFO);
	check(parameter_is(context, GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, 16.0), "the most anisotropy is the device's");
	check(parameter_text_is(context, WEBGL_UNMASKED_VENDOR, "WebKit"), "the unmasked vendor is VENDOR's");
	check(parameter_text_is(context, WEBGL_UNMASKED_RENDERER, "WebKit WebGL"), "the unmasked renderer is RENDERER's");
	check(error_is(context, GL_NO_ERROR), "nothing is recorded");
	context_end(session, context);

	/* WebGL 2 is offered none of the two. */
	error = context_new(share, 2U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context of WebGL 2 for the extensions");
		return;
	}
	offered = webgl_extension_offered(context, WEBGL_EXT_ANISOTROPIC);
	offered |= webgl_extension_offered(context, WEBGL_EXT_RENDERER_INFO);
	check(offered == 0, "WebGL 2 is offered neither");
	context_end(session, context);
}

/* Whether getParameter gives a string. */
static int
parameter_text_is(
	struct webgl_context *context,
	GLenum name,
	const char *wanted)
{
	struct webgl_value value;
	int differs;

	/* The string answered. */
	webgl_get_parameter(context, name, &value);
	if (value.kind != WEBGL_VALUE_STRING)
		return 0;
	differs = strcmp(value.as.string, wanted);

	/* Succeeded: whether it is the one. */
	return differs == 0;
}

/* Whether getParameter gives nothing and records INVALID_ENUM. */
static int
parameter_refused(
	struct webgl_context *context,
	GLenum name)
{
	struct webgl_value value;
	int recorded;

	/* The question and its error. */
	webgl_get_parameter(context, name, &value);
	recorded = error_is(context, GL_INVALID_ENUM);

	/* Succeeded: whether both held. */
	return value.kind == WEBGL_VALUE_NULL && recorded;
}

/* A lost context says so once and does nothing else. */
static void
test_lost(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_value value;
	struct reports reports;
	GLenum first;
	GLenum second;
	int enabled;
	int error;

	attributes_all(&wanted);
	error = context_new(share, 1U, &wanted, &session, &context);
	if (error != 0) {
		check(0, "a context to lose");
		return;
	}
	memset(&reports, 0, sizeof(reports));
	webgl_context_report(context, report_note, &reports);
	webgl_enable(context, GL_BLEND);
	webgl_scissor(context, 0, 0, -1, 1);
	webgl_session_lose(context->session);

	first = webgl_get_error(context);
	second = webgl_get_error(context);
	check(first == WEBGL_CONTEXT_LOST_WEBGL && second == GL_NO_ERROR, "the loss is told once");
	reports.count = 0U;
	webgl_enable(context, 0x0DE1U);
	webgl_scissor(context, 0, 0, -1, 1);
	webgl_clear(context, 0x1U);
	webgl_line_width(context, 0.0f);
	first = webgl_get_error(context);
	check(first == GL_NO_ERROR && reports.count == 0U, "calls record nothing afterwards");
	enabled = webgl_is_enabled(context, GL_BLEND);
	check(enabled == 0, "isEnabled is false");
	webgl_get_parameter(context, GL_VIEWPORT, &value);
	first = webgl_get_error(context);
	check(value.kind == WEBGL_VALUE_NULL && first == GL_NO_ERROR, "getParameter gives nothing");
	context_end(session, context);
}
