/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how OpenGL ES takes the values it is given: a scissor box
 * whose far corner is past the largest int, a clear colour outside [0, 1]
 * (OpenGL ES 3.0, 4.2.3), the sample coverage (4.1.3) and the other ways
 * to leave samples out, a destination alpha of a buffer that has none
 * (4.1.7), what a blit writes for that alpha (4.3.3), a clear depth
 * outside [0, 1], the channels a copy of the framebuffer gives a texture
 * of OpenGL ES 2's formats (3.8.5), the list of extensions, which
 * glGetString, glGetStringi and GL_NUM_EXTENSIONS give alike, and
 * GL_EXT_texture_filter_anisotropic's parameter and filtering.  It draws into framebuffer
 * objects and pbuffers over the host's Vulkan (lavapipe) and prints one
 * line a case.
 */

#define EGL_EGLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The sample mask's capability and its call (OpenGL ES 3.1, which the library offers to a context of 3.0 too). */
#ifndef GL_SAMPLE_MASK
#define GL_SAMPLE_MASK	0x8E51
extern void GL_APIENTRY glSampleMaski(GLuint maskNumber, GLbitfield mask);
#endif

/* The side of every buffer. */
#define SIDE	16

/* The side of the striped texture, and how many of its texels one stripe is wide. */
#define STRIPED		64
#define STRIPE		4

/* How many times a stripe's texture repeats up the screen, so a pixel's footprint is long and thin. */
#define STEEP		"16.0"

/* The scissor box's near corner, both ways. */
#define CORNER	4

/* The colour attachments of a framebuffer object. */
#define BUFFERS	2

/*
 * A framebuffer object with its renderbuffers: up to two colours, and a
 * depth one (0: none).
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
	"uniform highp float depth;\n"
	"void main()\n"
	"{\n"
	"	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, depth, 1.0);\n"
	"}\n";
static const char *const fragment_source =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform vec4 colour;\n"
	"layout(location = 0) out vec4 written;\n"
	"void main() { written = colour; }\n";

/* A texture read pixel for pixel over the whole viewport. */
static const char *const sampled_vertex_source =
	"#version 300 es\n"
	"out highp vec2 place;\n"
	"void main()\n"
	"{\n"
	"	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);\n"
	"	place = gl_Position.xy * 0.5 + 0.5;\n"
	"}\n";
static const char *const sampled_fragment_source =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform sampler2D picture;\n"
	"in highp vec2 place;\n"
	"layout(location = 0) out vec4 written;\n"
	"void main() { written = texture(picture, place); }\n";

/* A texture repeated far more often up than across. */
static const char *const steep_fragment_source =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform sampler2D picture;\n"
	"in highp vec2 place;\n"
	"layout(location = 0) out vec4 written;\n"
	"void main() { written = texture(picture, place * vec2(1.0, " STEEP ")); }\n";

/* One format of a copy: what a copy of the cleared framebuffer reads as, and a prefilled texel's bytes and what they read as. */
struct copied {
	const char *name;
	GLenum format;
	unsigned wanted[4];
	unsigned char filled[4];
	unsigned bytes;
	unsigned kept[4];
};

/* OpenGL ES 2's five formats, copied from a framebuffer cleared to (64, 255, 191, 128). */
static const struct copied copies[] = {
	{ "LUMINANCE", GL_LUMINANCE, { 64U, 64U, 64U, 255U }, { 32U }, 1U, { 32U, 32U, 32U, 255U } },
	{ "ALPHA", GL_ALPHA, { 0U, 0U, 0U, 128U }, { 32U }, 1U, { 0U, 0U, 0U, 32U } },
	{ "LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, { 64U, 64U, 64U, 128U }, { 32U, 16U }, 2U, { 32U, 32U, 32U, 16U } },
	{ "RGB", GL_RGB, { 64U, 255U, 191U, 255U }, { 32U, 16U, 8U }, 3U, { 32U, 16U, 8U, 255U } },
	{ "RGBA", GL_RGBA, { 64U, 255U, 191U, 128U }, { 32U, 16U, 8U, 4U }, 4U, { 32U, 16U, 8U, 4U } }
};

/* The cases that failed. */
static int failures;

/* The program that draws the quad, and where its colour and its depth are. */
static GLuint program;
static GLint program_colour;
static GLint program_depth;

static void check(const char *name, int condition);
static void open_context(EGLint alpha, EGLDisplay *display, EGLSurface *surface);
static void close_context(EGLDisplay display, EGLSurface surface);
static GLuint shader_compile(GLenum type, const char *source);
static void program_open(void);
static void buffers_open(struct buffers *buffers, unsigned count, const GLenum *formats, GLenum depth, GLsizei samples);
static void buffers_close(struct buffers *buffers);
static void state_reset(void);
static void draw_quad(float red, float green, float blue, float alpha);
static int pixel_is(int x, int y, unsigned red, unsigned green, unsigned blue, unsigned alpha);
static int floats_are(const GLfloat wanted[4]);
static int depth_is(GLfloat depth);
static int samples_resolve(const struct buffers *samples);
static void test_scissor(const char *name);
static void test_scissor_blit(void);
static void test_clear_color(void);
static void test_clear_color_surface(EGLDisplay display, EGLSurface surface);
static void test_coverage(void);
static void test_sample_mask(void);
static void test_clear_depth(void);
static int factors_hold(void);
static void test_destination_alpha(void);
static void test_blit_alpha(void);
static void test_surface_alpha(EGLDisplay display, EGLSurface surface);
static void test_copy_channels(void);
static void test_extension_list(void);
static void test_anisotropy_values(void);
static int anisotropy_is(GLuint sampler, GLfloat wanted);
static int refused(GLenum wanted);
static void test_anisotropy_picture(void);
static void striped_draw(GLfloat anisotropy, unsigned char row[SIDE * 4]);
static int texel_is(const struct buffers *target, GLuint texture, int column, int row, const unsigned wanted[4]);

/*
 * Runs every case.
 */
int
main(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	EGLDisplay display;
	EGLSurface surface;
	GLenum error;

	/* An ES 3 context with a pbuffer that has alpha, and the program that draws. */
	open_context(8, &display, &surface);
	program_open();

	/* The scissor box, in a framebuffer object, in a pbuffer (whose rows go down) and in a blit. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	test_scissor("a scissor box past the largest int in a framebuffer object");
	buffers_close(&buffers);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	test_scissor("a scissor box past the largest int in a pbuffer");
	test_scissor_blit();

	/* The clear values and the sample coverage. */
	test_clear_color();
	test_clear_color_surface(display, surface);
	test_coverage();
	test_sample_mask();
	test_clear_depth();

	/* The destination alpha of a framebuffer object without alpha. */
	test_destination_alpha();
	test_blit_alpha();

	/* The channels copies of a framebuffer into textures give. */
	test_copy_channels();

	/* The three ways to ask for the extensions. */
	test_extension_list();

	/* Anisotropic filtering: its values, then what it draws. */
	test_anisotropy_values();
	test_anisotropy_picture();

	/* No case left an error. */
	error = glGetError();
	check("no error", error == GL_NO_ERROR);
	close_context(display, surface);

	/* A pbuffer of a config without alpha. */
	open_context(0, &display, &surface);
	program_open();
	test_surface_alpha(display, surface);
	error = glGetError();
	check("no error without alpha", error == GL_NO_ERROR);
	close_context(display, surface);

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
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

/* Makes an ES 3 context current with a pbuffer of the side whose config has exactly these alpha bits; ends the run when it cannot. */
static void
open_context(
	EGLint alpha,
	EGLDisplay *display,
	EGLSurface *surface)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_DEPTH_SIZE, 16, EGL_STENCIL_SIZE, 8, EGL_NONE
	};
	static const EGLint surface_attributes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext context;
	EGLConfig configs[16];
	EGLBoolean made;
	EGLint count;
	EGLint index;
	EGLint bits;

	/* The display and its configs with depth and stencil. */
	*display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(*display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(*display, config_attributes, configs, 16, &count);
	if (made != EGL_TRUE)
		count = 0;

	/* The first of them with the alpha bits. */
	for (index = 0; index < count; index++) {
		bits = -1;
		(void)eglGetConfigAttrib(*display, configs[index], EGL_ALPHA_SIZE, &bits);
		if (bits == alpha)
			break;
	}
	if (index >= count) {
		printf("no display or config: FAIL\n");
		exit(1);
	}

	/* The pbuffer and the context, current. */
	*surface = eglCreatePbufferSurface(*display, configs[index], surface_attributes);
	context = eglCreateContext(*display, configs[index], EGL_NO_CONTEXT, context_attributes);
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
	program_depth = glGetUniformLocation(program, "depth");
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
	/* The tests, factors and rectangles GL starts with. */
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_SAMPLE_COVERAGE);
	glSampleCoverage(1.0f, GL_FALSE);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	glBlendFunc(GL_ONE, GL_ZERO);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glViewport(0, 0, SIDE, SIDE);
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

/* Reports whether the last pixel of a float read buffer is exactly these values. */
static int
floats_are(
	const GLfloat wanted[4])
{
	GLfloat pixel[4];
	int same;

	/* The pixel read back. */
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(SIDE - 1, SIDE - 1, 1, 1, GL_RGBA, GL_FLOAT, pixel);
	same = memcmp(pixel, wanted, sizeof(pixel));
	if (same != 0) {
		printf("the floats are %f %f %f %f, wanted %f %f %f %f\n", pixel[0], pixel[1], pixel[2], pixel[3], wanted[0], wanted[1],
		       wanted[2], wanted[3]);
		return 0;
	}

	/* Succeeded: the values. */
	return 1;
}

/* Reports whether the depth buffer holds exactly a depth, with a quad drawn there that passes only where it is equal. */
static int
depth_is(
	GLfloat depth)
{
	int right;

	/* Black, then green where the depth is equal (a depth range of 0 to 1 halves the clip space's z). */
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_EQUAL);
	glUniform1f(program_depth, depth * 2.0f - 1.0f);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	glUniform1f(program_depth, 0.0f);
	glDisable(GL_DEPTH_TEST);
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);

	/* Succeeded: whether it was there. */
	return right;
}

/* Clears, draws and clears through a mask in scissor boxes whose far corner is past the largest int, into the buffer bound. */
static void
test_scissor(
	const char *name)
{
	int right;

	/* A box from the corner on: a clear, a draw and a masked clear each change that part alone. */
	state_reset();
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(CORNER, CORNER, INT_MAX, INT_MAX);
	glClearColor(1.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(CORNER, CORNER, 255U, 0U, 0U, 0U);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 0U);
	right &= pixel_is(CORNER - 1, CORNER, 0U, 0U, 0U, 0U);
	right &= pixel_is(CORNER, CORNER - 1, 0U, 0U, 0U, 0U);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	right &= pixel_is(CORNER, CORNER, 0U, 255U, 0U, 255U);
	right &= pixel_is(CORNER - 1, CORNER - 1, 0U, 0U, 0U, 0U);

	/* A box at the least and one at the largest int hold nothing of the buffer. */
	glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
	glScissor(INT_MIN, INT_MIN, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(0.0f, 0.0f, 1.0f, 1.0f);
	glScissor(INT_MAX, INT_MAX, INT_MAX, INT_MAX);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(0.0f, 0.0f, 1.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	right &= pixel_is(0, 0, 0U, 0U, 0U, 0U);
	state_reset();
	check(name, right);
}

/* Blits inside scissor boxes: one past the largest int, and ones beside the buffer, which let nothing through. */
static void
test_scissor_blit(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers source;
	struct buffers target;
	int right;

	/* A red source and a black target. */
	buffers_open(&source, 1U, &format, 0U, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	buffers_open(&target, 1U, &format, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
	glEnable(GL_SCISSOR_TEST);

	/* Boxes past the buffer's far and near sides, of a rectangle that goes past both. */
	glScissor(SIDE + CORNER, SIDE + CORNER, CORNER, CORNER);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE * 2, SIDE * 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glScissor(-SIDE, -SIDE, CORNER, CORNER);
	glBlitFramebuffer(0, 0, SIDE, SIDE, -SIDE, -SIDE, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
	right = pixel_is(0, 0, 0U, 0U, 0U, 255U);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 0U, 255U);
	check("a blit in a scissor box beside the buffer", right);

	/* From the corner on. */
	glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
	glScissor(CORNER, CORNER, INT_MAX, INT_MAX);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
	right = pixel_is(CORNER, CORNER, 255U, 0U, 0U, 255U);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	right &= pixel_is(CORNER - 1, CORNER, 0U, 0U, 0U, 255U);
	right &= pixel_is(CORNER, CORNER - 1, 0U, 0U, 0U, 255U);
	buffers_close(&source);
	buffers_close(&target);
	check("a blit in a scissor box past the largest int", right);
}

/* A clear colour outside [0, 1] reaches a float buffer as it is, and a normalized one clamped, both from one glClear. */
static void
test_clear_color(void)
{
	static const GLenum formats[2] = { GL_RGBA32F, GL_RGBA8 };
	static const GLenum linear = GL_SRGB8_ALPHA8;
	static const GLenum integers = GL_RGBA8UI;
	static const GLfloat wanted[4] = { 2.0f, -1.5f, 1000.0f, 0.5f };
	static const GLfloat masked[4] = { 2.0f, 4.0f, 1000.0f, 0.5f };
	GLfloat kept[4];
	GLuint words[4];
	struct buffers buffers;
	int same;
	int right;

	/* glGet returns it as it was given. */
	glClearColor(wanted[0], wanted[1], wanted[2], wanted[3]);
	memset(kept, 0, sizeof(kept));
	glGetFloatv(GL_COLOR_CLEAR_VALUE, kept);
	same = memcmp(kept, wanted, sizeof(kept));
	check("the clear colour glGet returns", same == 0);

	/* A float and a normalized buffer in one clear. */
	buffers_open(&buffers, 2U, formats, 0U, 0);
	glClearColor(wanted[0], wanted[1], wanted[2], wanted[3]);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	right = floats_are(wanted);
	glReadBuffer(GL_COLOR_ATTACHMENT1);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 255U, 128U);
	check("a clear colour outside [0, 1]", right);

	/* Green alone, through the mask. */
	glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_FALSE);
	glClearColor(9.0f, 4.0f, 9.0f, 9.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	right = floats_are(masked);
	glReadBuffer(GL_COLOR_ATTACHMENT1);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 255U, 128U);
	buffers_close(&buffers);
	check("a masked clear colour outside [0, 1]", right);

	/* An sRGB buffer is normalized too. */
	buffers_open(&buffers, 1U, &linear, 0U, 0);
	glClearColor(2.0f, -1.0f, 1.0f, 2.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 255U, 255U);
	buffers_close(&buffers);
	check("a clear colour outside [0, 1] of an sRGB buffer", right);

	/* glClear of integers is undefined; it records no error and the values are some that an int holds. */
	buffers_open(&buffers, 1U, &integers, 0U, 0);
	glClearColor(1.0e30f, -1.0e30f, 1.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	memset(words, 0, sizeof(words));
	glReadPixels(0, 0, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, words);
	buffers_close(&buffers);
	check("a clear colour past the largest int of an integer buffer", words[2] == 1U);
}

/* The surface's own colour buffer is normalized: whole at a frame's start and later in it. */
static void
test_clear_color_surface(
	EGLDisplay display,
	EGLSurface surface)
{
	int right;

	/* The frame's first clear, then one in a box. */
	state_reset();
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	(void)eglSwapBuffers(display, surface);
	glClearColor(3.0f, -2.0f, 0.2f, 1.5f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 51U, 255U);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, CORNER, CORNER);
	glClearColor(-3.0f, 2.0f, 0.2f, -1.5f);
	glClear(GL_COLOR_BUFFER_BIT);
	right &= pixel_is(0, 0, 0U, 255U, 51U, 0U);
	state_reset();
	check("a clear colour outside [0, 1] of a pbuffer", right);
}

/* Resolves four-sample buffers into a new one, left bound with its buffers for the caller to read; returns its colour's red byte. */
static int
samples_resolve(
	const struct buffers *samples)
{
	static const GLenum format = GL_RGBA8;
	unsigned char pixel[4];
	struct buffers resolved;

	/* The mean of the samples. */
	buffers_open(&resolved, 1U, &format, 0U, 0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, samples->framebuffer);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, resolved.framebuffer);
	memset(pixel, 0x77, sizeof(pixel));
	glReadPixels(SIDE - 1, SIDE - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	buffers_close(&resolved);
	glBindFramebuffer(GL_FRAMEBUFFER, samples->framebuffer);

	/* Succeeded: the red byte. */
	return pixel[0];
}

/* The sample coverage writes its part of a pixel's samples, of a multisampled buffer's draws alone. */
static void
test_coverage(void)
{
	/*
	 * One coverage: its value, whether it is inverted, and the red a white
	 * draw over black resolves to.
	 */
	static const struct {
		GLfloat value;
		GLboolean invert;
		int red;
	} cases[] = {
		{ 1.0f, GL_FALSE, 255 },
		{ 0.5f, GL_FALSE, 128 },
		{ 0.25f, GL_FALSE, 64 },
		{ 0.25f, GL_TRUE, 191 },
		{ 0.0f, GL_FALSE, 0 },
		{ 0.0f, GL_TRUE, 255 },
		{ 1.0f, GL_TRUE, 0 },
		{ 5.0f, GL_FALSE, 255 },
		{ -5.0f, GL_FALSE, 0 }
	};
	static const GLenum format = GL_RGBA8;
	struct buffers samples;
	GLfloat kept[2];
	unsigned index;
	int red;
	int right;

	/* Each value over four samples. */
	buffers_open(&samples, 1U, &format, 0U, 4);
	right = 1;
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_SAMPLE_COVERAGE);
		glSampleCoverage(cases[index].value, cases[index].invert);
		draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
		state_reset();
		red = samples_resolve(&samples);
		if (red < cases[index].red - 1 || red > cases[index].red + 1) {
			printf("coverage %f invert %d: red is %d, wanted %d\n", cases[index].value, cases[index].invert, red, cases[index].red);
			right = 0;
		}
	}
	check("the sample coverage of a draw", right);

	/* Off, it leaves a draw alone; on, a clear, whole and masked. */
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glSampleCoverage(0.0f, GL_FALSE);
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	red = samples_resolve(&samples);
	right = red == 255;
	glEnable(GL_SAMPLE_COVERAGE);
	glSampleCoverage(0.0f, GL_FALSE);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	state_reset();
	red = samples_resolve(&samples);
	right &= red == 0;
	glEnable(GL_SAMPLE_COVERAGE);
	glSampleCoverage(0.0f, GL_FALSE);
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
	glClear(GL_COLOR_BUFFER_BIT);
	state_reset();
	red = samples_resolve(&samples);
	right &= red == 255;
	buffers_close(&samples);
	check("what the sample coverage leaves alone", right);

	/* A buffer of one sample has no coverage to change. */
	buffers_open(&samples, 1U, &format, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SAMPLE_COVERAGE);
	glSampleCoverage(0.0f, GL_FALSE);
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 255U, 255U, 255U);
	buffers_close(&samples);
	check("the sample coverage of a buffer of one sample", right);

	/* The value is kept clamped. */
	glSampleCoverage(5.0f, GL_FALSE);
	glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &kept[0]);
	glSampleCoverage(-5.0f, GL_FALSE);
	glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &kept[1]);
	glSampleCoverage(1.0f, GL_FALSE);
	check("the sample coverage glGet returns", kept[0] == 1.0f && kept[1] == 0.0f);
}

/* The fragment's alpha and the sample mask leave samples out of a multisampled buffer's draws alone. */
static void
test_sample_mask(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers buffers;
	int red;
	int right;

	/* A buffer of one sample: a draw of alpha 0, then one with every sample masked. */
	buffers_open(&buffers, 1U, &format, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 0U);
	check("the alpha's coverage of a buffer of one sample", right);
	glEnable(GL_SAMPLE_MASK);
	glSampleMaski(0U, 0U);
	draw_quad(0.0f, 1.0f, 0.0f, 1.0f);
	glDisable(GL_SAMPLE_MASK);
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	buffers_close(&buffers);
	check("the sample mask of a buffer of one sample", right);

	/* A pbuffer has one sample too. */
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 0U);
	check("the alpha's coverage of a pbuffer", right);

	/* Four samples: none for an alpha of 0, two of them for a mask of two, all without either. */
	buffers_open(&buffers, 1U, &format, 0U, 4);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	draw_quad(1.0f, 1.0f, 1.0f, 0.0f);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	red = samples_resolve(&buffers);
	right = red == 0;
	glEnable(GL_SAMPLE_MASK);
	glSampleMaski(0U, 5U);
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	glDisable(GL_SAMPLE_MASK);
	glSampleMaski(0U, 0xffffffffU);
	red = samples_resolve(&buffers);
	right &= red >= 127 && red <= 128;
	draw_quad(1.0f, 1.0f, 1.0f, 1.0f);
	red = samples_resolve(&buffers);
	right &= red == 255;
	buffers_close(&buffers);
	check("the alpha's coverage and the sample mask of four samples", right);
}

/* glClearBuffer's depths outside [0, 1] are clamped to it. */
static void
test_clear_depth(void)
{
	static const GLenum depths[2] = { GL_DEPTH24_STENCIL8, GL_DEPTH32F_STENCIL8 };
	static const GLenum format = GL_RGBA8;
	static const GLfloat above = 2.0f;
	static const GLfloat below = -1.0f;
	static const GLfloat between = 0.25f;
	struct buffers buffers;
	unsigned index;
	int right;

	/* A fixed-point and a float depth buffer, by both calls. */
	for (index = 0U; index < 2U; index++) {
		buffers_open(&buffers, 1U, &format, depths[index], 0);
		glClearBufferfv(GL_DEPTH, 0, &above);
		right = depth_is(1.0f);
		glClearBufferfv(GL_DEPTH, 0, &below);
		right &= depth_is(0.0f);
		glClearBufferfi(GL_DEPTH_STENCIL, 0, INFINITY, 0);
		right &= depth_is(1.0f);
		glClearBufferfi(GL_DEPTH_STENCIL, 0, -INFINITY, 0);
		right &= depth_is(0.0f);
		glClearBufferfi(GL_DEPTH_STENCIL, 0, NAN, 0);
		glClearBufferfv(GL_DEPTH, 0, &between);
		if (index == 1U)
			right &= depth_is(between);
		buffers_close(&buffers);
		if (index == 0U) {
			check("glClearBuffer's depth outside [0, 1]", right);
		} else {
			check("glClearBuffer's depth outside [0, 1] of a float buffer", right);
		}
	}
}

/* Reports whether draws into the buffer bound, which has no alpha, blend as if it held an alpha of 1. */
static int
factors_hold(void)
{
	int right;

	/* What is there times its alpha: itself.  The draw's own alpha is not kept. */
	glDisable(GL_BLEND);
	draw_quad(0.0f, 1.0f, 0.0f, 0.0f);
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ZERO);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);

	/* One less the alpha is 0, as the source's factor and as the destination's. */
	glBlendFunc(GL_ONE, GL_ONE_MINUS_DST_ALPHA);
	draw_quad(0.0f, 0.0f, 1.0f, 0.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 255U, 255U);

	/* So is the lesser of the source's alpha and that. */
	glBlendFunc(GL_SRC_ALPHA_SATURATE, GL_ONE);
	draw_quad(1.0f, 1.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 255U, 255U);

	/* The factors of the source are as ever. */
	glBlendFunc(GL_SRC_ALPHA, GL_DST_ALPHA);
	draw_quad(1.0f, 1.0f, 0.0f, 0.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 0U, 255U, 255U);
	glDisable(GL_BLEND);

	/* Succeeded: whether every blend did. */
	return right;
}

/* Blends with the destination's alpha in framebuffer objects without alpha, and beside them in one with it. */
static void
test_destination_alpha(void)
{
	static const GLenum opaque = GL_RGB8;
	static const GLenum formats[2] = { GL_RGB8, GL_RGBA8 };
	static const GLfloat clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	struct buffers buffers;
	GLuint framebuffer;
	GLuint texture;
	GLenum complete;
	int right;

	/* A renderbuffer. */
	buffers_open(&buffers, 1U, &opaque, 0U, 0);
	right = factors_hold();
	buffers_close(&buffers);
	check("the destination alpha of an RGB renderbuffer", right);

	/* A texture given no texels, first blended before anything is drawn or cleared. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, SIDE, SIDE, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	right = complete == GL_FRAMEBUFFER_COMPLETE;
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ZERO);
	draw_quad(1.0f, 0.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	right &= factors_hold();
	state_reset();
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	check("the destination alpha of an RGB texture", right);

	/* A buffer with alpha beside one without keeps its own (the program writes the first alone). */
	buffers_open(&buffers, 2U, formats, 0U, 0);
	glClearBufferfv(GL_COLOR, 0, clear);
	right = factors_hold();
	buffers_close(&buffers);
	buffers_open(&buffers, 1U, &formats[1], 0U, 0);
	draw_quad(0.0f, 1.0f, 0.0f, 0.4f);
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ZERO);
	draw_quad(1.0f, 0.0f, 0.0f, 1.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 102U, 0U, 0U, 102U);
	buffers_close(&buffers);
	check("the destination alpha beside and of an RGBA buffer", right);
}

/* A blit out of a buffer without alpha writes an alpha of 1, inside its rectangle and the scissor box alone. */
static void
test_blit_alpha(void)
{
	static const GLenum opaque = GL_RGB8;
	static const GLenum formats[2] = { GL_RGBA8, GL_RGBA8 };
	struct buffers source;
	struct buffers target;
	int right;

	/* A red source drawn with an alpha of 0, and two empty buffers with alpha. */
	buffers_open(&source, 1U, &opaque, 0U, 0);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	buffers_open(&target, 2U, formats, 0U, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* A mirrored rectangle from the corner on, whatever the colour mask and with the scissor box cutting its top. */
	glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, SIDE, SIDE - CORNER);
	glBlitFramebuffer(0, 0, SIDE, SIDE, SIDE, CORNER, CORNER, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	state_reset();
	glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
	right = pixel_is(CORNER, CORNER, 255U, 0U, 0U, 255U);
	right &= pixel_is(SIDE - 1, SIDE - CORNER - 1, 255U, 0U, 0U, 255U);
	right &= pixel_is(CORNER - 1, CORNER, 0U, 0U, 0U, 0U);
	right &= pixel_is(CORNER, CORNER - 1, 0U, 0U, 0U, 0U);
	right &= pixel_is(CORNER, SIDE - CORNER, 0U, 0U, 0U, 0U);
	glReadBuffer(GL_COLOR_ATTACHMENT1);
	right &= pixel_is(CORNER, CORNER, 255U, 0U, 0U, 255U);
	right &= pixel_is(CORNER - 1, CORNER, 0U, 0U, 0U, 0U);
	check("the alpha a blit of an RGB buffer writes", right);

	/* Drawn after the blit, the target is as ever; a source with alpha gives its own. */
	draw_quad(0.0f, 1.0f, 0.0f, 0.4f);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	right = pixel_is(CORNER, CORNER, 0U, 255U, 0U, 102U);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0U);
	glClear(GL_COLOR_BUFFER_BIT);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0U);
	right &= pixel_is(CORNER, CORNER, 0U, 255U, 0U, 102U);
	check("the alpha a blit of an RGBA buffer writes", right);

	/* Into the pbuffer, whose rows go down. */
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
	glBlitFramebuffer(0, 0, SIDE, CORNER, 0, 0, SIDE, CORNER, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0U);
	right = pixel_is(0, 0, 255U, 0U, 0U, 255U);
	right &= pixel_is(SIDE - 1, CORNER - 1, 255U, 0U, 0U, 255U);
	right &= pixel_is(0, CORNER, 0U, 0U, 0U, 0U);
	right &= pixel_is(0, SIDE - 1, 0U, 0U, 0U, 0U);
	buffers_close(&source);
	buffers_close(&target);
	check("the alpha a blit of an RGB buffer writes into a pbuffer", right);

	/* Four samples resolved. */
	buffers_open(&source, 1U, &opaque, 0U, 4);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	buffers_open(&target, 1U, formats, 0U, 0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, source.framebuffer);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	buffers_close(&source);
	buffers_close(&target);
	check("the alpha a blit of four RGB samples writes", right);
}

/* A pbuffer of a config without alpha reads as opaque and blends as if it held an alpha of 1, whatever is cleared or drawn into it. */
static void
test_surface_alpha(
	EGLDisplay display,
	EGLSurface surface)
{
	static const GLenum format = GL_RGBA8;
	struct buffers target;
	GLint bits;
	int right;

	/* The context has no alpha bits. */
	bits = -1;
	glGetIntegerv(GL_ALPHA_BITS, &bits);
	check("no alpha bits", bits == 0);

	/* A first clear and a later one, of alpha 0, then a draw of it. */
	glClearColor(0.0f, 1.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	right = pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	glClear(GL_COLOR_BUFFER_BIT);
	right &= pixel_is(SIDE - 1, SIDE - 1, 0U, 255U, 0U, 255U);
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	right &= pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	check("the pixels read of a pbuffer without alpha", right);

	/* The destination's alpha after a clear of alpha 0, whole and later, and after draws. */
	(void)eglSwapBuffers(display, surface);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ZERO);
	draw_quad(1.0f, 0.0f, 0.0f, 1.0f);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	right &= factors_hold();
	state_reset();
	check("the destination alpha of a pbuffer without alpha", right);

	/* A blit out of it writes an alpha of 1. */
	draw_quad(1.0f, 0.0f, 0.0f, 0.0f);
	buffers_open(&target, 1U, &format, 0U, 0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0U);
	glBlitFramebuffer(0, 0, SIDE, SIDE, 0, 0, SIDE, SIDE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
	right = pixel_is(SIDE - 1, SIDE - 1, 255U, 0U, 0U, 255U);
	buffers_close(&target);
	check("the alpha a blit of a pbuffer without alpha writes", right);
}

/*
 * A copy of the framebuffer into a texture of each of OpenGL ES 2's formats,
 * a whole level (glCopyTexImage2D) and a part of one (glCopyTexSubImage2D),
 * whose texels outside the part stay.
 */
static void
test_copy_channels(void)
{
	static const GLenum format = GL_RGBA8;
	struct buffers source;
	struct buffers target;
	const struct copied *copy;
	unsigned char pixels[4 * 4 * 4];
	GLuint sampled;
	GLuint texture;
	unsigned index;
	unsigned texel;
	int right;

	/* A source of one colour, a target to read textures into, and the program that samples them. */
	buffers_open(&target, 1U, &format, 0U, 0);
	buffers_open(&source, 1U, &format, 0U, 0);
	glClearColor(0.25f, 1.0f, 0.75f, 0.5f);
	glClear(GL_COLOR_BUFFER_BIT);
	sampled = glCreateProgram();
	glAttachShader(sampled, shader_compile(GL_VERTEX_SHADER, sampled_vertex_source));
	glAttachShader(sampled, shader_compile(GL_FRAGMENT_SHADER, sampled_fragment_source));
	glLinkProgram(sampled);
	glUseProgram(sampled);

	/* Each format: a level copied whole, then a level prefilled and copied in its middle. */
	for (index = 0U; index < sizeof(copies) / sizeof(copies[0]); index++) {
		copy = &copies[index];
		glGenTextures(1, &texture);
		glBindTexture(GL_TEXTURE_2D, texture);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

		/* The whole level. */
		glBindFramebuffer(GL_FRAMEBUFFER, source.framebuffer);
		glCopyTexImage2D(GL_TEXTURE_2D, 0, copy->format, 0, 0, 4, 4, 0);
		right = texel_is(&target, texture, 0, 0, copy->wanted);
		right &= texel_is(&target, texture, 3, 3, copy->wanted);
		printf("copyTexImage2D %s\n", copy->name);
		check("the channels of a copied level", right);

		/* A level of known texels, and the middle four of them copied over. */
		for (texel = 0U; texel < 16U; texel++)
			memcpy(pixels + texel * copy->bytes, copy->filled, copy->bytes);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		glTexImage2D(GL_TEXTURE_2D, 0, (GLint)copy->format, 4, 4, 0, copy->format, GL_UNSIGNED_BYTE, pixels);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glBindFramebuffer(GL_FRAMEBUFFER, source.framebuffer);
		glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 0, 0, 2, 2);
		right = texel_is(&target, texture, 1, 1, copy->wanted);
		right &= texel_is(&target, texture, 2, 2, copy->wanted);
		right &= texel_is(&target, texture, 0, 0, copy->kept);
		right &= texel_is(&target, texture, 3, 1, copy->kept);
		printf("copyTexSubImage2D %s\n", copy->name);
		check("the channels of a copied part, and the texels around it", right);
		glDeleteTextures(1, &texture);
	}

	/* The program of the quads back. */
	glUseProgram(program);
	glDeleteProgram(sampled);
	buffers_close(&source);
	buffers_close(&target);
}

/* The extensions glGetString, glGetStringi and GL_NUM_EXTENSIONS give are one list. */
static void
test_extension_list(void)
{
	static const char first[] =
		"GL_OES_element_index_uint GL_OES_texture_npot GL_EXT_texture_format_BGRA8888 GL_EXT_blend_minmax "
		"GL_EXT_color_buffer_float GL_EXT_texture_filter_anisotropic";
	static const char last[] = " GL_ZEDBSD_web_shader";
	const char *listed;
	const char *name;
	char joined[1024];
	size_t length;
	size_t used;
	size_t whole;
	GLint count;
	GLint index;
	GLenum error;
	int differs;
	int same;

	/* The string, and the count of the indexed names. */
	listed = (const char *)glGetString(GL_EXTENSIONS);
	count = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &count);
	check("the extensions' string and count", listed != NULL && count > 0);
	if (listed == NULL)
		return;

	/* The indexed names joined with spaces. */
	used = 0U;
	same = 1;
	for (index = 0; index < count; index++) {
		name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)index);
		if (name == NULL) {
			same = 0;
			break;
		}
		length = strlen(name);
		if (used + length + 2U > sizeof(joined)) {
			same = 0;
			break;
		}
		if (used != 0U) {
			joined[used] = ' ';
			used++;
		}
		memcpy(joined + used, name, length);
		used += length;
	}
	joined[used] = '\0';
	differs = strcmp(joined, listed);
	check("the indexed names are the string's", same && differs == 0);

	/* The names every device has come first (lavapipe draws into float formats and filters anisotropically), a web page's shaders last. */
	whole = strlen(listed);
	differs = strncmp(listed, first, sizeof(first) - 1U);
	check("the list begins with every device's names", differs == 0);
	differs = 1;
	if (whole >= sizeof(last) - 1U)
		differs = strcmp(listed + whole - (sizeof(last) - 1U), last);
	check("the list ends with the web page's shaders", differs == 0);

	/* No name past the count. */
	name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)count);
	error = glGetError();
	check("no name past the count", name == NULL && error == GL_INVALID_VALUE);
}

/* The anisotropy of a texture and of a sampler object: 1 at first, kept as given from 1 up, refused below. */
static void
test_anisotropy_values(void)
{
	GLuint texture;
	GLuint sampler;
	GLfloat largest;
	GLfloat number;
	GLint whole;
	GLint integer;
	int right;
	int none;

	/* The device's most, 16 on lavapipe, as a float and as an integer. */
	largest = 0.0f;
	whole = 0;
	glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &largest);
	glGetIntegerv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &whole);
	check("the largest anisotropy", largest == 16.0f && whole == 16);

	/* A texture: 1 at first. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	number = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	check("a texture's anisotropy is 1 at first", number == 1.0f);

	/* Each of the four calls gives it a value, a fraction kept and one past the device's most kept as well. */
	number = 1.5f;
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, number);
	number = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	right = number == 1.5f;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 4);
	integer = 0;
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer);
	right &= integer == 4;
	number = 8.0f;
	glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	number = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	right &= number == 8.0f;
	integer = 64;
	glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer);
	number = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	right &= number == 64.0f;
	none = refused(GL_NO_ERROR);
	check("a texture takes and gives its anisotropy", right && none);

	/* Below one, and not a number, is refused and leaves the value. */
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 0.5f);
	right = refused(GL_INVALID_VALUE);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, NAN);
	right &= refused(GL_INVALID_VALUE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 0);
	right &= refused(GL_INVALID_VALUE);
	number = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	right &= number == 64.0f;
	check("a texture refuses an anisotropy below one", right);
	glDeleteTextures(1, &texture);

	/* A sampler object: the same four calls. */
	glGenSamplers(1, &sampler);
	right = anisotropy_is(sampler, 1.0f);
	glSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, 2.5f);
	right &= anisotropy_is(sampler, 2.5f);
	glSamplerParameteri(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, 3);
	right &= anisotropy_is(sampler, 3.0f);
	number = 32.0f;
	glSamplerParameterfv(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);
	right &= anisotropy_is(sampler, 32.0f);
	integer = 5;
	glSamplerParameteriv(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer);
	integer = 0;
	glGetSamplerParameteriv(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, &integer);
	right &= integer == 5;
	none = refused(GL_NO_ERROR);
	check("a sampler object takes and gives its anisotropy", right && none);
	glSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, 0.0f);
	right = refused(GL_INVALID_VALUE);
	right &= anisotropy_is(sampler, 5.0f);
	check("a sampler object refuses an anisotropy below one", right);
	glDeleteSamplers(1, &sampler);
}

/* Whether a sampler object's anisotropy reads as a value. */
static int
anisotropy_is(
	GLuint sampler,
	GLfloat wanted)
{
	GLfloat number;

	/* The value read back. */
	number = 0.0f;
	glGetSamplerParameterfv(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, &number);

	/* Succeeded: whether it is the one. */
	return number == wanted;
}

/* Whether the error since the last asking is a given one. */
static int
refused(
	GLenum wanted)
{
	GLenum error;

	/* The first error, cleared by the asking. */
	error = glGetError();

	/* Succeeded: whether it is the one. */
	return error == wanted;
}

/* A striped texture seen along a long, thin footprint reads differently with anisotropic filtering. */
static void
test_anisotropy_picture(void)
{
	static const GLenum format = GL_RGBA8;
	static unsigned char pixels[STRIPED * STRIPED * 4];
	unsigned char plain[SIDE * 4];
	unsigned char filtered[SIDE * 4];
	struct buffers target;
	GLuint texture;
	GLuint steep;
	GLuint vertex;
	GLuint fragment;
	unsigned column;
	unsigned line;
	unsigned texel;
	unsigned char shade;
	int plain_step;
	int filtered_step;
	int differs;

	/* Upright stripes, black and white, with their mipmaps. */
	for (line = 0U; line < STRIPED; line++) {
		for (column = 0U; column < STRIPED; column++) {
			texel = (line * STRIPED + column) * 4U;
			shade = 0U;
			if (column / STRIPE % 2U != 0U)
				shade = 255U;
			pixels[texel] = shade;
			pixels[texel + 1U] = shade;
			pixels[texel + 2U] = shade;
			pixels[texel + 3U] = 255U;
		}
	}
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, STRIPED, STRIPED, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);

	/* The program that repeats it steeply, into a target. */
	vertex = shader_compile(GL_VERTEX_SHADER, sampled_vertex_source);
	fragment = shader_compile(GL_FRAGMENT_SHADER, steep_fragment_source);
	steep = glCreateProgram();
	glAttachShader(steep, vertex);
	glAttachShader(steep, fragment);
	glLinkProgram(steep);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	buffers_open(&target, 1U, &format, 0U, 0);
	state_reset();
	glUseProgram(steep);

	/* Drawn isotropically, then with sixteen samples along the footprint. */
	striped_draw(1.0f, plain);
	striped_draw(16.0f, filtered);
	differs = memcmp(plain, filtered, sizeof(plain));
	check("anisotropic filtering changes the picture", differs != 0);

	/* Isotropic filtering blurs the stripes away; the long footprint keeps neighbouring pixels apart. */
	plain_step = abs((int)plain[4 * 4] - (int)plain[5 * 4]);
	filtered_step = abs((int)filtered[4 * 4] - (int)filtered[5 * 4]);
	printf("a stripe's step: %d isotropic, %d anisotropic\n", plain_step, filtered_step);
	check("anisotropic filtering keeps the stripes", filtered_step > plain_step + 64);

	/* The program of the quads back. */
	glUseProgram(program);
	glDeleteProgram(steep);
	glDeleteTextures(1, &texture);
	buffers_close(&target);
}

/* Draws the bound texture with an anisotropy and reads a row of the target. */
static void
striped_draw(
	GLfloat anisotropy,
	unsigned char row[SIDE * 4])
{
	/* The parameter, the draw, and the row half way up. */
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, anisotropy);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glReadPixels(0, SIDE / 2, SIDE, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
}

/* Whether a texel of a 4 by 4 texture, drawn into the target, is a colour. */
static int
texel_is(
	const struct buffers *target,
	GLuint texture,
	int column,
	int row,
	const unsigned wanted[4])
{
	int passed;

	/* The texture over the whole target, then the middle of the texel's square. */
	glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
	glBindTexture(GL_TEXTURE_2D, texture);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	passed = pixel_is(column * SIDE / 4 + 2, row * SIDE / 4 + 2, wanted[0], wanted[1], wanted[2], wanted[3]);

	/* Succeeded: whether it was. */
	return passed;
}
