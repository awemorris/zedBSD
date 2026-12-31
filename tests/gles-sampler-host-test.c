/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the context's Vulkan samplers, over the host's Vulkan
 * (lavapipe): draws that change the levels of detail and the anisotropy
 * thousands of times sample the right level every time while the samplers
 * alive stay within the limit, in one frame and in many, with several
 * samplers a draw and on a device that allows few; states that come to the
 * same Vulkan sampler share it.
 *
 * The program's own Vulkan functions stand before the library's: they
 * count the samplers made and alive and the submissions, and they can
 * report a device that allows few samplers.
 */

#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The pbuffer's size: a pixel for each draw. */
#define WIDTH		64
#define HEIGHT		32

/* The draws of a case with one sampler, and with three. */
#define SINGLE_DRAWS	2000
#define TRIPLE_DRAWS	700

/* The side of each texture's level 0, and its levels. */
#define SIDE		64
#define LEVELS		7

/* The most samplers the library keeps, and the limit of the device that allows few. */
#define LIMIT		256U
#define FEW		64U

/* The step between a level's color and the next one's. */
#define LEVEL_STEP	30

/* The cases that failed. */
static int failures;

/* The samplers made, alive and the most alive at once, and the submissions. */
static unsigned samplers_made;
static unsigned samplers_alive;
static unsigned samplers_peak;
static unsigned submissions;

/* The limit a device reports, 0 for its own. */
static unsigned reported_limit;

/* The display, its config, the surface and the context of the case running. */
static EGLDisplay display;
static EGLSurface surface;
static EGLContext context;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_case(void);
static void close_case(void);
static GLuint make_shader(GLenum type, const char *source);
static GLuint make_program(const char *fragment);
static GLuint make_texture(GLenum unit);
static int level_of(int draw, int channel);
static float lod_of(int draw, int channel);
static float anisotropy_of(int draw);
static void draw_single(int finish_every);
static void draw_triple(void);
static int picture_holds(int draws, int channels);
static void test_one_frame(void);
static void test_many_frames(void);
static void test_several(void);
static void test_few(void);
static void test_shared(void);

/*
 * Runs each case on a context of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* One sampler a draw, in one frame and in many. */
	test_one_frame();
	test_many_frames();

	/* Several samplers a draw, on a device with its own limit and on one that allows few. */
	test_several();
	test_few();

	/* States that make the same sampler. */
	test_shared();

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Counts a sampler made. */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSampler(
	VkDevice device,
	const VkSamplerCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkSampler *sampler)
{
	static PFN_vkCreateSampler next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCreateSampler");

	/* A made one is counted, and the most alive remembered. */
	result = next(device, info, allocator, sampler);
	if (result == VK_SUCCESS) {
		samplers_made++;
		samplers_alive++;
		if (samplers_alive > samplers_peak)
			samplers_peak = samplers_alive;
	}

	/* Succeeded: the library's answer. */
	return result;
}

/* Counts a sampler destroyed. */
VKAPI_ATTR void VKAPI_CALL
vkDestroySampler(
	VkDevice device,
	VkSampler sampler,
	const VkAllocationCallbacks *allocator)
{
	static PFN_vkDestroySampler next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkDestroySampler");

	/* The count. */
	if (sampler != VK_NULL_HANDLE)
		samplers_alive--;
	next(device, sampler, allocator);
}

/* Counts a submission. */
VKAPI_ATTR VkResult VKAPI_CALL
vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	static PFN_vkQueueSubmit next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkQueueSubmit");

	/* Succeeded: counted and passed on. */
	submissions++;
	result = next(queue, count, submits, fence);
	return result;
}

/* Reports the device's properties, with fewer samplers allowed when a case asks. */
VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceProperties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceProperties *properties)
{
	static PFN_vkGetPhysicalDeviceProperties next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkGetPhysicalDeviceProperties");

	/* The device's own, then the limit a case reports. */
	next(physical, properties);
	if (reported_limit != 0U)
		properties->limits.maxSamplerAllocationCount = reported_limit;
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

/* Makes a display, a pbuffer and an OpenGL ES 3 context current on it, with the counts cleared. */
static void
open_case(
	void)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const EGLint surface_attributes[] = { EGL_WIDTH, WIDTH, EGL_HEIGHT, HEIGHT, EGL_NONE };
	EGLConfig config;
	EGLBoolean made;
	EGLint count;

	/* The counts of this case. */
	samplers_made = 0U;
	samplers_alive = 0U;
	samplers_peak = 0U;
	submissions = 0U;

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
	glViewport(0, 0, WIDTH, HEIGHT);
}

/* Destroys the case's context and display, and checks that no sampler is left. */
static void
close_case(
	void)
{
	/* Everything goes with the context. */
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, context);
	(void)eglDestroySurface(display, surface);
	(void)eglTerminate(display);
	check("no sampler is left with the context", samplers_alive == 0U);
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

/* Links a program that draws the whole viewport with a fragment shader, and uses it. */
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
	glUseProgram(program);

	/* Succeeded: it. */
	return program;
}

/* Makes a mipmapped texture on a unit, each level one gray that names it. */
static GLuint
make_texture(
	GLenum unit)
{
	static unsigned char texels[SIDE * SIDE * 4];
	GLuint texture;
	int level;
	int side;
	int index;

	/* The texture, sampled from the nearest level. */
	glActiveTexture(GL_TEXTURE0 + unit);
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	/* Each level's gray. */
	side = SIDE;
	for (level = 0; level < LEVELS; level++) {
		for (index = 0; index < side * side; index++) {
			texels[index * 4 + 0] = (unsigned char)(level * LEVEL_STEP);
			texels[index * 4 + 1] = (unsigned char)(level * LEVEL_STEP);
			texels[index * 4 + 2] = (unsigned char)(level * LEVEL_STEP);
			texels[index * 4 + 3] = 255U;
		}
		glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
		side /= 2;
	}

	/* Succeeded: it. */
	return texture;
}

/* Returns the level a draw's texture of a channel is meant to be sampled from (1 to 5). */
static int
level_of(
	int draw,
	int channel)
{
	int level;

	/* Turns over the levels, apart for each channel. */
	level = 1 + (draw + channel) % 5;

	/* Succeeded: the level. */
	return level;
}

/* Returns a draw's level of detail for a channel: within a quarter of its level, never one asked before. */
static float
lod_of(
	int draw,
	int channel)
{
	float offset;

	/* The offset grows with the draw, and apart for each channel. */
	offset = (float)(draw / 5) * 0.001f + (float)channel * 0.0003f - 0.2f;

	/* Succeeded: the level of detail. */
	return (float)level_of(draw, channel) + offset;
}

/* Returns a draw's anisotropy: fractions over the whole range of a device. */
static float
anisotropy_of(
	int draw)
{
	/* A different fraction for each of 150 draws. */
	return 1.0f + (float)(draw % 150) / 10.0f;
}

/* Draws each pixel with one texture whose sampling changes each time, ending the frame every finish_every draws (0: never). */
static void
draw_single(
	int finish_every)
{
	static const char fragment[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform sampler2D first;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = textureLod(first, vec2(0.5), 0.0);\n"
		"}\n";
	float asked;
	float given;
	GLuint program;
	int draw;
	int held;

	/* The program and its texture. */
	program = make_program(fragment);
	(void)make_texture(0U);
	glUniform1i(glGetUniformLocation(program, "first"), 0);
	glEnable(GL_SCISSOR_TEST);

	/* A pixel a draw, its texture's levels of detail and anisotropy set first. */
	held = 1;
	for (draw = 0; draw < SINGLE_DRAWS; draw++) {
		asked = anisotropy_of(draw);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, lod_of(draw, 0));
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, lod_of(draw, 0));
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, asked);

		/* The value read back is the one put in, not the one the sampler takes. */
		given = 0.0f;
		glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &given);
		if (given != asked)
			held = 0;
		glScissor(draw % WIDTH, draw / WIDTH, 1, 1);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		if (finish_every != 0 && draw % finish_every == finish_every - 1)
			glFinish();
	}
	glDisable(GL_SCISSOR_TEST);
	check("the anisotropy read back is the one put in", held);
}

/* Draws pixels with three textures at once, each with a sampling that changes each time. */
static void
draw_triple(
	void)
{
	static const char fragment[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform sampler2D first;\n"
		"uniform sampler2D second;\n"
		"uniform sampler2D third;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = vec4(textureLod(first, vec2(0.5), 0.0).r, textureLod(second, vec2(0.5), 0.0).g,\n"
		"		     textureLod(third, vec2(0.5), 0.0).b, 1.0);\n"
		"}\n";
	static const char *names[3] = { "first", "second", "third" };
	GLuint program;
	int channel;
	int draw;

	/* The program and a texture for each channel. */
	program = make_program(fragment);
	for (channel = 0; channel < 3; channel++) {
		(void)make_texture((GLenum)channel);
		glUniform1i(glGetUniformLocation(program, names[channel]), channel);
	}
	glEnable(GL_SCISSOR_TEST);

	/* A pixel a draw, every texture's levels of detail set first. */
	for (draw = 0; draw < TRIPLE_DRAWS; draw++) {
		for (channel = 0; channel < 3; channel++) {
			glActiveTexture(GL_TEXTURE0 + (GLenum)channel);
			glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, lod_of(draw, channel));
			glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, lod_of(draw, channel));
		}
		glScissor(draw % WIDTH, draw / WIDTH, 1, 1);
		glDrawArrays(GL_TRIANGLES, 0, 3);
	}
	glDisable(GL_SCISSOR_TEST);
}

/* Returns 1 when each drawn pixel holds the gray of the level it was meant to sample, in each of the channels. */
static int
picture_holds(
	int draws,
	int channels)
{
	static unsigned char pixels[WIDTH * HEIGHT * 4];
	const unsigned char *pixel;
	int draw;
	int channel;
	int read;
	int expected;
	int wrong;
	GLenum error;

	/* The whole picture. */
	glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	error = glGetError();
	if (error != GL_NO_ERROR) {
		printf("GL error 0x%x\n", (unsigned)error);
		return 0;
	}

	/* Each draw's pixel; a single sampler's picture shows its level in every channel. */
	wrong = 0;
	for (draw = 0; draw < draws; draw++) {
		pixel = pixels + (size_t)draw * 4U;
		for (channel = 0; channel < channels; channel++) {
			read = pixel[channel];
			expected = level_of(draw, channel) * LEVEL_STEP;
			if (read != expected)
				wrong++;
		}
	}
	if (wrong != 0)
		printf("%d channels of the picture are wrong\n", wrong);

	/* Succeeded: whether every one was right. */
	return wrong == 0;
}

/* Two thousand samplings in one frame. */
static void
test_one_frame(
	void)
{
	int holds;

	/* Drawn without ending the frame. */
	open_case();
	draw_single(0);
	holds = picture_holds(SINGLE_DRAWS, 1);
	printf("one frame: %u samplers made, at most %u alive, %u submissions\n", samplers_made, samplers_peak, submissions);
	check("one frame: every draw sampled its level", holds);
	check("one frame: a sampler was made for every sampling", samplers_made >= SINGLE_DRAWS);
	check("one frame: the samplers alive stayed within the limit", samplers_peak <= LIMIT);
	close_case();
}

/* The same, ending the frame now and then: the samplers of frames done go at once. */
static void
test_many_frames(
	void)
{
	int holds;

	/* Drawn with the frame ended every hundred draws. */
	open_case();
	draw_single(100);
	holds = picture_holds(SINGLE_DRAWS, 1);
	printf("many frames: %u samplers made, at most %u alive, %u submissions\n", samplers_made, samplers_peak, submissions);
	check("many frames: every draw sampled its level", holds);
	check("many frames: the samplers alive stayed within the limit", samplers_peak <= LIMIT);
	close_case();
}

/* Three samplers a draw, over the limit many times. */
static void
test_several(
	void)
{
	int holds;

	/* Drawn in one frame. */
	open_case();
	draw_triple();
	holds = picture_holds(TRIPLE_DRAWS, 3);
	printf("three samplers: %u samplers made, at most %u alive, %u submissions\n", samplers_made, samplers_peak, submissions);
	check("three samplers: every draw sampled its levels", holds);
	check("three samplers: the samplers alive stayed within the limit", samplers_peak <= LIMIT);
	close_case();
}

/* Three samplers a draw on a device that allows few. */
static void
test_few(
	void)
{
	int holds;

	/* Drawn in one frame, on a device that reports a small limit. */
	reported_limit = FEW;
	open_case();
	draw_triple();
	holds = picture_holds(TRIPLE_DRAWS, 3);
	printf("few allowed: %u samplers made, at most %u alive, %u submissions\n", samplers_made, samplers_peak, submissions);
	check("few allowed: every draw sampled its levels", holds);
	check("few allowed: the samplers alive stayed within the device's limit", samplers_peak <= FEW);
	close_case();
	reported_limit = 0U;
}

/* States that come to the same Vulkan sampler share it. */
static void
test_shared(
	void)
{
	static const char fragment[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform sampler2D first;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texture(first, vec2(0.5));\n"
		"}\n";
	unsigned before;
	int draw;

	/* A program and its texture, drawn once. */
	open_case();
	(void)make_program(fragment);
	(void)make_texture(0U);
	glDrawArrays(GL_TRIANGLES, 0, 3);

	/* Anisotropies between the same two steps make one sampler. */
	before = samplers_made;
	for (draw = 0; draw < 100; draw++) {
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 2.0f + (float)draw / 60.0f);
		glDrawArrays(GL_TRIANGLES, 0, 3);
	}
	check("anisotropies of one step share a sampler", samplers_made - before == 1U);

	/* A filter without mipmaps reads no level of detail: changing it makes nothing. */
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 1.0f);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	before = samplers_made;
	for (draw = 0; draw < 100; draw++) {
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, (float)draw * 0.01f);
		glDrawArrays(GL_TRIANGLES, 0, 3);
	}
	check("levels of detail without mipmaps make no sampler", samplers_made == before);
	check("the draws raised no error", glGetError() == GL_NO_ERROR);
	close_case();
}
