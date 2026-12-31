/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of OpenGL ES's float and half float textures of the unsized
 * formats (OES_texture_float, OES_texture_half_float and the extensions
 * that go with them), over the host's Vulkan (lavapipe): the values each
 * format and type is read as, sub-images and their type checks, linear
 * filters, mipmaps, framebuffer objects, copies from the framebuffer, and
 * a device that does not filter or does not sample 32-bit floats.
 *
 * The program's own vkGetPhysicalDeviceFormatProperties stands before the
 * library's, so that a case can take features from RGBA32F.
 *
 * Half floats: 0x4100 is 2.5, 0xC280 -3.25, 0x63D0 1000, 0x3800 0.5,
 * 0x3C00 1, 0x4200 3, 0x7C00 infinity, 0xFC00 minus infinity, 0x7E00 a
 * NaN, 0x7BFF 65504 (the largest).
 */

#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The half floats of the values the cases use. */
#define HALF_2_5	0x4100U
#define HALF_M3_25	0xC280U
#define HALF_1000	0x63D0U
#define HALF_0_5	0x3800U
#define HALF_1		0x3C00U
#define HALF_2		0x4000U
#define HALF_3		0x4200U
#define HALF_6		0x4600U

/* The side of a texture large enough that the library lets its texels go on the CPU. */
#define LARGE		128

/* What a case takes from RGBA32F. */
enum weakness {
	WHOLE_DEVICE,
	NO_FLOAT_LINEAR,
	NO_FLOAT_SAMPLING
};

/* The cases that failed. */
static int failures;

/* What the running case takes from RGBA32F. */
static enum weakness weakness;

/* The display, the surface and the context of the case running. */
static EGLDisplay display;
static EGLSurface surface;
static EGLContext context;

/* The program that reads a texture at a place and level, and the one that paints a color. */
static GLuint probe_program;
static GLuint paint_program;
static GLint probe_place;
static GLint probe_level;
static GLint paint_color;

/* The 1x1 RGBA32F framebuffer the probe draws into. */
static GLuint probe_framebuffer;

/* The formats of the five unsized ones, and their names in the output. */
static const GLenum formats[5] = { GL_RGBA, GL_RGB, GL_LUMINANCE_ALPHA, GL_LUMINANCE, GL_ALPHA };
static const char *format_names[5] = { "RGBA", "RGB", "LUMINANCE_ALPHA", "LUMINANCE", "ALPHA" };

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_case(enum weakness taken);
static void close_case(const char *name);
static GLuint make_shader(GLenum type, const char *source);
static GLuint make_program(const char *fragment);
static int extension(const char *name);
static GLuint make_texture(GLenum filter);
static void probe(GLuint texture, float u, float v, float level, float *values);
static int same(const float *values, float red, float green, float blue, float alpha);
static int close_to(const float *values, float red, float green, float blue, float alpha);
static int raised(GLenum expected);
static GLuint make_target(GLenum internal, GLenum format, GLenum type, GLuint *texture);
static void paint(GLuint framebuffer, float red, float green, float blue, float alpha);
static void test_names(void);
static void test_values(void);
static void test_special(void);
static void test_sub_image(void);
static void test_type_errors(void);
static void test_large(void);
static void test_unpack_buffer(void);
static void test_filters(void);
static void test_mipmaps(void);
static void test_framebuffers(void);
static void test_copy_image(void);
static void test_copy_sub_image(void);
static void test_unfiltered(void);
static void test_unsampled(void);

/*
 * Runs each case on a context of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* The names, the values read, and their changes. */
	test_names();
	test_values();
	test_special();
	test_sub_image();
	test_type_errors();
	test_large();
	test_unpack_buffer();

	/* Filters, mipmaps, framebuffers and copies. */
	test_filters();
	test_mipmaps();
	test_framebuffers();
	test_copy_image();
	test_copy_sub_image();

	/* Weaker devices. */
	test_unfiltered();
	test_unsampled();

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Reports the features of a format, taking those a case asks from RGBA32F. */
VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceFormatProperties(
	VkPhysicalDevice physical,
	VkFormat format,
	VkFormatProperties *properties)
{
	static PFN_vkGetPhysicalDeviceFormatProperties next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkGetPhysicalDeviceFormatProperties");

	/* The device's own, then without what the case takes. */
	next(physical, format, properties);
	if (format != VK_FORMAT_R32G32B32A32_SFLOAT)
		return;
	if (weakness == NO_FLOAT_LINEAR)
		properties->optimalTilingFeatures &= ~(VkFormatFeatureFlags)VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	if (weakness == NO_FLOAT_SAMPLING)
		properties->optimalTilingFeatures &= ~(VkFormatFeatureFlags)(VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
									     VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
}

/* Prints a case's line and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* One line, with the word the run's script looks for. */
	if (condition) {
		printf("%s: ok\n", name);
		return;
	}
	printf("%s: FAIL\n", name);
	failures++;
}

/* Finds the Vulkan library's own function of a name. */
static void *
vulkan_next(
	const char *name)
{
	void *found;

	/* The next definition after the program's. */
	found = dlsym(RTLD_NEXT, name);
	if (found == NULL) {
		printf("no %s: FAIL\n", name);
		exit(1);
	}

	/* Succeeded: it. */
	return found;
}

/* Makes a context of a device with or without what a case takes, and the programs and framebuffer the cases use. */
static void
open_case(
	enum weakness taken)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const EGLint surface_attributes[] = { EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE };
	static const char probe_source[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform highp sampler2D picture;\n"
		"uniform vec2 place;\n"
		"uniform float level;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = textureLod(picture, place, level);\n"
		"}\n";
	static const char paint_source[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform vec4 paint;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = paint;\n"
		"}\n";
	EGLConfig config;
	EGLBoolean made;
	EGLint count;
	GLuint texture;

	/* The device as the case wants it. */
	weakness = taken;

	/* The display, a config, a surface and a context. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(display, NULL, NULL);
	count = 0;
	config = NULL;
	if (made == EGL_TRUE)
		made = eglChooseConfig(display, config_attributes, &config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config: FAIL\n");
		exit(1);
	}
	surface = eglCreatePbufferSurface(display, config, surface_attributes);
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	made = EGL_FALSE;
	if (surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT)
		made = eglMakeCurrent(display, surface, surface, context);
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}

	/* The programs. */
	probe_program = make_program(probe_source);
	probe_place = glGetUniformLocation(probe_program, "place");
	probe_level = glGetUniformLocation(probe_program, "level");
	paint_program = make_program(paint_source);
	paint_color = glGetUniformLocation(paint_program, "paint");

	/* The probe's framebuffer. */
	probe_framebuffer = make_target(GL_RGBA32F, GL_RGBA, GL_FLOAT, &texture);
}

/* Destroys the case's context and display after checking that no error is left. */
static void
close_case(
	const char *name)
{
	GLenum error;

	/* Nothing raised that no check took. */
	error = glGetError();
	if (error != GL_NO_ERROR)
		printf("GL error 0x%x left\n", (unsigned)error);
	check(name, error == GL_NO_ERROR);

	/* Everything goes with the context. */
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, context);
	(void)eglDestroySurface(display, surface);
	(void)eglTerminate(display);
	weakness = WHOLE_DEVICE;
}

/* Compiles a shader of a type; the test cannot go on without it. */
static GLuint
make_shader(
	GLenum type,
	const char *source)
{
	GLuint shader;
	GLint compiled;

	/* Compiled. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	compiled = 0;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
	if (compiled == 0) {
		printf("shader: FAIL\n");
		exit(1);
	}

	/* Succeeded: it. */
	return shader;
}

/* Links a program that draws the whole viewport with a fragment shader. */
static GLuint
make_program(
	const char *fragment)
{
	static const char vertex[] =
		"#version 300 es\n"
		"void main() {\n"
		"	vec2 place = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
		"	gl_Position = vec4(place * 2.0 - 1.0, 0.0, 1.0);\n"
		"}\n";
	GLuint program;
	GLuint first;
	GLuint second;
	GLint linked;

	/* The two shaders, linked. */
	first = make_shader(GL_VERTEX_SHADER, vertex);
	second = make_shader(GL_FRAGMENT_SHADER, fragment);
	program = glCreateProgram();
	glAttachShader(program, first);
	glAttachShader(program, second);
	glLinkProgram(program);
	linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (linked == 0) {
		printf("program: FAIL\n");
		exit(1);
	}

	/* Succeeded: it. */
	return program;
}

/* Reports whether the context's extension string has a name. */
static int
extension(
	const char *name)
{
	const char *list;
	const char *found;
	size_t length;

	/* The name as a whole word of the list. */
	list = (const char *)glGetString(GL_EXTENSIONS);
	length = strlen(name);
	for (found = strstr(list, name); found != NULL; found = strstr(found + 1, name)) {
		if ((found == list || found[-1] == ' ') && (found[length] == ' ' || found[length] == '\0'))
			return 1;
	}

	/* Not offered. */
	return 0;
}

/* Makes a texture bound to GL_TEXTURE_2D, clamped, read with a filter (and no mipmaps). */
static GLuint
make_texture(
	GLenum filter)
{
	GLuint texture;

	/* The texture and how it is read. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == GL_NEAREST_MIPMAP_NEAREST ? GL_NEAREST : (GLint)filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	/* Succeeded: it. */
	return texture;
}

/* Reads what a shader sees in a texture at a place and level of detail. */
static void
probe(
	GLuint texture,
	float u,
	float v,
	float level,
	float *values)
{
	GLint framebuffer;
	GLint bound;

	/* Drawn into the probe's one pixel, the bindings put back after. */
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	glBindFramebuffer(GL_FRAMEBUFFER, probe_framebuffer);
	glViewport(0, 0, 1, 1);
	glUseProgram(probe_program);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform2f(probe_place, u, v);
	glUniform1f(probe_level, level);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	values[0] = -7.0f;
	values[1] = -7.0f;
	values[2] = -7.0f;
	values[3] = -7.0f;
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, values);
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)framebuffer);
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
}

/* Reports whether four values are exactly those expected. */
static int
same(
	const float *values,
	float red,
	float green,
	float blue,
	float alpha)
{
	/* Each channel. */
	if (values[0] == red && values[1] == green && values[2] == blue && values[3] == alpha)
		return 1;
	printf("  read %g %g %g %g, expected %g %g %g %g\n", values[0], values[1], values[2], values[3], red, green, blue, alpha);
	return 0;
}

/* Reports whether four values are within a byte's or a half float's rounding of those expected. */
static int
close_to(
	const float *values,
	float red,
	float green,
	float blue,
	float alpha)
{
	/* Each channel within 0.001. */
	if (fabsf(values[0] - red) < 0.001f && fabsf(values[1] - green) < 0.001f &&
	    fabsf(values[2] - blue) < 0.001f && fabsf(values[3] - alpha) < 0.001f)
		return 1;
	printf("  read %g %g %g %g, expected about %g %g %g %g\n", values[0], values[1], values[2], values[3], red, green, blue, alpha);
	return 0;
}

/* Reports whether glGetError gives an error, taking it. */
static int
raised(
	GLenum expected)
{
	GLenum error;

	/* The first error recorded. */
	error = glGetError();
	if (error == expected)
		return 1;
	printf("  error 0x%x, expected 0x%x\n", (unsigned)error, (unsigned)expected);
	return 0;
}

/* Makes a framebuffer object with a 1x1 texture of a format and type attached, and returns it. */
static GLuint
make_target(
	GLenum internal,
	GLenum format,
	GLenum type,
	GLuint *texture)
{
	GLuint framebuffer;
	GLenum status;

	/* The texture, read with nearest filters. */
	*texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, 1, 1, 0, format, type, NULL);

	/* Attached. */
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		printf("target 0x%x incomplete 0x%x: FAIL\n", (unsigned)internal, (unsigned)status);
		failures++;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);

	/* Succeeded: it. */
	return framebuffer;
}

/* Paints a framebuffer with a color, leaving it bound. */
static void
paint(
	GLuint framebuffer,
	float red,
	float green,
	float blue,
	float alpha)
{
	/* The whole of its one pixel. */
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glViewport(0, 0, 1, 1);
	glUseProgram(paint_program);
	glUniform4f(paint_color, red, green, blue, alpha);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* The extensions a device that does everything names. */
static void
test_names(
	void)
{
	/* Each of the six on the whole device. */
	open_case(WHOLE_DEVICE);
	check("names OES_texture_float", extension("GL_OES_texture_float"));
	check("names OES_texture_float_linear", extension("GL_OES_texture_float_linear"));
	check("names OES_texture_half_float", extension("GL_OES_texture_half_float"));
	check("names OES_texture_half_float_linear", extension("GL_OES_texture_half_float_linear"));
	check("names EXT_color_buffer_half_float", extension("GL_EXT_color_buffer_half_float"));
	check("names EXT_float_blend", extension("GL_EXT_float_blend"));
	close_case("names: no error left");
}

/* Each unsized format with float and half float texels reads as OpenGL ES's channels say. */
static void
test_values(
	void)
{
	static const float floats[5][4] = {
		{ 2.5f, -3.25f, 1000.0f, 0.5f },
		{ 2.5f, -3.25f, 1000.0f, 0.0f },
		{ 2.5f, 0.5f, 0.0f, 0.0f },
		{ -3.25f, 0.0f, 0.0f, 0.0f },
		{ 1000.0f, 0.0f, 0.0f, 0.0f }
	};
	static const unsigned short halves[5][4] = {
		{ HALF_2_5, HALF_M3_25, HALF_1000, HALF_0_5 },
		{ HALF_2_5, HALF_M3_25, HALF_1000, 0U },
		{ HALF_2_5, HALF_0_5, 0U, 0U },
		{ HALF_M3_25, 0U, 0U, 0U },
		{ HALF_1000, 0U, 0U, 0U }
	};
	static const float expected[5][4] = {
		{ 2.5f, -3.25f, 1000.0f, 0.5f },
		{ 2.5f, -3.25f, 1000.0f, 1.0f },
		{ 2.5f, 2.5f, 2.5f, 0.5f },
		{ -3.25f, -3.25f, -3.25f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 1000.0f }
	};
	char name[96];
	float values[4];
	GLuint texture;
	unsigned index;
	int good;

	/* Each format, with floats and with halves. */
	open_case(WHOLE_DEVICE);
	for (index = 0U; index < 5U; index++) {
		texture = make_texture(GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, (GLint)formats[index], 1, 1, 0, formats[index], GL_FLOAT, floats[index]);
		probe(texture, 0.5f, 0.5f, 0.0f, values);
		good = same(values, expected[index][0], expected[index][1], expected[index][2], expected[index][3]);
		snprintf(name, sizeof(name), "values %s float", format_names[index]);
		check(name, good);

		/* The same from halves. */
		texture = make_texture(GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, (GLint)formats[index], 1, 1, 0, formats[index], GL_HALF_FLOAT_OES, halves[index]);
		probe(texture, 0.5f, 0.5f, 0.0f, values);
		good = same(values, expected[index][0], expected[index][1], expected[index][2], expected[index][3]);
		snprintf(name, sizeof(name), "values %s half", format_names[index]);
		check(name, good);
	}
	close_case("values: no error left");
}

/* NaN, the infinities and values outside [0, 1] are kept, neither clamped nor rounded. */
static void
test_special(
	void)
{
	static const float floats[4] = { NAN, INFINITY, -INFINITY, 1.0e30f };
	static const unsigned short halves[4] = { 0x7E00U, 0x7C00U, 0xFC00U, 0x7BFFU };
	float values[4];
	GLuint texture;
	int good;

	/* Floats. */
	open_case(WHOLE_DEVICE);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, floats);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = isnan(values[0]) && isinf(values[1]) && values[1] > 0.0f && isinf(values[2]) && values[2] < 0.0f && values[3] == 1.0e30f;
	check("special floats are kept", good);

	/* Halves. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = isnan(values[0]) && isinf(values[1]) && values[1] > 0.0f && isinf(values[2]) && values[2] < 0.0f && values[3] == 65504.0f;
	check("special halves are kept", good);
	close_case("special: no error left");
}

/* A sub-image of the level's own format and type changes its texels, every format. */
static void
test_sub_image(
	void)
{
	static const float floats[4] = { 2.5f, -3.25f, 1000.0f, 0.5f };
	static const unsigned short halves[4] = { HALF_2_5, HALF_M3_25, HALF_1000, HALF_0_5 };
	static const float expected[5][4] = {
		{ 2.5f, -3.25f, 1000.0f, 0.5f },
		{ 2.5f, -3.25f, 1000.0f, 1.0f },
		{ 2.5f, 2.5f, 2.5f, -3.25f },
		{ 2.5f, 2.5f, 2.5f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 2.5f }
	};
	char name[96];
	float values[4];
	float untouched[4];
	GLuint texture;
	GLenum type;
	const void *data;
	unsigned index;
	unsigned half;
	int good;

	/* A 2x2 level of zeros, one texel of it changed; LUMINANCE_ALPHA takes the first two values. */
	open_case(WHOLE_DEVICE);
	for (half = 0U; half < 2U; half++) {
		type = GL_FLOAT;
		data = floats;
		if (half != 0U) {
			type = GL_HALF_FLOAT_OES;
			data = halves;
		}
		for (index = 0U; index < 5U; index++) {
			texture = make_texture(GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, (GLint)formats[index], 2, 2, 0, formats[index], type, NULL);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 1, 1, formats[index], type, data);
			probe(texture, 0.75f, 0.75f, 0.0f, values);
			probe(texture, 0.25f, 0.25f, 0.0f, untouched);
			good = same(values, expected[index][0], expected[index][1], expected[index][2], expected[index][3]);
			if (good && formats[index] != GL_RGB && formats[index] != GL_LUMINANCE)
				good = same(untouched, 0.0f, 0.0f, 0.0f, 0.0f);
			snprintf(name, sizeof(name), "sub-image %s %s", format_names[index], half != 0U ? "half" : "float");
			check(name, good);
		}
	}
	close_case("sub-image: no error left");
}

/* Types and formats that do not go with a level are refused and change nothing. */
static void
test_type_errors(
	void)
{
	static const float floats[4] = { 9.0f, 9.0f, 9.0f, 9.0f };
	static const unsigned short halves[4] = { HALF_2_5, HALF_2_5, HALF_2_5, HALF_2_5 };
	static const unsigned char bytes[4] = { 9U, 9U, 9U, 9U };
	float values[4];
	GLuint half_level;
	GLuint float_level;
	GLuint byte_level;
	int good;

	/* A half level takes halves of its own format only. */
	open_case(WHOLE_DEVICE);
	half_level = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, floats);
	check("floats into a half level", raised(GL_INVALID_OPERATION));
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
	check("bytes into a half level", raised(GL_INVALID_OPERATION));
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT, halves);
	check("OpenGL ES 3's half type into a half level", raised(GL_INVALID_OPERATION));
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGB, GL_HALF_FLOAT_OES, halves);
	check("another format into a half level", raised(GL_INVALID_OPERATION));
	probe(half_level, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, 2.5f, 2.5f, 2.5f);
	check("the half level kept its texel", good);

	/* A float level takes no halves. */
	float_level = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, floats);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	check("halves into a float level", raised(GL_INVALID_OPERATION));
	probe(float_level, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 9.0f, 9.0f, 9.0f, 9.0f);
	check("the float level kept its texel", good);

	/* A byte level takes no floats. */
	byte_level = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, floats);
	check("floats into a byte level", raised(GL_INVALID_OPERATION));
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	check("halves into a byte level", raised(GL_INVALID_OPERATION));
	probe(byte_level, 0.5f, 0.5f, 0.0f, values);
	good = close_to(values, 9.0f / 255.0f, 9.0f / 255.0f, 9.0f / 255.0f, 9.0f / 255.0f);
	check("the byte level kept its texel", good);

	/* A level is made only of its own format, with the extension's half type. */
	(void)make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGB, GL_FLOAT, floats);
	check("an unsized format with another", raised(GL_INVALID_OPERATION));
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT, halves);
	check("OpenGL ES 3's half type with an unsized format", raised(GL_INVALID_ENUM));
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	check("the extension's half type with a sized format", raised(GL_INVALID_OPERATION));
	close_case("type errors: no error left");
}

/* A large level, whose texels live on the device, takes changes of its own type. */
static void
test_large(
	void)
{
	static const float floats[4] = { 2.5f, -3.25f, 1000.0f, 0.5f };
	static const unsigned short halves[4] = { HALF_2_5, HALF_M3_25, HALF_1000, HALF_0_5 };
	float values[4];
	float *zeros;
	GLuint texture;
	int good;

	/* Two large levels, sampled once so that their images hold them. */
	open_case(WHOLE_DEVICE);
	zeros = calloc((size_t)LARGE * LARGE * 4U, sizeof(*zeros));
	if (zeros == NULL)
		exit(1);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, LARGE, LARGE, 0, GL_RGBA, GL_FLOAT, zeros);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, floats);
	probe(texture, 0.001f, 0.001f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("a large float level takes a sub-image", good);

	/* A half one. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, LARGE, LARGE, 0, GL_RGBA, GL_HALF_FLOAT_OES, zeros);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	probe(texture, 0.001f, 0.001f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("a large half level takes a sub-image", good);
	free(zeros);
	close_case("large: no error left");
}

/* Halves from a pixel unpack buffer. */
static void
test_unpack_buffer(
	void)
{
	static const unsigned short halves[4] = { HALF_2_5, HALF_M3_25, HALF_1000, HALF_0_5 };
	float values[4];
	GLuint buffer;
	GLuint texture;
	int good;

	/* The texel in the buffer, read at offset 0. */
	open_case(WHOLE_DEVICE);
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
	glBufferData(GL_PIXEL_UNPACK_BUFFER, sizeof(halves), halves, GL_STATIC_DRAW);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, NULL);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("halves from an unpack buffer", good);
	close_case("unpack buffer: no error left");
}

/* A linear filter reads between two texels of every float format on the whole device. */
static void
test_filters(
	void)
{
	static const float floats[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 3.0f, 3.0f, 3.0f, 3.0f };
	static const unsigned short halves[8] = { HALF_1, HALF_1, HALF_1, HALF_1, HALF_3, HALF_3, HALF_3, HALF_3 };
	static const float reds[2] = { 1.0f, 3.0f };
	float values[4];
	GLuint texture;
	int good;

	/* The unsized ones. */
	open_case(WHOLE_DEVICE);
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_FLOAT, floats);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.0f, 2.0f, 2.0f, 2.0f);
	check("linear unsized float", good);
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.0f, 2.0f, 2.0f, 2.0f);
	check("linear unsized half", good);

	/* The sized ones. */
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 2, 1, 0, GL_RGBA, GL_FLOAT, floats);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.0f, 2.0f, 2.0f, 2.0f);
	check("linear RGBA32F", good);
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 2, 1, 0, GL_RED, GL_FLOAT, reds);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.0f, 0.0f, 0.0f, 1.0f);
	check("linear R32F", good);
	close_case("filters: no error left");
}

/* The mipmaps of float textures. */
static void
test_mipmaps(
	void)
{
	static const float floats[16] = {
		1.0f, 1.0f, 1.0f, 1.0f, 2.0f, 2.0f, 2.0f, 2.0f, 3.0f, 3.0f, 3.0f, 3.0f, 6.0f, 6.0f, 6.0f, 6.0f
	};
	static const unsigned short halves[16] = {
		HALF_1, HALF_1, HALF_1, HALF_1, HALF_2, HALF_2, HALF_2, HALF_2,
		HALF_3, HALF_3, HALF_3, HALF_3, HALF_6, HALF_6, HALF_6, HALF_6
	};
	static const float luminances[4] = { 1.0f, 2.0f, 3.0f, 6.0f };
	float values[4];
	GLuint texture;
	int good;

	/* The mean of 1, 2, 3 and 6 is 3 at level 1. */
	open_case(WHOLE_DEVICE);
	texture = make_texture(GL_NEAREST_MIPMAP_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_FLOAT, floats);
	glGenerateMipmap(GL_TEXTURE_2D);
	probe(texture, 0.5f, 0.5f, 1.0f, values);
	good = same(values, 3.0f, 3.0f, 3.0f, 3.0f);
	check("mipmap of floats", good);
	texture = make_texture(GL_NEAREST_MIPMAP_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	glGenerateMipmap(GL_TEXTURE_2D);
	probe(texture, 0.5f, 0.5f, 1.0f, values);
	good = same(values, 3.0f, 3.0f, 3.0f, 3.0f);
	check("mipmap of halves", good);
	texture = make_texture(GL_NEAREST_MIPMAP_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 2, 0, GL_LUMINANCE, GL_FLOAT, luminances);
	glGenerateMipmap(GL_TEXTURE_2D);
	probe(texture, 0.5f, 0.5f, 1.0f, values);
	good = same(values, 3.0f, 3.0f, 3.0f, 1.0f);
	check("mipmap of float luminance", good);
	close_case("mipmaps: no error left");
}

/* Framebuffer objects draw into, blend on and read the RGBA float levels, and no others. */
static void
test_framebuffers(
	void)
{
	static const GLenum types[2] = { GL_FLOAT, GL_HALF_FLOAT_OES };
	char name[96];
	float values[4];
	GLuint framebuffer;
	GLuint texture;
	GLenum status;
	unsigned index;
	unsigned half;
	int good;

	/* Drawn beyond [0, 1] and read back, blended, and then sampled. */
	open_case(WHOLE_DEVICE);
	for (half = 0U; half < 2U; half++) {
		framebuffer = make_target(GL_RGBA, GL_RGBA, types[half], &texture);
		paint(framebuffer, 2.0f, -1.0f, 100.0f, 0.25f);
		glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, values);
		good = same(values, 2.0f, -1.0f, 100.0f, 0.25f);
		snprintf(name, sizeof(name), "drawn and read %s", half != 0U ? "half" : "float");
		check(name, good);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE);
		paint(framebuffer, 1.0f, 2.0f, 4.0f, 0.5f);
		glDisable(GL_BLEND);
		glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, values);
		good = same(values, 3.0f, 1.0f, 104.0f, 0.75f);
		snprintf(name, sizeof(name), "blended %s", half != 0U ? "half" : "float");
		check(name, good);
		glBindFramebuffer(GL_FRAMEBUFFER, 0U);
		probe(texture, 0.5f, 0.5f, 0.0f, values);
		good = same(values, 3.0f, 1.0f, 104.0f, 0.75f);
		snprintf(name, sizeof(name), "sampled after drawing %s", half != 0U ? "half" : "float");
		check(name, good);
	}

	/* The other formats are not attachable. */
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	for (half = 0U; half < 2U; half++) {
		for (index = 1U; index < 5U; index++) {
			texture = make_texture(GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, (GLint)formats[index], 1, 1, 0, formats[index], types[half], NULL);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
			status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
			snprintf(name, sizeof(name), "%s %s is not drawn into", format_names[index], half != 0U ? "half" : "float");
			check(name, status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	close_case("framebuffers: no error left");
}

/* glCopyTexImage2D of an unsized format keeps a float framebuffer's precision. */
static void
test_copy_image(
	void)
{
	static const float floats[4] = { 7.0f, 7.0f, 7.0f, 7.0f };
	static const unsigned short halves[4] = { HALF_6, HALF_6, HALF_6, HALF_6 };
	static const float expected[5][4] = {
		{ 2.5f, -3.25f, 1000.0f, 0.5f },
		{ 2.5f, -3.25f, 1000.0f, 1.0f },
		{ 2.5f, 2.5f, 2.5f, 0.5f },
		{ 2.5f, 2.5f, 2.5f, 1.0f },
		{ 0.0f, 0.0f, 0.0f, 0.5f }
	};
	static const GLenum sources[2] = { GL_RGBA16F, GL_RGBA32F };
	char name[96];
	float values[4];
	GLuint framebuffers[2];
	GLuint bytes;
	GLuint texture;
	GLuint other;
	unsigned source;
	unsigned index;
	int good;

	/* A 16-bit and a 32-bit float source, and a byte one. */
	open_case(WHOLE_DEVICE);
	for (source = 0U; source < 2U; source++) {
		framebuffers[source] = make_target(sources[source], GL_RGBA, GL_FLOAT, &other);
		paint(framebuffers[source], 2.5f, -3.25f, 1000.0f, 0.5f);
	}
	bytes = make_target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, &other);
	paint(bytes, 0.2f, 0.4f, 0.6f, 0.8f);

	/* Every unsized format from each float source: the values kept, and a level of the source's type. */
	for (source = 0U; source < 2U; source++) {
		for (index = 0U; index < 5U; index++) {
			texture = make_texture(GL_NEAREST);
			glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[source]);
			glCopyTexImage2D(GL_TEXTURE_2D, 0, formats[index], 0, 0, 1, 1, 0);
			glBindFramebuffer(GL_FRAMEBUFFER, 0U);
			probe(texture, 0.5f, 0.5f, 0.0f, values);
			good = same(values, expected[index][0], expected[index][1], expected[index][2], expected[index][3]);
			snprintf(name, sizeof(name), "copy %s from %s", format_names[index], source != 0U ? "32F" : "16F");
			check(name, good);
		}

		/* The level of the last copy was made with the source's type: the other is refused. */
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_ALPHA, source != 0U ? GL_HALF_FLOAT_OES : GL_FLOAT,
				source != 0U ? (const void *)halves : (const void *)floats);
		check("the copied level takes not the other type", raised(GL_INVALID_OPERATION));
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_ALPHA, source != 0U ? GL_FLOAT : GL_HALF_FLOAT_OES,
				source != 0U ? (const void *)floats : (const void *)halves);
		check("the copied level takes its own type", raised(GL_NO_ERROR));
	}

	/* From bytes the level is bytes. */
	texture = make_texture(GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, bytes);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1, 1, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = close_to(values, 0.2f, 0.4f, 0.6f, 0.8f);
	check("copy from bytes", good);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, floats);
	check("a level copied from bytes is bytes", raised(GL_INVALID_OPERATION));
	close_case("copy image: no error left");
}

/* glCopyTexSubImage2D converts across types. */
static void
test_copy_sub_image(
	void)
{
	float values[4];
	GLuint half_source;
	GLuint float_source;
	GLuint byte_source;
	GLuint texture;
	GLuint other;
	int good;

	/* The three sources. */
	open_case(WHOLE_DEVICE);
	half_source = make_target(GL_RGBA16F, GL_RGBA, GL_FLOAT, &other);
	float_source = make_target(GL_RGBA32F, GL_RGBA, GL_FLOAT, &other);
	byte_source = make_target(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, &other);
	paint(half_source, 2.5f, -3.25f, 1000.0f, 0.5f);
	paint(float_source, 2.5f, -3.25f, 1000.0f, 0.5f);
	paint(byte_source, 0.2f, 0.4f, 0.6f, 0.8f);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);

	/* Into a half level: from 16F (copied on the device) and from 32F. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, NULL);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	glBindFramebuffer(GL_FRAMEBUFFER, half_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("copy 16F into a half level", good);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, float_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("copy 32F into a half level", good);

	/* Into a float level: from 16F and from bytes. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, half_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 1000.0f, 0.5f);
	check("copy 16F into a float level", good);
	glBindFramebuffer(GL_FRAMEBUFFER, byte_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = close_to(values, 0.2f, 0.4f, 0.6f, 0.8f);
	check("copy bytes into a float level", good);

	/* A luminance level takes the red, from floats and from bytes. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 1, 1, 0, GL_LUMINANCE, GL_FLOAT, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, float_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, 2.5f, 2.5f, 1.0f);
	check("copy floats into a float luminance level", good);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 1, 1, 0, GL_LUMINANCE, GL_HALF_FLOAT_OES, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, byte_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = close_to(values, 0.2f, 0.2f, 0.2f, 1.0f);
	check("copy bytes into a half luminance level", good);

	/* Into sized float levels of fewer channels. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, float_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, 0.0f, 0.0f, 1.0f);
	check("copy floats into an R32F level", good);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, 1, 1, 0, GL_RG, GL_FLOAT, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, float_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, -3.25f, 0.0f, 1.0f);
	check("copy floats into an RG16F level", good);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R11F_G11F_B10F, 1, 1, 0, GL_RGB, GL_FLOAT, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, float_source);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	probe(texture, 0.5f, 0.5f, 0.0f, values);

	/* No sign, and blue has five bits of mantissa: 1000 is 992 or 1008. */
	good = values[0] == 2.5f && values[1] == 0.0f && (values[2] == 992.0f || values[2] == 1008.0f) && values[3] == 1.0f;
	check("copy floats into an R11F_G11F_B10F level", good);
	close_case("copy sub-image: no error left");
}

/* A device that samples RGBA32F but does not filter it. */
static void
test_unfiltered(
	void)
{
	static const float floats[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 3.0f, 3.0f, 3.0f, 3.0f };
	static const unsigned short halves[8] = { HALF_1, HALF_1, HALF_1, HALF_1, HALF_3, HALF_3, HALF_3, HALF_3 };
	static const float reds[2] = { 1.0f, 3.0f };
	float values[4];
	GLuint texture;
	int good;

	/* The names without the linear one. */
	open_case(NO_FLOAT_LINEAR);
	check("unfiltered: names OES_texture_float", extension("GL_OES_texture_float"));
	check("unfiltered: names no OES_texture_float_linear", !extension("GL_OES_texture_float_linear"));
	check("unfiltered: names OES_texture_half_float_linear", extension("GL_OES_texture_half_float_linear"));

	/* A linear filter reads a 32-bit float texture as black, a nearest one its texels, halves are filtered. */
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_FLOAT, floats);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 0.0f, 0.0f, 0.0f, 1.0f);
	check("unfiltered: linear unsized float is black", good);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	probe(texture, 0.75f, 0.5f, 0.0f, values);
	good = same(values, 3.0f, 3.0f, 3.0f, 3.0f);
	check("unfiltered: nearest unsized float reads", good);
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 2, 1, 0, GL_RED, GL_FLOAT, reds);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 0.0f, 0.0f, 0.0f, 1.0f);
	check("unfiltered: linear R32F is black", good);
	texture = make_texture(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.0f, 2.0f, 2.0f, 2.0f);
	check("unfiltered: linear half reads", good);

	/* No mipmaps are made of what is not filtered. */
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_FLOAT, NULL);
	glGenerateMipmap(GL_TEXTURE_2D);
	check("unfiltered: no mipmaps of floats", raised(GL_INVALID_OPERATION));
	close_case("unfiltered: no error left");
}

/* A device that does not sample RGBA32F at all. */
static void
test_unsampled(
	void)
{
	static const float floats[4] = { 2.5f, 2.5f, 2.5f, 2.5f };
	static const unsigned short halves[4] = { HALF_2_5, HALF_2_5, HALF_2_5, HALF_2_5 };
	float values[4];
	GLuint texture;
	int good;

	/* No float extensions, floats refused, halves as ever.  The probe draws into a half target here. */
	open_case(NO_FLOAT_SAMPLING);
	check("unsampled: names no OES_texture_float", !extension("GL_OES_texture_float"));
	check("unsampled: names no OES_texture_float_linear", !extension("GL_OES_texture_float_linear"));
	check("unsampled: names OES_texture_half_float", extension("GL_OES_texture_half_float"));
	(void)make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, floats);
	check("unsampled: floats are refused", raised(GL_INVALID_ENUM));
	probe_framebuffer = make_target(GL_RGBA16F, GL_RGBA, GL_FLOAT, &texture);
	texture = make_texture(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_HALF_FLOAT_OES, halves);
	probe(texture, 0.5f, 0.5f, 0.0f, values);
	good = same(values, 2.5f, 2.5f, 2.5f, 2.5f);
	check("unsampled: halves read", good);
	close_case("unsampled: no error left");
}
