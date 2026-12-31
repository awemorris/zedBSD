/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the shaders, programs and uniforms of WebGL's layer
 * (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and OpenGL ES over
 * the host's Vulkan (lavapipe).  A Vulkan instance of its own stands for the
 * page's renderer, to make the maker of shared images.  Built and run by
 * webgl-program-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The checks that failed. */
static unsigned failures;

/* A triangle over everything, and green. */
static const char *const fill_vertex =
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const fill_fragment =
	"precision mediump float;\n"
	"void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }\n";

/* A uniform of every type of WebGL 1, each read by the shader. */
static const char *const types_fragment =
	"precision mediump float;\n"
	"uniform float f1; uniform vec2 f2; uniform vec3 f3; uniform vec4 f4;\n"
	"uniform int i1; uniform ivec2 i2; uniform ivec3 i3; uniform ivec4 i4;\n"
	"uniform bool b1; uniform bvec2 b2; uniform bvec3 b3; uniform bvec4 b4;\n"
	"uniform mat2 m2; uniform mat3 m3; uniform mat4 m4;\n"
	"uniform sampler2D s2; uniform samplerCube sc;\n"
	"void main() {\n"
	"  float sum = f1 + f2.x + f3.x + f4.x + float(i1 + i2.x + i3.x + i4.x);\n"
	"  if (b1 || b2.x || b3.x || b4.x) sum += 1.0;\n"
	"  sum += m2[0][0] + m3[0][0] + m4[0][0];\n"
	"  gl_FragColor = vec4(sum) + texture2D(s2, vec2(0.0)) + textureCube(sc, vec3(1.0));\n"
	"}\n";

/* Arrays of one and of three elements, an array of samplers, a struct array, and a plain one. */
static const char *const arrays_fragment =
	"precision mediump float;\n"
	"struct light { vec4 color; };\n"
	"uniform vec4 a[3]; uniform float one[1]; uniform float plain;\n"
	"uniform light lights[2]; uniform sampler2D s[2];\n"
	"void main() {\n"
	"  gl_FragColor = a[0] + a[1] + a[2] + vec4(one[0] + plain) + lights[0].color + lights[1].color +\n"
	"    texture2D(s[0], vec2(0.0)) + texture2D(s[1], vec2(0.0));\n"
	"}\n";

/* Each type of types_fragment: its name, GL type, components of a column, columns, and 'f', 'i', 'b' or 's' for what it takes. */
struct uniform_case {
	const char *name;
	GLenum type;
	unsigned components;
	unsigned columns;
	char takes;
};
static const struct uniform_case uniform_cases[] = {
	{ "f1", GL_FLOAT, 1U, 1U, 'f' },
	{ "f2", GL_FLOAT_VEC2, 2U, 1U, 'f' },
	{ "f3", GL_FLOAT_VEC3, 3U, 1U, 'f' },
	{ "f4", GL_FLOAT_VEC4, 4U, 1U, 'f' },
	{ "i1", GL_INT, 1U, 1U, 'i' },
	{ "i2", GL_INT_VEC2, 2U, 1U, 'i' },
	{ "i3", GL_INT_VEC3, 3U, 1U, 'i' },
	{ "i4", GL_INT_VEC4, 4U, 1U, 'i' },
	{ "b1", GL_BOOL, 1U, 1U, 'b' },
	{ "b2", GL_BOOL_VEC2, 2U, 1U, 'b' },
	{ "b3", GL_BOOL_VEC3, 3U, 1U, 'b' },
	{ "b4", GL_BOOL_VEC4, 4U, 1U, 'b' },
	{ "m2", GL_FLOAT_MAT2, 2U, 2U, 'f' },
	{ "m3", GL_FLOAT_MAT3, 3U, 3U, 'f' },
	{ "m4", GL_FLOAT_MAT4, 4U, 4U, 'f' },
	{ "s2", GL_SAMPLER_2D, 1U, 1U, 's' },
	{ "sc", GL_SAMPLER_CUBE, 1U, 1U, 's' }
};

/* A fragment shader with a loop WebGL 1 has not. */
static const char *const while_fragment =
	"precision mediump float;\n"
	"void main() { int i = 0; while (i < 3) { i++; } gl_FragColor = vec4(1.0); }\n";

static void check(int passed, const char *name);
static int context_new(struct gpu_share *share, struct webgl_session **session, struct webgl_context **context);
static void context_end(struct webgl_session *session, struct webgl_context *context);
static int error_is(struct webgl_context *context, GLenum wanted);
static int pixel_is(GLint x, GLint y, int red, int green, int blue, int alpha);
static struct webgl_object *shader_make(struct webgl_context *context, GLenum type, const char *source);
static struct webgl_object *program_make(struct webgl_context *context, const char *vertex_source, const char *fragment_source, struct webgl_object **vertex, struct webgl_object **fragment);
static int shader_flag(struct webgl_context *context, struct webgl_object *shader, GLenum parameter);
static int program_flag(struct webgl_context *context, struct webgl_object *program, GLenum parameter);
static int program_number(struct webgl_context *context, struct webgl_object *program, GLenum parameter);
static int log_has(char *log, const char *part);
static struct webgl_object *current_program(struct webgl_context *context);
static void draw(struct webgl_context *context, struct webgl_object *program);
static int draws_green(struct webgl_context *context, struct webgl_object *program);
static void present(struct webgl_context *context);
static void test_shaders(struct gpu_share *share);
static void test_attaching(struct gpu_share *share);
static void test_deleting(struct gpu_share *share);
static void test_attributes(struct gpu_share *share);
static void test_failed_links(struct gpu_share *share);
static int value_numbers(const struct webgl_value *value, enum webgl_value_kind kind, unsigned count, const double *wanted);
static void uniform_case_run(struct webgl_context *context, struct webgl_object *program, const struct uniform_case *one);
static void test_types(struct gpu_share *share);
static struct webgl_uniform_location *location_of(struct webgl_context *context, struct webgl_object *program, const char *name);
static int no_location(struct webgl_context *context, struct webgl_object *program, const char *name);
static double float_at(struct webgl_context *context, struct webgl_object *program, const char *name, unsigned component);
static void test_arrays(struct gpu_share *share);
static void test_locations(struct gpu_share *share);
static void test_samplers(struct gpu_share *share);
static void test_lifetimes(struct gpu_share *share);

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
	test_shaders(share);
	test_attaching(share);
	test_deleting(share);
	test_attributes(share);
	test_failed_links(share);
	test_types(share);
	test_arrays(share);
	test_locations(share);
	test_samplers(share);
	test_lifetimes(share);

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

/* A session and a context of WebGL 1, begun.  0 or an errno value. */
static int
context_new(
	struct gpu_share *share,
	struct webgl_session **session,
	struct webgl_context **context)
{
	struct webgl_attributes wanted;
	int error;

	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.depth = 1;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = 1;
	error = webgl_session_open(share, share, "https://a.example", session);
	if (error != 0)
		return error;
	error = webgl_context_create(*session, 1U, &wanted, 8U, 8U, context);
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
	if (first != wanted || second != GL_NO_ERROR) {
		printf("errors 0x%x 0x%x\n", first, second);
		return 0;
	}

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

/* A shader of a source, compiled. */
static struct webgl_object *
shader_make(
	struct webgl_context *context,
	GLenum type,
	const char *source)
{
	struct webgl_object *shader;

	shader = webgl_create_shader(context, type);
	webgl_shader_source(context, shader, source, strlen(source));
	webgl_compile_shader(context, shader);
	return shader;
}

/* A program of two sources, linked; the shaders are the caller's too. */
static struct webgl_object *
program_make(
	struct webgl_context *context,
	const char *vertex_source,
	const char *fragment_source,
	struct webgl_object **vertex,
	struct webgl_object **fragment)
{
	struct webgl_object *program;

	*vertex = shader_make(context, GL_VERTEX_SHADER, vertex_source);
	*fragment = shader_make(context, GL_FRAGMENT_SHADER, fragment_source);
	program = webgl_create_program(context);
	webgl_attach_shader(context, program, *vertex);
	webgl_attach_shader(context, program, *fragment);
	webgl_link_program(context, program);
	return program;
}

/* One truth of getShaderParameter, -1 for no answer. */
static int
shader_flag(
	struct webgl_context *context,
	struct webgl_object *shader,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_shader_parameter(context, shader, parameter, &value);
	if (value.kind != WEBGL_VALUE_BOOL)
		return -1;
	return value.as.integers[0];
}

/* One truth of getProgramParameter, -1 for no answer. */
static int
program_flag(
	struct webgl_context *context,
	struct webgl_object *program,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_program_parameter(context, program, parameter, &value);
	if (value.kind != WEBGL_VALUE_BOOL)
		return -1;
	return value.as.integers[0];
}

/* One count of getProgramParameter, -1 for no answer. */
static int
program_number(
	struct webgl_context *context,
	struct webgl_object *program,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_program_parameter(context, program, parameter, &value);
	if (value.kind != WEBGL_VALUE_INT)
		return -1;
	return value.as.integers[0];
}

/* Whether a log holds a part; the log is freed. */
static int
log_has(
	char *log,
	const char *part)
{
	const char *found;

	if (log == NULL)
		return 0;
	found = strstr(log, part);
	if (found == NULL)
		printf("log: %s\n", log);
	free(log);
	return found != NULL;
}

/* The program in use, as getParameter says. */
static struct webgl_object *
current_program(
	struct webgl_context *context)
{
	struct webgl_value value;

	webgl_get_parameter(context, GL_CURRENT_PROGRAM, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return NULL;
	return value.as.object;
}

/* Draws the triangle over everything with the program's "position". */
static void
draw(
	struct webgl_context *context,
	struct webgl_object *program)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	GLuint buffer;
	GLint location;

	location = webgl_get_attrib_location(context, program, "position");
	if (location < 0)
		return;
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* The corners from a buffer: the context reads no client arrays. */
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STREAM_DRAW);
	glVertexAttribPointer((GLuint)location, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glBindBuffer(GL_ARRAY_BUFFER, 0U);
	glEnableVertexAttribArray((GLuint)location);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray((GLuint)location);
	glDeleteBuffers(1, &buffer);
}

/* Whether drawing with the program in use gives green. */
static int
draws_green(
	struct webgl_context *context,
	struct webgl_object *program)
{
	draw(context, program);
	return pixel_is(3, 3, 0, 255, 0, 255);
}

/* Presents a picture, so that the layer draws with its own program in between. */
static void
present(
	struct webgl_context *context)
{
	struct paint_shared_image *image;
	int error;

	webgl_context_drawn(context);
	image = NULL;
	error = webgl_context_present(context, &image);
	check(error == 0, "a picture is presented");
	if (error == 0)
		paint_shared_image_drop(image);
}

/* Types, sources, compiles, precisions and the delete of a shader in no program. */
static void
test_shaders(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *shader;
	struct webgl_object *other;
	struct webgl_value value;
	const char *source;
	const char *kept;
	char *long_source;
	char *log;
	GLint range[2];
	GLint bits;
	size_t bytes;
	int answered;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the shaders");
		return;
	}

	/* Only the two types. */
	shader = webgl_create_shader(context, 0x8DD9U);
	check(shader == NULL, "no geometry shader");
	check(error_is(context, GL_INVALID_ENUM), "a geometry type is an invalid enum");

	/* The source is kept and given back, any character. */
	shader = webgl_create_shader(context, GL_FRAGMENT_SHADER);
	kept = webgl_get_shader_source(context, shader, &bytes);
	check(kept != NULL && bytes == 0U, "a new shader has an empty source");
	source = "// \346\227\245\346\234\254\350\252\236\nprecision mediump float;\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	webgl_shader_source(context, shader, source, strlen(source));
	kept = webgl_get_shader_source(context, shader, &bytes);
	check(kept != NULL && bytes == strlen(source) && memcmp(kept, source, bytes) == 0, "the source comes back as given");
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 0, "not compiled yet");
	webgl_compile_shader(context, shader);
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 1, "a comment of any character compiles");

	/* A new source changes nothing until it is compiled. */
	webgl_shader_source(context, shader, while_fragment, strlen(while_fragment));
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 1, "the status is of the last compile");
	webgl_compile_shader(context, shader);
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 0, "a while loop does not compile");
	log = webgl_get_shader_info_log(context, shader);
	check(log != NULL && log[0] != '\0', "and the log says why");
	free(log);
	check(error_is(context, GL_NO_ERROR), "a failed compile is no error");

	/* A zero character and a source over 1 MiB are refused by the layer. */
	webgl_shader_source(context, shader, "void main(){}\0junk", 18U);
	webgl_compile_shader(context, shader);
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 0, "a zero character does not compile");
	log = webgl_get_shader_info_log(context, shader);
	check(log_has(log, "zero character"), "the log names the zero character");
	long_source = malloc(1048577U);
	memset(long_source, ' ', 1048577U);
	webgl_shader_source(context, shader, long_source, 1048577U);
	free(long_source);
	webgl_compile_shader(context, shader);
	log = webgl_get_shader_info_log(context, shader);
	check(shader_flag(context, shader, GL_COMPILE_STATUS) == 0 && log_has(log, "longer than"), "a source over 1 MiB does not compile");

	/* The type and a parameter there is not. */
	webgl_get_shader_parameter(context, shader, GL_SHADER_TYPE, &value);
	check(value.kind == WEBGL_VALUE_UINT && value.as.unsigneds[0] == GL_FRAGMENT_SHADER, "the shader type");
	webgl_get_shader_parameter(context, shader, GL_INFO_LOG_LENGTH, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "no INFO_LOG_LENGTH in WebGL");

	/* The precisions. */
	answered = webgl_get_shader_precision_format(context, GL_VERTEX_SHADER, GL_HIGH_FLOAT, range, &bits);
	check(answered && range[0] == 127 && range[1] == 127 && bits == 23, "the float precision");
	answered = webgl_get_shader_precision_format(context, GL_FRAGMENT_SHADER, GL_LOW_INT, range, &bits);
	check(answered && range[0] == 31 && range[1] == 30 && bits == 0, "the int precision");
	answered = webgl_get_shader_precision_format(context, GL_TEXTURE_2D, GL_LOW_INT, range, &bits);
	check(!answered && error_is(context, GL_INVALID_ENUM), "a precision of no shader type");
	answered = webgl_get_shader_precision_format(context, GL_VERTEX_SHADER, GL_HIGH_INT + 1U, range, &bits);
	check(!answered && error_is(context, GL_INVALID_ENUM), "no such precision");

	/* Deleted and in no program: gone, and its name not taken for a new one's. */
	check(webgl_is_shader(context, shader) == 1, "a shader is one");
	webgl_delete_shader(context, shader);
	other = webgl_create_shader(context, GL_VERTEX_SHADER);
	check(webgl_is_shader(context, shader) == 0, "a deleted shader is none");
	webgl_get_shader_parameter(context, shader, GL_SHADER_TYPE, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_VALUE), "and a call on it an invalid value");
	webgl_delete_shader(context, shader);
	check(error_is(context, GL_NO_ERROR) && webgl_is_shader(context, other) == 1, "a second delete does nothing");
	webgl_object_drop(shader);
	webgl_object_drop(other);
	check(error_is(context, GL_NO_ERROR), "no other error");

	context_end(session, context);
}

/* Attaching, detaching and links that cannot work. */
static void
test_attaching(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *second;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *attached[2];
	struct webgl_value value;
	unsigned count;
	char *log;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for attaching");
		return;
	}
	vertex = shader_make(context, GL_VERTEX_SHADER, fill_vertex);
	second = shader_make(context, GL_VERTEX_SHADER, fill_vertex);
	fragment = shader_make(context, GL_FRAGMENT_SHADER, while_fragment);
	program = webgl_create_program(context);
	check(webgl_is_program(context, program) == 1, "a program is one");

	/* One of each type. */
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, second);
	check(error_is(context, GL_INVALID_OPERATION), "a second vertex shader is refused");
	webgl_attach_shader(context, program, vertex);
	check(error_is(context, GL_INVALID_OPERATION), "the same shader twice is refused");
	webgl_detach_shader(context, program, second);
	check(error_is(context, GL_INVALID_OPERATION), "a shader not attached cannot be detached");

	/* One shader alone, then a shader that did not compile: no link, no error. */
	webgl_link_program(context, program);
	check(program_flag(context, program, GL_LINK_STATUS) == 0, "one shader does not link");
	log = webgl_get_program_info_log(context, program);
	check(log != NULL && log[0] != '\0', "and the log says so");
	free(log);
	webgl_attach_shader(context, program, fragment);
	webgl_link_program(context, program);
	check(program_flag(context, program, GL_LINK_STATUS) == 0, "a failed compile does not link");
	check(error_is(context, GL_NO_ERROR), "a failed link is no error");

	/* The shaders attached, in order, and the counts. */
	error = webgl_get_attached_shaders(context, program, attached, &count);
	check(error == 1 && count == 2U && attached[0] == vertex && attached[1] == fragment, "the attached shaders");
	check(program_number(context, program, GL_ATTACHED_SHADERS) == 2, "two are attached");
	check(program_number(context, program, GL_ACTIVE_ATTRIBUTES) == 0, "no attributes without a link");
	webgl_get_program_parameter(context, program, GL_INFO_LOG_LENGTH, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "no INFO_LOG_LENGTH in WebGL");

	webgl_delete_program(context, program);
	webgl_delete_shader(context, vertex);
	webgl_delete_shader(context, second);
	webgl_delete_shader(context, fragment);
	check(webgl_is_shader(context, vertex) == 0, "a program that goes lets its shaders go");
	check(error_is(context, GL_NO_ERROR), "no other error");
	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(second);
	webgl_object_drop(fragment);
	context_end(session, context);
}

/* Shaders and a program deleted while they are used keep working. */
static void
test_deleting(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *other;
	struct webgl_value value;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for deleting");
		return;
	}
	program = program_make(context, fill_vertex, fill_fragment, &vertex, &fragment);
	check(program_flag(context, program, GL_LINK_STATUS) == 1, "the program links");
	webgl_validate_program(context, program);
	check(program_flag(context, program, GL_VALIDATE_STATUS) == 1, "and validates");
	webgl_use_program(context, program);
	check(current_program(context) == program, "it is the program in use");

	/* Deleted while used: still there, and it draws, also after the layer drew with its own. */
	webgl_delete_shader(context, vertex);
	webgl_delete_shader(context, fragment);
	webgl_delete_program(context, program);
	check(webgl_is_program(context, program) == 1 && webgl_is_shader(context, vertex) == 1, "both are still there");
	check(program_flag(context, program, GL_DELETE_STATUS) == 1 && shader_flag(context, fragment, GL_DELETE_STATUS) == 1, "and marked");
	check(draws_green(context, program), "the deleted program draws");
	present(context);
	check(draws_green(context, program), "also after a picture was presented");
	check(error_is(context, GL_NO_ERROR), "with no error");

	/* Left: gone, with its shaders; new objects of the same names are not taken for them. */
	webgl_use_program(context, NULL);
	other = webgl_create_program(context);
	check(webgl_is_program(context, program) == 0, "left, it is gone");
	check(webgl_is_shader(context, vertex) == 0 && webgl_is_shader(context, fragment) == 0, "and its shaders");
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_VALUE), "a call on it is an invalid value");
	webgl_use_program(context, program);
	check(error_is(context, GL_INVALID_VALUE) && current_program(context) == NULL, "it cannot be used again");
	check(webgl_is_program(context, other) == 1, "the new one is there");

	webgl_object_drop(other);
	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	check(error_is(context, GL_NO_ERROR), "no other error");
	context_end(session, context);
}

/* The names and places of attributes. */
static void
test_attributes(
	struct gpu_share *share)
{
	static const char *const bad[] = { "a\"b", "a$b", "a`b", "a@b", "a\\b", "a'b", "a\303\240" };
	static const char *const reserved[] = { "gl_x", "webgl_x", "_webgl_x" };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_active active;
	char name[260];
	char source[600];
	unsigned index;
	GLint location;
	int answered;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the attributes");
		return;
	}
	program = program_make(context, fill_vertex, fill_fragment, &vertex, &fragment);

	/* The length. */
	memset(name, 'a', 257U);
	name[257] = '\0';
	webgl_bind_attrib_location(context, program, 0U, name);
	check(error_is(context, GL_INVALID_VALUE), "257 characters cannot be bound");
	location = webgl_get_attrib_location(context, program, name);
	check(location == -1 && error_is(context, GL_INVALID_VALUE), "nor asked for");
	name[256] = '\0';
	webgl_bind_attrib_location(context, program, 0U, name);
	location = webgl_get_attrib_location(context, program, name);
	check(location == -1 && error_is(context, GL_NO_ERROR), "256 characters are a name");

	/* The characters and the reserved prefixes. */
	for (index = 0U; index < sizeof(bad) / sizeof(bad[0]); index++) {
		webgl_bind_attrib_location(context, program, 0U, bad[index]);
		check(error_is(context, GL_INVALID_VALUE), "a character GLSL has not");
	}
	for (index = 0U; index < sizeof(reserved) / sizeof(reserved[0]); index++) {
		webgl_bind_attrib_location(context, program, 0U, reserved[index]);
		check(error_is(context, GL_INVALID_OPERATION), "a reserved name cannot be bound");
		location = webgl_get_attrib_location(context, program, reserved[index]);
		check(location == -1 && error_is(context, GL_NO_ERROR), "and has no place");
	}
	webgl_bind_attrib_location(context, program, 16U, "position");
	check(error_is(context, GL_INVALID_VALUE), "a place past the attributes");

	/* A bound place takes at the next link. */
	webgl_bind_attrib_location(context, program, 3U, "position");
	webgl_link_program(context, program);
	location = webgl_get_attrib_location(context, program, "position");
	check(location == 3, "the bound place");
	webgl_bind_attrib_location(context, program, 5U, "position");
	location = webgl_get_attrib_location(context, program, "position");
	check(location == 3, "which does not move without a link");
	webgl_link_program(context, program);
	location = webgl_get_attrib_location(context, program, "position");
	check(location == 5, "and moves with the next one");
	webgl_use_program(context, program);
	check(draws_green(context, program), "drawn at the bound place");

	/* The active attribute. */
	check(program_number(context, program, GL_ACTIVE_ATTRIBUTES) == 1, "one attribute");
	answered = webgl_get_active_attrib(context, program, 0U, &active);
	check(answered && strcmp(active.name, "position") == 0 && active.type == GL_FLOAT_VEC2 && active.size == 1, "the attribute");
	free(active.name);
	answered = webgl_get_active_attrib(context, program, 1U, &active);
	check(!answered && active.name == NULL && error_is(context, GL_INVALID_VALUE), "no second one");

	/* A shader whose attribute has a name of 256 characters. */
	(void)snprintf(source, sizeof(source), "attribute vec2 %s;\nvoid main() { gl_Position = vec4(%s, 0.0, 1.0); }\n", name, name);
	webgl_shader_source(context, vertex, source, strlen(source));
	webgl_compile_shader(context, vertex);
	webgl_link_program(context, program);
	location = webgl_get_attrib_location(context, program, name);
	check(location >= 0 && error_is(context, GL_NO_ERROR), "a name of 256 characters has a place");

	/* Without a link there is no place. */
	webgl_detach_shader(context, program, fragment);
	webgl_link_program(context, program);
	location = webgl_get_attrib_location(context, program, "position");
	check(location == -1 && error_is(context, GL_INVALID_OPERATION), "no place in a program not linked");

	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	check(error_is(context, GL_NO_ERROR), "no other error");
	context_end(session, context);
}

/* Programs whose links fail, also the one in use. */
static void
test_failed_links(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *unlinked;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the failed links");
		return;
	}
	program = program_make(context, fill_vertex, fill_fragment, &vertex, &fragment);
	unlinked = webgl_create_program(context);
	webgl_use_program(context, program);
	webgl_use_program(context, unlinked);
	check(error_is(context, GL_INVALID_OPERATION) && current_program(context) == program, "a program not linked is not used");
	check(webgl_program_ready(context) == 1 && draws_green(context, program), "the one before stays");

	/* The link of the program in use fails: it stays in use and cannot draw. */
	webgl_detach_shader(context, program, fragment);
	webgl_link_program(context, program);
	check(program_flag(context, program, GL_LINK_STATUS) == 0, "the link fails");
	check(current_program(context) == program, "it stays in use");
	check(webgl_program_ready(context) == 0, "and cannot draw");
	webgl_use_program(context, program);
	check(error_is(context, GL_INVALID_OPERATION), "nor be taken into use again");
	present(context);
	webgl_attach_shader(context, program, fragment);
	webgl_link_program(context, program);
	check(webgl_program_ready(context) == 1, "linked again it draws");
	check(draws_green(context, program), "green");

	/* The same with a program deleted while in use. */
	webgl_delete_program(context, program);
	webgl_detach_shader(context, program, fragment);
	webgl_link_program(context, program);
	present(context);
	webgl_attach_shader(context, program, fragment);
	webgl_link_program(context, program);
	check(draws_green(context, program), "a deleted program in use links again and draws");
	check(error_is(context, GL_NO_ERROR), "with no error");

	webgl_object_drop(unlinked);
	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	context_end(session, context);
}

/* Whether a value has the kind, the count and the numbers. */
static int
value_numbers(
	const struct webgl_value *value,
	enum webgl_value_kind kind,
	unsigned count,
	const double *wanted)
{
	unsigned index;
	double number;

	if (value->kind != kind || value->count != count) {
		printf("value kind %d count %u\n", (int)value->kind, value->count);
		return 0;
	}
	for (index = 0U; index < count; index++) {
		number = (double)value->as.integers[index];
		if (kind == WEBGL_VALUE_FLOAT || kind == WEBGL_VALUE_FLOATS)
			number = (double)value->as.floats[index];
		if (number != wanted[index]) {
			printf("value[%u] = %g, not %g\n", index, number, wanted[index]);
			return 0;
		}
	}

	/* Succeeded. */
	return 1;
}

/* Sets one uniform of a type with the right calls, reads it back, and tries the calls that do not fit it. */
static void
uniform_case_run(
	struct webgl_context *context,
	struct webgl_object *program,
	const struct uniform_case *one)
{
	struct webgl_uniform_location *location;
	struct webgl_value value;
	struct webgl_active active;
	enum webgl_value_kind kind;
	unsigned components;
	unsigned other;
	GLfloat floats[16];
	GLint integers[16];
	double wanted[16];
	unsigned count;
	unsigned index;
	unsigned found;
	int answered;
	char name[96];

	/* The active uniform of the name has the type. */
	found = 0U;
	for (index = 0U; index < 17U; index++) {
		answered = webgl_get_active_uniform(context, program, index, &active);
		if (!answered)
			break;
		if (strcmp(active.name, one->name) == 0 && active.type == one->type && active.size == 1)
			found++;
		free(active.name);
	}
	(void)snprintf(name, sizeof(name), "%s is active with its type", one->name);
	check(found == 1U, name);

	/* The numbers 1, 2, ... (for a bool 0 and 1 by turns, for a sampler unit 2). */
	count = one->components * one->columns;
	for (index = 0U; index < count; index++) {
		floats[index] = (GLfloat)(index + 1U);
		integers[index] = (GLint)(index + 1U);
		wanted[index] = (double)(index + 1U);
		if (one->takes == 'b') {
			integers[index] = (GLint)(index % 2U);
			wanted[index] = (double)(index % 2U);
		}
		if (one->takes == 's') {
			integers[index] = 2;
			wanted[index] = 2.0;
		}
	}
	location = location_of(context, program, one->name);
	if (one->columns > 1U)
		webgl_uniform_matrix(context, "uniformMatrix", location, one->columns, 0, floats, count);
	else if (one->takes == 'f')
		webgl_uniform_floats(context, "uniformfv", location, one->components, 0, floats, count);
	else
		webgl_uniform_integers(context, "uniformiv", location, one->components, 0, integers, count);
	(void)snprintf(name, sizeof(name), "%s is set", one->name);
	check(error_is(context, GL_NO_ERROR), name);
	kind = WEBGL_VALUE_FLOATS;
	if (one->takes == 'i' || one->takes == 's')
		kind = WEBGL_VALUE_INTS;
	if (one->takes == 'b')
		kind = WEBGL_VALUE_BOOLS;
	if (count == 1U) {
		if (kind == WEBGL_VALUE_FLOATS)
			kind = WEBGL_VALUE_FLOAT;
		else if (kind == WEBGL_VALUE_INTS)
			kind = WEBGL_VALUE_INT;
		else
			kind = WEBGL_VALUE_BOOL;
	}
	webgl_get_uniform(context, program, location, &value);
	(void)snprintf(name, sizeof(name), "%s reads back", one->name);
	check(value_numbers(&value, kind, count, wanted), name);

	/* A bool takes floats too: zero is false, anything else true. */
	if (one->takes == 'b') {
		for (index = 0U; index < count; index++) {
			floats[index] = 0.0f;
			wanted[index] = 0.0;
			if (index % 2U == 0U) {
				floats[index] = 2.5f;
				wanted[index] = 1.0;
			}
		}
		webgl_uniform_floats(context, "uniformfv", location, one->components, 0, floats, count);
		webgl_get_uniform(context, program, location, &value);
		(void)snprintf(name, sizeof(name), "%s takes floats", one->name);
		check(error_is(context, GL_NO_ERROR) && value_numbers(&value, kind, count, wanted), name);
	}

	/* The calls that do not fit. */
	(void)snprintf(name, sizeof(name), "%s refuses calls that do not fit", one->name);
	if (one->takes != 'i' && one->takes != 's' && one->takes != 'b' && one->columns == 1U) {
		webgl_uniform_integers(context, "uniformiv", location, one->components, 0, integers, count);
		check(error_is(context, GL_INVALID_OPERATION), name);
	}
	if (one->takes == 'i' || one->takes == 's' || one->columns > 1U) {
		components = one->components;
		if (one->columns > 1U)
			components = 4U;
		webgl_uniform_floats(context, "uniformfv", location, components, 0, floats, 4U * components);
		check(error_is(context, GL_INVALID_OPERATION), name);
	}
	if (one->columns == 1U) {
		webgl_uniform_matrix(context, "uniformMatrix2fv", location, 2U, 0, floats, 4U);
		check(error_is(context, GL_INVALID_OPERATION), name);
		other = one->components + 1U;
		if (other > 4U)
			other = 3U;
		webgl_uniform_floats(context, "uniformfv", location, other, 0, floats, 12U);
		check(error_is(context, GL_INVALID_OPERATION), name);
	}
	webgl_get_uniform(context, program, location, &value);
	(void)snprintf(name, sizeof(name), "%s keeps a value after refused calls", one->name);
	check(value_numbers(&value, kind, count, wanted), name);
	webgl_uniform_location_free(location);
}

/* A uniform of every type. */
static void
test_types(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	unsigned index;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the types");
		return;
	}
	program = program_make(context, fill_vertex, types_fragment, &vertex, &fragment);
	check(program_flag(context, program, GL_LINK_STATUS) == 1, "the shader of every type links");
	check(program_number(context, program, GL_ACTIVE_UNIFORMS) == 17, "seventeen uniforms");
	webgl_use_program(context, program);
	for (index = 0U; index < sizeof(uniform_cases) / sizeof(uniform_cases[0]); index++)
		uniform_case_run(context, program, &uniform_cases[index]);

	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	context_end(session, context);
}

/* A location, which must be there. */
static struct webgl_uniform_location *
location_of(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name)
{
	struct webgl_uniform_location *location;

	location = webgl_get_uniform_location(context, program, name);
	if (location == NULL) {
		printf("no location for %s\n", name);
		check(0, "a location");
	}
	return location;
}

/* Whether a name has no location, and no error is recorded. */
static int
no_location(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name)
{
	struct webgl_uniform_location *location;
	int quiet;

	location = webgl_get_uniform_location(context, program, name);
	quiet = error_is(context, GL_NO_ERROR);
	webgl_uniform_location_free(location);
	return location == NULL && quiet;
}

/* One component of a float or vec uniform. */
static double
float_at(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name,
	unsigned component)
{
	struct webgl_uniform_location *location;
	struct webgl_value value;

	location = location_of(context, program, name);
	webgl_get_uniform(context, program, location, &value);
	webgl_uniform_location_free(location);
	if (value.kind != WEBGL_VALUE_FLOAT && value.kind != WEBGL_VALUE_FLOATS)
		return -1.0;
	return (double)value.as.floats[component];
}

/* Arrays: their places, the ends and the names that are none. */
static void
test_arrays(
	struct gpu_share *share)
{
	static const char *const none[] = { "a[3]", "a[ 1]", "a[+1]", "a[]", "a[-1]", "a[99999999999]", "a[1", "plain[0]", "lights", "lights[0]", "a.x", "lights[2].color", "" };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_uniform_location *location;
	struct webgl_uniform_location *plain;
	struct webgl_uniform_location *one;
	struct webgl_active active;
	GLfloat numbers[24];
	char name[64];
	unsigned index;
	int answered;
	int found;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the arrays");
		return;
	}
	program = program_make(context, fill_vertex, arrays_fragment, &vertex, &fragment);
	webgl_use_program(context, program);
	for (index = 0U; index < 24U; index++)
		numbers[index] = (GLfloat)(index + 1U);

	/* The name alone is element 0; an element past the start writes to the end only. */
	location = location_of(context, program, "a[1]");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 12U);
	check(error_is(context, GL_NO_ERROR), "the end of an array is dropped without an error");
	check(float_at(context, program, "a[0]", 0U) == 0.0 && float_at(context, program, "a[1]", 0U) == 1.0 && float_at(context, program, "a[2]", 0U) == 5.0, "from the element on");
	webgl_uniform_location_free(location);
	location = location_of(context, program, "a");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(float_at(context, program, "a[0]", 3U) == 4.0, "the name alone is element 0");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 7U);
	check(error_is(context, GL_INVALID_VALUE), "not a whole number of elements");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 0U);
	check(error_is(context, GL_INVALID_VALUE), "no numbers");
	webgl_uniform_floats(context, "uniform4f", location, 4U, 1, numbers, 8U);
	check(error_is(context, GL_INVALID_VALUE), "a call of single numbers gives one element");
	webgl_uniform_location_free(location);

	/* An array of one element takes more, truncated; a plain uniform does not. */
	one = location_of(context, program, "one[0]");
	webgl_uniform_floats(context, "uniform1fv", one, 1U, 0, numbers + 8, 3U);
	check(error_is(context, GL_NO_ERROR) && float_at(context, program, "one", 0U) == 9.0, "an array of one element");
	plain = location_of(context, program, "plain");
	webgl_uniform_floats(context, "uniform1fv", plain, 1U, 0, numbers, 2U);
	check(error_is(context, GL_INVALID_OPERATION), "two numbers for one that is no array");
	webgl_uniform_location_free(one);
	webgl_uniform_location_free(plain);

	/* A struct array's members are names of their own. */
	location = location_of(context, program, "lights[1].color");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers + 4, 4U);
	check(float_at(context, program, "lights[1].color", 1U) == 6.0, "a member of an element");
	webgl_uniform_location_free(location);

	/* The active names of arrays. */
	found = 0;
	for (index = 0U; index < 16U; index++) {
		answered = webgl_get_active_uniform(context, program, index, &active);
		if (!answered)
			break;
		if (strcmp(active.name, "a[0]") == 0 && active.size == 3)
			found++;
		if (strcmp(active.name, "one[0]") == 0 && active.size == 1)
			found++;
		if (strcmp(active.name, "plain") == 0 && active.size == 1)
			found++;
		free(active.name);
	}
	check(found == 3 && error_is(context, GL_INVALID_VALUE), "arrays are named with [0]");

	/* The names that are none. */
	for (index = 0U; index < sizeof(none) / sizeof(none[0]); index++) {
		(void)snprintf(name, sizeof(name), "no location for '%s'", none[index]);
		check(no_location(context, program, none[index]), name);
	}

	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	context_end(session, context);
}

/* Which program and link a location is of. */
static void
test_locations(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *second;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *twin;
	struct webgl_object *elsewhere;
	struct webgl_object *elsewhere_vertex;
	struct webgl_object *elsewhere_fragment;
	struct webgl_object *unlinked;
	struct webgl_uniform_location *location;
	struct webgl_uniform_location *foreign;
	struct webgl_value value;
	struct webgl_attributes wanted;
	GLfloat numbers[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
	char name[300];
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the locations");
		return;
	}
	memset(&wanted, 0, sizeof(wanted));
	error = webgl_context_create(session, 1U, &wanted, 8U, 8U, &second);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}
	program = program_make(context, fill_vertex, arrays_fragment, &vertex, &fragment);
	twin = webgl_create_program(context);
	webgl_attach_shader(context, twin, vertex);
	webgl_attach_shader(context, twin, fragment);
	webgl_link_program(context, twin);
	elsewhere = program_make(second, fill_vertex, arrays_fragment, &elsewhere_vertex, &elsewhere_fragment);
	foreign = location_of(second, elsewhere, "plain");
	location = location_of(context, program, "a");

	/* Without a program in use, and with another. */
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_INVALID_OPERATION), "no program in use");
	webgl_use_program(context, twin);
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_INVALID_OPERATION), "a location of another program");
	webgl_uniform_floats(context, "uniform4fv", foreign, 4U, 0, numbers, 4U);
	check(error_is(context, GL_INVALID_OPERATION), "a location of another context");
	webgl_uniform_floats(context, "uniform4fv", NULL, 4U, 0, numbers, 4U);
	check(error_is(context, GL_NO_ERROR), "no location is ignored");
	webgl_uniform_matrix(context, "uniformMatrix2fv", NULL, 2U, 1, numbers, 4U);
	check(error_is(context, GL_NO_ERROR), "no matrix location is ignored");
	webgl_get_uniform(context, twin, location, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_OPERATION), "getUniform of another program's location");
	webgl_get_uniform(context, program, foreign, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_OPERATION), "getUniform of another context's location");

	/* A matrix is not turned in WebGL 1. */
	webgl_use_program(context, program);
	webgl_uniform_matrix(context, "uniformMatrix2fv", location, 2U, 1, numbers, 4U);
	check(error_is(context, GL_INVALID_VALUE), "transpose is refused");

	/* Linked again, the earlier places are none, also after a failed link. */
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_NO_ERROR), "set before the link");
	webgl_link_program(context, program);
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_INVALID_OPERATION), "the place of the earlier link");
	webgl_get_uniform(context, program, location, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_OPERATION), "nor read");
	webgl_uniform_location_free(location);
	location = location_of(context, program, "a");
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_NO_ERROR), "a new place works");
	webgl_detach_shader(context, program, fragment);
	webgl_link_program(context, program);
	webgl_uniform_floats(context, "uniform4fv", location, 4U, 0, numbers, 4U);
	check(error_is(context, GL_INVALID_OPERATION), "a failed link takes the places");

	/* Refused askings. */
	check(webgl_get_uniform_location(context, program, "a") == NULL && error_is(context, GL_INVALID_OPERATION), "no location in a program not linked");
	unlinked = webgl_create_program(context);
	check(webgl_get_uniform_location(context, unlinked, "gl_x") == NULL && error_is(context, GL_INVALID_OPERATION), "a reserved name in an unlinked program");
	check(webgl_get_uniform_location(context, elsewhere, "a") == NULL && error_is(context, GL_INVALID_OPERATION), "a program of another context");
	check(no_location(context, twin, "gl_a") && no_location(context, twin, "webgl_a") && no_location(context, twin, "_webgl_a"), "reserved names have none");
	memset(name, 'a', 257U);
	name[257] = '\0';
	check(webgl_get_uniform_location(context, twin, name) == NULL && error_is(context, GL_INVALID_VALUE), "a name too long");
	check(webgl_get_uniform_location(context, twin, "a$") == NULL && error_is(context, GL_INVALID_VALUE), "a character GLSL has not");
	check(no_location(context, twin, "missing"), "no such uniform");

	webgl_uniform_location_free(location);
	webgl_uniform_location_free(foreign);
	webgl_object_drop(unlinked);
	webgl_object_drop(program);
	webgl_object_drop(twin);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	webgl_object_drop(elsewhere);
	webgl_object_drop(elsewhere_vertex);
	webgl_object_drop(elsewhere_fragment);
	webgl_context_destroy(second);
	context_end(session, context);
}

/* The units of samplers. */
static void
test_samplers(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_uniform_location *location;
	struct webgl_value value;
	struct webgl_value limit;
	GLint units[3];
	GLint highest;
	double wanted;
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the samplers");
		return;
	}
	program = program_make(context, fill_vertex, arrays_fragment, &vertex, &fragment);
	webgl_use_program(context, program);
	webgl_get_parameter(context, GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &limit);
	highest = limit.as.integers[0] - 1;
	location = location_of(context, program, "s");

	/* The last unit is one, one past it and -1 are none, and the value stays. */
	units[0] = highest;
	webgl_uniform_integers(context, "uniform1i", location, 1U, 1, units, 1U);
	check(error_is(context, GL_NO_ERROR), "the last unit");
	units[0] = highest + 1;
	webgl_uniform_integers(context, "uniform1i", location, 1U, 1, units, 1U);
	check(error_is(context, GL_INVALID_VALUE), "one past the units");
	units[0] = -1;
	webgl_uniform_integers(context, "uniform1i", location, 1U, 1, units, 1U);
	check(error_is(context, GL_INVALID_VALUE), "a unit below zero");
	units[0] = 0;
	units[1] = highest + 1;
	webgl_uniform_integers(context, "uniform1iv", location, 1U, 0, units, 2U);
	check(error_is(context, GL_INVALID_VALUE), "one bad unit among two");
	webgl_get_uniform(context, program, location, &value);
	wanted = (double)highest;
	check(value_numbers(&value, WEBGL_VALUE_INT, 1U, &wanted), "the value before stays");
	webgl_uniform_location_free(location);

	webgl_object_drop(program);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	context_end(session, context);
}

/* Locations that outlive their program's wrapper and their context. */
static void
test_lifetimes(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_uniform_location *early;
	struct webgl_uniform_location *late;
	struct webgl_uniform_location *after;
	GLfloat numbers[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	int error;

	error = context_new(share, &session, &context);
	if (error != 0) {
		check(0, "a context for the lifetimes");
		return;
	}

	/* One freed before the program's wrapper goes, one after; the program is deleted while in use. */
	program = program_make(context, fill_vertex, arrays_fragment, &vertex, &fragment);
	webgl_use_program(context, program);
	early = location_of(context, program, "a");
	late = location_of(context, program, "plain");
	after = location_of(context, program, "one");
	webgl_uniform_location_free(early);
	webgl_delete_program(context, program);
	webgl_delete_shader(context, vertex);
	webgl_delete_shader(context, fragment);
	webgl_object_drop(program);
	webgl_uniform_floats(context, "uniform1f", late, 1U, 1, numbers, 1U);
	check(error_is(context, GL_NO_ERROR), "the place of a program only the context holds");
	webgl_use_program(context, NULL);
	webgl_uniform_floats(context, "uniform1f", late, 1U, 1, numbers, 1U);
	check(error_is(context, GL_INVALID_OPERATION), "after it is left the place is no more of the program in use");
	webgl_uniform_location_free(late);
	webgl_object_drop(vertex);
	webgl_object_drop(fragment);
	check(webgl_get_error(context) == GL_NO_ERROR, "no error from letting go");

	/* One freed after its context. */
	context_end(session, context);
	webgl_uniform_location_free(after);
	check(1, "a place outlives its context");
}
