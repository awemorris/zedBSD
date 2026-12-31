/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what OpenGL ES's clears leave alone: the channels a colour
 * mask keeps, the stencil bits a stencil mask keeps, the pixels outside the
 * scissor box, and the buffers a clear does not name (OpenGL ES 3.2, 15.2.2
 * and 15.2.3).  It draws into framebuffer objects and a pbuffer over the
 * host's Vulkan (lavapipe) and prints one line a case.  It counts the
 * draws the library records (its own vkCmdDraw passes them on), so that a
 * clear whose masks let everything through records none.
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of every buffer cleared. */
#define SIDE	16

/* The scissor box: from this corner on, both ways. */
#define CORNER	4

/* The colour attachments of the framebuffer objects with several. */
#define BUFFERS	4

/* OpenGL ES 3.2's colour mask of one draw buffer, which the ES 3.0 header does not name. */
extern void GL_APIENTRY glColorMaski(GLuint buffer, GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);

/*
 * A framebuffer object with its renderbuffers: up to four colours, and a
 * depth and stencil one (0: none).
 */
struct buffers {
	GLuint framebuffer;
	GLuint colours[BUFFERS];
	GLuint depth;
	unsigned count;
};

/* A quad over the whole viewport in one colour. */
static const char *const vertex_source =
	"#version 300 es\n"
	"void main()\n"
	"{\n"
	"	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);\n"
	"}\n";
static const char *const fragment_source =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform vec4 colour;\n"
	"layout(location = 0) out vec4 written;\n"
	"void main() { written = colour; }\n";

/* The cases that failed. */
static int failures;

/* The draws the library has recorded since the start. */
static unsigned draws;

/* The program that draws the quad, and its colour's location. */
static GLuint program;
static GLint program_colour;

static void check(const char *name, int condition);
static void open_context(EGLint version, EGLDisplay *display, EGLSurface *surface);
static void close_context(EGLDisplay display, EGLSurface surface);
static GLuint shader_compile(GLenum type, const char *source);
static void program_open(void);
static void buffers_open(struct buffers *buffers, unsigned count, const GLenum *formats, GLenum depth, GLsizei samples);
static void buffers_close(struct buffers *buffers);
static void state_reset(void);
static void colour_mask(unsigned channels);
static void draw_quad(float red, float green, float blue, float alpha);
static int pixel_is(int x, int y, unsigned red, unsigned green, unsigned blue, unsigned alpha);
static int integers_are(GLenum type, const GLuint wanted[4]);
static int stencil_is(unsigned wanted);
static void test_channels(const char *name);
static void test_scissor(void);
static void test_buffers(void);
static void test_clear_buffer(void);
static void test_integers(void);
static void test_formats(void);
static void test_samples(void);
static void test_state(void);
static void test_query(void);
static void test_discard(void);
static void test_stencil(void);
static void test_pbuffer(EGLDisplay display, EGLSurface surface);
static void test_coverage_switch(void);
static void test_draws(EGLDisplay display, EGLSurface surface);

/*
 * Runs every case.
 */
int
main(void)
{
	EGLDisplay display;
	EGLSurface surface;
	GLenum error;

	/* An ES 3 context with a pbuffer, and the program that draws. */
	open_context(3, &display, &surface);
	program_open();

	/* What the colour mask, the scissor box and the draw buffers keep. */
	test_channels("each colour mask of glClear");
	test_scissor();
	test_buffers();
	test_clear_buffer();
	test_integers();
	test_formats();
	test_samples();
	test_coverage_switch();

	/* What a masked clear does not take from or give to the state around it. */
	test_state();
	test_query();
	test_discard();

	/* The stencil mask, and the pbuffer's own images. */
	test_stencil();
	test_pbuffer(display, surface);

	/* Which clears take a draw. */
	test_draws(display, surface);

	/* No case left an error. */
	error = glGetError();
	check("no error", error == GL_NO_ERROR);

	/* An ES 2 context masks its clears too. */
	close_context(display, surface);
	open_context(2, &display, &surface);
	test_channels("each colour mask of glClear in an ES 2 context");
	close_context(display, surface);

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/*
 * Counts a draw the library records, and passes it on to the Vulkan
 * library's: the program's definition is the one the library's call finds.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDraw(
	VkCommandBuffer command,
	uint32_t vertices,
	uint32_t instances,
	uint32_t first_vertex,
	uint32_t first_instance)
{
	static PFN_vkCmdDraw next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = dlsym(RTLD_NEXT, "vkCmdDraw");

	/* One more draw, recorded as asked. */
	draws++;
	next(command, vertices, instances, first_vertex, first_instance);
}

/* Prints a case's result and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* A case that did not hold is counted. */
	if (!condition) {
		failures++;
		printf("%s: FAIL\n", name);
		return;
	}

	/* The case held. */
	printf("%s: PASS\n", name);
}

/* Makes a context of a version current with a pbuffer of the side that has depth and stencil; ends the run when it cannot. */
static void
open_context(
	EGLint version,
	EGLDisplay *display,
	EGLSurface *surface)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_STENCIL_SIZE, 8, EGL_NONE
	};
	static const EGLint surface_attributes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 0, EGL_NONE };
	EGLContext context;
	EGLConfig config;
	EGLBoolean made;
	EGLint count;

	/* The display and a config with every buffer. */
	*display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(*display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(*display, config_attributes, &config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config: FAIL\n");
		exit(1);
	}

	/* The pbuffer and the context, current. */
	context_attributes[1] = version;
	*surface = eglCreatePbufferSurface(*display, config, surface_attributes);
	context = eglCreateContext(*display, config, EGL_NO_CONTEXT, context_attributes);
	made = eglMakeCurrent(*display, *surface, *surface, context);
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}
}

/* Destroys the context, its pbuffer and the display's device, so the validation layer sees what was left of it. */
static void
close_context(
	EGLDisplay display,
	EGLSurface surface)
{
	EGLContext context;

	/* Released from the thread, then destroyed. */
	context = eglGetCurrentContext();
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, context);
	(void)eglDestroySurface(display, surface);
	(void)eglTerminate(display);
}

/* Compiles one shader; ends the run when it does not compile. */
static GLuint
shader_compile(
	GLenum type,
	const char *source)
{
	GLuint shader;
	GLint status;

	/* The source compiled. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	status = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
	if (status != GL_TRUE) {
		printf("a shader: FAIL\n");
		exit(1);
	}

	/* Succeeded: the shader. */
	return shader;
}

/* Makes the program that draws the quad. */
static void
program_open(void)
{
	/* Linked and current. */
	program = glCreateProgram();
	glAttachShader(program, shader_compile(GL_VERTEX_SHADER, vertex_source));
	glAttachShader(program, shader_compile(GL_FRAGMENT_SHADER, fragment_source));
	glLinkProgram(program);
	glUseProgram(program);
	program_colour = glGetUniformLocation(program, "colour");
}

/* Makes a framebuffer object of colour formats (and a depth and stencil format, 0: none) and binds it. */
static void
buffers_open(
	struct buffers *buffers,
	unsigned count,
	const GLenum *formats,
	GLenum depth,
	GLsizei samples)
{
	GLenum draw_buffers[BUFFERS];
	GLenum complete;
	unsigned index;

	/* The object, with each colour drawn into. */
	memset(buffers, 0, sizeof(*buffers));
	buffers->count = count;
	glGenFramebuffers(1, &buffers->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, buffers->framebuffer);
	glGenRenderbuffers((GLsizei)count, buffers->colours);
	for (index = 0U; index < count; index++) {
		glBindRenderbuffer(GL_RENDERBUFFER, buffers->colours[index]);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, formats[index], SIDE, SIDE);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + index, GL_RENDERBUFFER, buffers->colours[index]);
		draw_buffers[index] = GL_COLOR_ATTACHMENT0 + index;
	}
	glDrawBuffers((GLsizei)count, draw_buffers);

	/* The depth and stencil buffer. */
	if (depth != 0U) {
		glGenRenderbuffers(1, &buffers->depth);
		glBindRenderbuffer(GL_RENDERBUFFER, buffers->depth);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, depth, SIDE, SIDE);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, buffers->depth);
	}

	/* Complete, or the run ends. */
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE) {
		printf("a framebuffer: FAIL\n");
		exit(1);
	}
}

/* Lets a framebuffer object and its renderbuffers go. */
static void
buffers_close(
	struct buffers *buffers)
{
	/* The state back first, then the objects. */
	state_reset();
	glDeleteFramebuffers(1, &buffers->framebuffer);
	glDeleteRenderbuffers((GLsizei)buffers->count, buffers->colours);
	glDeleteRenderbuffers(1, &buffers->depth);
}

/* Puts the state the cases change back. */
static void
state_reset(void)
{
	/* The tests, masks and rectangles GL starts with. */
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	glDisable(GL_RASTERIZER_DISCARD);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask(GL_TRUE);
	glStencilMask(~0U);
	glViewport(0, 0, SIDE, SIDE);
}

/* Sets the colour mask from four bits, red first. */
static void
colour_mask(
	unsigned channels)
{
	/* Each bit's channel. */
	glColorMask((GLboolean)(channels & 1U), (GLboolean)((channels >> 1) & 1U), (GLboolean)((channels >> 2) & 1U),
		    (GLboolean)((channels >> 3) & 1U));
}

/* Draws the quad over the viewport in a colour. */
static void
draw_quad(
	float red,
	float green,
	float blue,
	float alpha)
{
	/* One triangle that covers it. */
	glUniform4f(program_colour, red, green, blue, alpha);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* Reports whether a pixel of the read buffer is a colour, each channel within one step. */
static int
pixel_is(
	int x,
	int y,
	unsigned red,
	unsigned green,
	unsigned blue,
	unsigned alpha)
{
	unsigned char pixel[4];
	unsigned wanted[4];
	unsigned channel;

	/* The pixel read back. */
	memset(pixel, 0x77, sizeof(pixel));
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);

	/* Each channel near the wanted one. */
	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (channel = 0U; channel < 4U; channel++) {
		if (pixel[channel] > wanted[channel] + 1U || pixel[channel] + 1U < wanted[channel]) {
			printf("(%d, %d) is %u %u %u %u, wanted %u %u %u %u\n", x, y, pixel[0], pixel[1], pixel[2], pixel[3],
			       red, green, blue, alpha);
			return 0;
		}
	}

	/* Succeeded: the colour. */
	return 1;
}

/* Reports whether the read buffer's far pixel has four integers' bits. */
static int
integers_are(
	GLenum type,
	const GLuint wanted[4])
{
	GLuint pixel[4];
	int differs;

	/* The pixel's bits, as they are kept. */
	memset(pixel, 0x77, sizeof(pixel));
	glReadPixels(SIDE - 1, SIDE - 1, 1, 1, GL_RGBA_INTEGER, type, pixel);
	differs = memcmp(pixel, wanted, sizeof(pixel));
	if (differs != 0) {
		printf("integers %08x %08x %08x %08x, wanted %08x %08x %08x %08x\n", pixel[0], pixel[1], pixel[2], pixel[3],
		       wanted[0], wanted[1], wanted[2], wanted[3]);
		return 0;
	}

	/* Succeeded: the same bits. */
	return 1;
}

/* Reports whether the stencil buffer holds a value everywhere: a quad drawn where it is equal covers the far pixel. */
static int
stencil_is(
	unsigned wanted)
{
	int equal;

	/* Black, then white where the stencil is the value. */
	state_reset();
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_STENCIL_TEST);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glStencilFunc(GL_EQUAL, (GLint)wanted, 0xffU);
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	equal = pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 255U, 255U);
	state_reset();

	/* Succeeded: whether it was drawn. */
	return equal;
}

/* Every colour mask, by glClear over the whole buffer: the channels on take the clear's value, the others keep theirs. */
static void
test_channels(
	const char *name)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	unsigned wanted[4];
	unsigned channels;
	unsigned channel;
	int right;

	/* Each of the sixteen masks over a buffer of one colour. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	right = 1;
	for (channels = 0U; channels < 16U; channels++) {
		colour_mask(15U);
		glClearColor(0.2f, 0.4f, 0.6f, 0.8f);
		glClear(GL_COLOR_BUFFER_BIT);
		colour_mask(channels);
		glClearColor(1.0f, 0.0f, 1.0f, 0.0f);
		glClear(GL_COLOR_BUFFER_BIT);

		/* The old colour with the new one's channels. */
		wanted[0] = 51U;
		wanted[1] = 102U;
		wanted[2] = 153U;
		wanted[3] = 204U;
		for (channel = 0U; channel < 4U; channel++) {
			if ((channels & (1U << channel)) != 0U)
				wanted[channel] = (channel & 1U) != 0U ? 0U : 255U;
		}
		right &= pixel_is(0, 0, wanted[0], wanted[1], wanted[2], wanted[3]);
		right &= pixel_is(SIDE - 1, SIDE - 1, wanted[0], wanted[1], wanted[2], wanted[3]);
	}
	buffers_close(&buffers);
	check(name, right);
}

/* A masked clear changes only the scissor box, whatever the viewport. */
static void
test_scissor(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	int right;

	/* A clear of green and alpha inside the box, with a viewport of one pixel. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	glClearColor(0.2f, 0.4f, 0.6f, 0.8f);
	glClear(GL_COLOR_BUFFER_BIT);
	glViewport(0, 0, 1, 1);
	glEnable(GL_SCISSOR_TEST);
	glScissor(CORNER, CORNER, SIDE, SIDE);
	colour_mask(10U);
	glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* The box's first pixel, its last, and the pixels before it. */
	right = pixel_is(CORNER, CORNER, 51U, 255U, 153U, 0U);
	right &= pixel_is(SIDE - 1, SIDE - 1, 51U, 255U, 153U, 0U);
	right &= pixel_is(CORNER - 1, CORNER, 51U, 102U, 153U, 204U);
	right &= pixel_is(CORNER, CORNER - 1, 51U, 102U, 153U, 204U);
	buffers_close(&buffers);
	check("a masked clear in a scissor box", right);
}

/* One glClear over four colours whose draw buffers have a mask each. */
static void
test_buffers(void)
{
	static const GLenum formats[BUFFERS] = { GL_RGBA8, GL_RGBA8, GL_RGBA8, GL_RGBA8 };
	static const unsigned masks[BUFFERS] = { 15U, 0U, 5U, 8U };
	struct buffers buffers;
	unsigned index;
	int right;

	/* Everything black, then white through each buffer's own mask. */
	buffers_open(&buffers, BUFFERS, formats, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	for (index = 0U; index < BUFFERS; index++) {
		glColorMaski(index, (GLboolean)(masks[index] & 1U), (GLboolean)((masks[index] >> 1) & 1U),
			     (GLboolean)((masks[index] >> 2) & 1U), (GLboolean)((masks[index] >> 3) & 1U));
	}
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* Each buffer has its own channels white. */
	right = 1;
	for (index = 0U; index < BUFFERS; index++) {
		glReadBuffer(GL_COLOR_ATTACHMENT0 + index);
		right &= pixel_is(SIDE - 1, SIDE - 1, (masks[index] & 1U) * 255U, ((masks[index] >> 1) & 1U) * 255U,
				  ((masks[index] >> 2) & 1U) * 255U, ((masks[index] >> 3) & 1U) * 255U);
	}
	buffers_close(&buffers);
	check("a mask of each draw buffer", right);
}

/* glClearBufferfv clears one draw buffer through its mask and leaves the others. */
static void
test_clear_buffer(void)
{
	static const GLenum formats[2] = { GL_RGBA8, GL_RGBA8 };
	static const GLfloat white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct buffers buffers;
	int right;

	/* Red and blue of the second buffer. */
	buffers_open(&buffers, 2U, formats, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	colour_mask(5U);
	glClearBufferfv(GL_COLOR, 1, white);

	/* Only that buffer's. */
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 0U, 0U);
	glReadBuffer(GL_COLOR_ATTACHMENT1);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 255U, 0U);
	buffers_close(&buffers);
	check("glClearBufferfv with a mask", right);
}

/* Integers keep every bit through a masked clear, signed and unsigned, beside a float buffer. */
static void
test_integers(void)
{
	static const GLenum formats[3] = { GL_RGBA8, GL_RGBA32UI, GL_RGBA32I };
	static const GLuint old[4] = { 0x01020304U, 0x11121314U, 0x21222324U, 0x31323334U };
	static const GLuint unsigned_values[4] = { 0xdeadbeefU, 0xffffffffU, 0x7f800001U, 0x80000001U };
	static const GLint signed_values[4] = { -2147483647, -1, 16777217, 5 };
	static const GLuint unsigned_wanted[4] = { 0xdeadbeefU, 0x11121314U, 0x7f800001U, 0x31323334U };
	static const GLuint signed_wanted[4] = { 0x01020304U, 0xffffffffU, 0x21222324U, 5U };
	struct buffers buffers;
	int right;

	/* The old values, whole. */
	buffers_open(&buffers, 3U, formats, 0U, 0);
	glClearBufferuiv(GL_COLOR, 1, old);
	glClearBufferiv(GL_COLOR, 2, (const GLint *)old);

	/* Red and blue of the unsigned one, green and alpha of the signed one. */
	colour_mask(5U);
	glClearBufferuiv(GL_COLOR, 1, unsigned_values);
	colour_mask(10U);
	glClearBufferiv(GL_COLOR, 2, signed_values);

	/* Bit for bit. */
	glReadBuffer(GL_COLOR_ATTACHMENT1);
	right = integers_are(GL_UNSIGNED_INT, unsigned_wanted);
	glReadBuffer(GL_COLOR_ATTACHMENT2);
	right &= integers_are(GL_INT, signed_wanted);
	buffers_close(&buffers);
	check("integers with a mask", right);
}

/* sRGB is encoded as a whole clear's; a format without alpha keeps reading and blending alpha as 1. */
static void
test_formats(void)
{
	static const GLenum srgb = GL_SRGB8_ALPHA8;
	static const GLenum opaque = GL_RGB8;
	struct buffers buffers;
	int right;

	/* Half of red, encoded, beside the old channels. */
	buffers_open(&buffers, 1U, &srgb, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	colour_mask(1U);
	glClearColor(0.5f, 0.5f, 0.5f, 0.5f);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 188U, 0U, 0U, 0U);
	buffers_close(&buffers);
	check("an sRGB buffer with a mask", right);

	/* A clear of alpha 0 into a buffer without alpha: a blend by the destination's alpha sees 1. */
	buffers_open(&buffers, 1U, &opaque, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ONE);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);

	/* And after one through a mask. */
	glDisable(GL_BLEND);
	colour_mask(9U);
	glClearColor(1.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 0U, 255U);
	colour_mask(15U);
	glEnable(GL_BLEND);
	draw_quad(0.0f, 0.0f, 1.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 255U, 255U);
	buffers_close(&buffers);
	check("a buffer without alpha", right);
}

/* Every sample is cleared, whatever the alpha to coverage, in a multisample buffer. */
static void
test_samples(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers samples;
	struct buffers resolved;
	int right;

	/* A masked clear of alpha 0 with alpha to coverage on. */
	buffers_open(&resolved, 1U, &format, 0U, 0);
	buffers_open(&samples, 1U, &format, 0U, 4);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	colour_mask(9U);
	glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* Resolved: red, with alpha 0. */
	state_reset();
	glBindFramebuffer(GL_READ_FRAMEBUFFER, samples.framebuffer);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolved.framebuffer);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, resolved.framebuffer);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 0U);
	buffers_close(&samples);
	buffers_close(&resolved);
	check("a multisample buffer with a mask", right);
}

/* No test, culling or blending touches a masked clear, and the draw after it has the state it had. */
static void
test_state(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	GLint current;
	int right;

	/* Everything that could stop a draw, then a masked clear. */
	buffers_open(&buffers, 1U, &format, GL_DEPTH24_STENCIL8, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClearDepthf(0.75f);
	glClearStencil(3);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_NEVER);
	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_NEVER, 0, 0xffU);
	glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_FRONT_AND_BACK);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ZERO, GL_ZERO);
	colour_mask(5U);
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 255U, 0U);

	/* The depth and the stencil are as they were: a quad at the depth 0.5 passes LESS once the stencil is 3. */
	right &= stencil_is(3U);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	draw_quad(1.0f, 0.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);

	/* The program is still the one in use. */
	current = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &current);
	if ((GLuint)current != program)
		right = 0;
	buffers_close(&buffers);
	check("the state around a masked clear", right);
}

/* A clear is no draw: an occlusion query over it sees no sample, and one over a clear and a draw sees the draw's. */
static void
test_query(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	GLuint queries[2];
	GLuint seen[2];

	/* A masked clear alone. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	glGenQueries(2, queries);
	colour_mask(5U);
	glBeginQuery(GL_ANY_SAMPLES_PASSED, queries[0]);
	glClear(GL_COLOR_BUFFER_BIT);
	glEndQuery(GL_ANY_SAMPLES_PASSED);

	/* A draw, then a masked clear. */
	glBeginQuery(GL_ANY_SAMPLES_PASSED, queries[1]);
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEndQuery(GL_ANY_SAMPLES_PASSED);

	/* What each saw. */
	seen[0] = 9U;
	seen[1] = 9U;
	glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &seen[0]);
	glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &seen[1]);
	glDeleteQueries(2, queries);
	buffers_close(&buffers);
	check("an occlusion query over a masked clear", seen[0] == 0U && seen[1] != 0U);
}

/* GL_RASTERIZER_DISCARD makes every kind of clear do nothing. */
static void
test_discard(void)
{
	static const GLenum format = GL_RGBA8;
	static const GLfloat white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct buffers buffers;
	int right;

	/* glClear and glClearBufferfv, whole and masked. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glEnable(GL_RASTERIZER_DISCARD);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearBufferfv(GL_COLOR, 0, white);
	colour_mask(5U);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearBufferfv(GL_COLOR, 0, white);
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 0U, 0U);
	buffers_close(&buffers);
	check("clears with rasterization discarded", right);
}

/* The front stencil mask keeps bits from glClear, glClearBufferiv and glClearBufferfi. */
static void
test_stencil(void)
{
	static const GLenum format = GL_RGBA8;
	static const GLint all = 0xff;
	struct buffers buffers;
	int right;

	/* The low half of the bits, with the back mask another. */
	buffers_open(&buffers, 1U, &format, GL_DEPTH24_STENCIL8, 0);
	glClearStencil(0);
	glClear(GL_STENCIL_BUFFER_BIT);
	glStencilMaskSeparate(GL_FRONT, 0x0fU);
	glStencilMaskSeparate(GL_BACK, 0xf0U);
	glClearStencil(0xff);
	glClear(GL_STENCIL_BUFFER_BIT);
	right = stencil_is(0x0fU);
	check("glClear with a stencil mask", right);

	/* No bit. */
	glStencilMask(0U);
	glClearStencil(0x55);
	glClear(GL_STENCIL_BUFFER_BIT);
	right = stencil_is(0x0fU);
	check("glClear with every stencil bit masked", right);

	/* glClearBuffer's two, the second with the depth, which the stencil mask does not keep. */
	glStencilMask(0x30U);
	glClearBufferiv(GL_STENCIL, 0, &all);
	right = stencil_is(0x3fU);
	glStencilMask(0x03U);
	glClearBufferfi(GL_DEPTH_STENCIL, 0, 0.25f, 0);
	right &= stencil_is(0x3cU);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_GREATER);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	buffers_close(&buffers);
	check("glClearBuffer with a stencil mask", right);
}

/* A pbuffer's first clear of a frame changes only the buffers it names and its masks let. */
static void
test_pbuffer(
	EGLDisplay display,
	EGLSurface surface)
{
	int right;

	/* Colour, depth and stencil, kept by a pbuffer over eglSwapBuffers. */
	state_reset();
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	glClearColor(0.2f, 0.4f, 0.6f, 0.8f);
	glClearDepthf(0.75f);
	glClearStencil(3);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	(void)eglSwapBuffers(display, surface);

	/* A first clear of the depth alone leaves the colour. */
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_DEPTH_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 51U, 102U, 153U, 204U);
	(void)eglSwapBuffers(display, surface);
	check("a pbuffer's first clear of the depth alone", right);

	/* A first clear of the colour alone leaves the stencil. */
	glClearStencil(9);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 255U, 255U);
	right &= stencil_is(3U);
	(void)eglSwapBuffers(display, surface);
	check("a pbuffer's first clear of the colour alone", right);

	/* A first clear through a mask, in the lower corner that a window's rows turn over. */
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	(void)eglSwapBuffers(display, surface);
	colour_mask(9U);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, CORNER, CORNER);
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 255U, 0U, 0U, 255U);
	right &= pixel_is(0, CORNER, 0U, 0U, 0U, 0U);
	right &= pixel_is(0, SIDE - 1, 0U, 0U, 0U, 0U);
	state_reset();
	check("a pbuffer with a mask", right);
}

/* Alpha to coverage turned on between two draws of otherwise the same state holds for the second one. */
static void
test_coverage_switch(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers samples;
	struct buffers resolved;
	int right;

	/* A red draw of alpha 0 without alpha to coverage, then a green one with it, which covers no sample. */
	buffers_open(&resolved, 1U, &format, 0U, 0);
	buffers_open(&samples, 1U, &format, 0U, 4);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	draw_quad(0.0f, 1.0f, 0.0f, 0.0f);

	/* Resolved: red still. */
	state_reset();
	glBindFramebuffer(GL_READ_FRAMEBUFFER, samples.framebuffer);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolved.framebuffer);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, resolved.framebuffer);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 0U);
	buffers_close(&samples);
	buffers_close(&resolved);
	check("alpha to coverage switched between draws", right);
}

/*
 * A clear records no draw when its masks let everything its buffers have
 * through, and one a masked buffer otherwise.
 */
static void
test_draws(
	EGLDisplay display,
	EGLSurface surface)
{
	static const GLenum formats[2] = { GL_RGBA8, GL_RGBA8 };
	static const GLenum opaque = GL_RGB8;
	static const GLenum red = GL_R8;
	static const GLfloat white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct buffers buffers;
	unsigned before;

	/* The surface's own buffers: at a frame's start, later in it, and in a scissor box. */
	state_reset();
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	(void)eglSwapBuffers(display, surface);
	before = draws;
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, CORNER, CORNER);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	check("no draw for a whole clear of the surface", draws == before);

	/* Framebuffer objects with depth and stencil, by every clear call, and a stencil mask of no bit. */
	buffers_open(&buffers, 2U, formats, GL_DEPTH24_STENCIL8, 0);
	before = draws;
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	glClearBufferfv(GL_COLOR, 1, white);
	glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
	glStencilMask(0U);
	glDepthMask(GL_FALSE);
	glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	check("no draw for a whole clear of a framebuffer object", draws == before);

	/* A masked one: one draw a colour attachment, and one for the stencil. */
	glStencilMask(0x0fU);
	colour_mask(5U);
	before = draws;
	glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	check("a draw for each masked buffer", draws == before + 3U);
	buffers_close(&buffers);

	/* A mask that keeps only channels the format does not have keeps nothing. */
	buffers_open(&buffers, 1U, &opaque, 0U, 0);
	colour_mask(7U);
	before = draws;
	glClear(GL_COLOR_BUFFER_BIT);
	check("no draw for an RGB buffer with every colour channel on", draws == before);
	buffers_close(&buffers);

	/* And of a single channel. */
	buffers_open(&buffers, 1U, &red, 0U, 0);
	colour_mask(1U);
	before = draws;
	glClear(GL_COLOR_BUFFER_BIT);
	check("no draw for a red buffer with red on", draws == before);
	buffers_close(&buffers);
}
