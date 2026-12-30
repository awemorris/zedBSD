/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of zedBSD's libEGL and libGLESv2 without a screen: surfaceless
 * displays, rendering into framebuffer objects and reading it back.  It
 * runs on the host's Vulkan (lavapipe) and prints one line a case.
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the framebuffer object the triangle is drawn into. */
#define SIDE	16

/* The threads that draw at once, and how often each draws and reads back. */
#define THREADS	8
#define ROUNDS	200

/*
 * One surfaceless display with its 1x1 pbuffer and context, current on
 * the thread that opened it.
 */
struct session {
	EGLDisplay display;
	EGLContext context;
	EGLSurface surface;
	EGLint version;
};

/*
 * The program and the framebuffer object a session draws a triangle with.
 */
struct scene {
	GLuint program;
	GLint colour;
	GLint position;
	GLuint texture;
	GLuint framebuffer;
};

/*
 * One thread of the threads' case: the key of its display, the number of its
 * draws that read back right.
 */
struct worker {
	pthread_t thread;
	EGLAttrib key;
	int good;
};

/* The vertex shader: the position as it is. */
static const char *const vertex_source =
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";

/* The fragment shader: one colour. */
static const char *const fragment_source =
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragColor = colour; }\n";

/* How many cases failed. */
static int failures;

static void check(const char *name, int condition);
static int session_open(struct session *session, const EGLAttrib *attributes, EGLint version);
static void session_close(struct session *session);
static GLuint shader_compile(GLenum type, const char *source);
static int scene_open(struct scene *scene);
static void scene_close(struct scene *scene);
static int scene_draws(struct scene *scene, const float colour[4]);
static void test_triangle(EGLint version);
static EGLDisplay display_of_key(EGLAttrib key);
static void test_keys(void);
static void test_threads(void);
static void *worker_run(void *argument);
static void test_finish(void);

/*
 * Runs every case and reports whether all passed.
 */
int
main(void)
{
	/* A triangle drawn and read back by an ES 2 and an ES 3 context. */
	test_triangle(2);
	test_triangle(3);

	/* Keys give displays of their own, and unknown attributes none. */
	test_keys();

	/* Threads of different keys draw at once. */
	test_threads();

	/* glFinish submits what is recorded. */
	test_finish();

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

/* Opens a surfaceless display of the given attributes with a context of a version, current on this thread.  Returns 0 or -1. */
static int
session_open(
	struct session *session,
	const EGLAttrib *attributes,
	EGLint version)
{
	static const EGLint pbuffer_attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	EGLint config_attributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
	EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLConfig config;
	EGLBoolean ok;
	EGLint count;

	/* The display, initialized. */
	memset(session, 0, sizeof(*session));
	session->version = version;
	session->display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, attributes);
	if (session->display == EGL_NO_DISPLAY)
		return -1;
	ok = eglInitialize(session->display, NULL, NULL);
	if (ok != EGL_TRUE)
		return -1;

	/* A config of the version asked for, with a pbuffer. */
	if (version == 3)
		config_attributes[3] = EGL_OPENGL_ES3_BIT;
	count = 0;
	ok = eglChooseConfig(session->display, config_attributes, &config, 1, &count);
	if (ok != EGL_TRUE || count != 1)
		return -1;

	/* The 1x1 pbuffer and the context. */
	session->surface = eglCreatePbufferSurface(session->display, config, pbuffer_attributes);
	if (session->surface == EGL_NO_SURFACE)
		return -1;
	context_attributes[1] = version;
	session->context = eglCreateContext(session->display, config, EGL_NO_CONTEXT, context_attributes);
	if (session->context == EGL_NO_CONTEXT)
		return -1;

	/* Current on this thread. */
	ok = eglMakeCurrent(session->display, session->surface, session->surface, session->context);
	if (ok != EGL_TRUE)
		return -1;

	/* Succeeded: the session draws. */
	return 0;
}

/* Releases a session's context and surface and its display's device (the display lives for the process). */
static void
session_close(
	struct session *session)
{
	/* The context is released from the thread before it is destroyed. */
	(void)eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	if (session->context != EGL_NO_CONTEXT)
		(void)eglDestroyContext(session->display, session->context);
	if (session->surface != EGL_NO_SURFACE)
		(void)eglDestroySurface(session->display, session->surface);

	/* The device goes, so the validation layer sees what was left of it. */
	(void)eglTerminate(session->display);
}

/* Compiles one shader of the scene.  Returns the shader, or 0. */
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
	if (status != GL_TRUE)
		return 0U;

	/* Succeeded: the shader. */
	return shader;
}

/* Makes the program and the framebuffer object with a SIDE x SIDE texture.  Returns 0 or -1. */
static int
scene_open(
	struct scene *scene)
{
	GLuint vertex;
	GLuint fragment;
	GLint status;
	GLenum complete;

	/* The program. */
	memset(scene, 0, sizeof(*scene));
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source);
	fragment = shader_compile(GL_FRAGMENT_SHADER, fragment_source);
	if (vertex == 0U || fragment == 0U)
		return -1;
	scene->program = glCreateProgram();
	glAttachShader(scene->program, vertex);
	glAttachShader(scene->program, fragment);
	glLinkProgram(scene->program);
	status = GL_FALSE;
	glGetProgramiv(scene->program, GL_LINK_STATUS, &status);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	if (status != GL_TRUE)
		return -1;
	scene->colour = glGetUniformLocation(scene->program, "colour");
	scene->position = glGetAttribLocation(scene->program, "position");

	/* The texture drawn into. */
	glGenTextures(1, &scene->texture);
	glBindTexture(GL_TEXTURE_2D, scene->texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);

	/* The framebuffer object over it. */
	glGenFramebuffers(1, &scene->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, scene->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene->texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;

	/* Succeeded: the scene can be drawn. */
	return 0;
}

/* Releases a scene's objects. */
static void
scene_close(
	struct scene *scene)
{
	/* Each object of the scene. */
	glDeleteFramebuffers(1, &scene->framebuffer);
	glDeleteTextures(1, &scene->texture);
	glDeleteProgram(scene->program);
}

/* Draws a triangle over the whole framebuffer in a colour and reports whether the middle pixel reads back as it. */
static int
scene_draws(
	struct scene *scene,
	const float colour[4])
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	unsigned char pixel[4];
	unsigned char wanted[4];
	unsigned channel;
	GLenum error;

	/* The triangle over a black clear. */
	glBindFramebuffer(GL_FRAMEBUFFER, scene->framebuffer);
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glUseProgram(scene->program);
	glUniform4fv(scene->colour, 1, colour);
	glVertexAttribPointer((GLuint)scene->position, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray((GLuint)scene->position);
	glDrawArrays(GL_TRIANGLES, 0, 3);

	/* The middle pixel, which the triangle covers. */
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	error = glGetError();
	if (error != GL_NO_ERROR)
		return 0;

	/* Each channel within one step of the colour's. */
	for (channel = 0U; channel < 4U; channel++) {
		wanted[channel] = (unsigned char)(colour[channel] * 255.0f + 0.5f);
		if (pixel[channel] > wanted[channel] + 1 || pixel[channel] + 1 < wanted[channel])
			return 0;
	}

	/* Succeeded: the pixel has the colour. */
	return 1;
}

/* A surfaceless display draws a triangle into a framebuffer object and reads it back. */
static void
test_triangle(
	EGLint version)
{
	static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	struct session session;
	struct scene scene;
	const char *label;
	int status;
	int drawn;

	/* The label of the version. */
	label = "triangle (ES 2 context)";
	if (version == 3)
		label = "triangle (ES 3 context)";

	/* The session and the scene. */
	status = session_open(&session, NULL, version);
	if (status != 0) {
		check(label, 0);
		return;
	}
	status = scene_open(&scene);
	if (status != 0) {
		session_close(&session);
		check(label, 0);
		return;
	}

	/* The triangle. */
	drawn = scene_draws(&scene, green);
	scene_close(&scene);
	session_close(&session);
	check(label, drawn);
}

/* Returns the surfaceless display of a key. */
static EGLDisplay
display_of_key(
	EGLAttrib key)
{
	EGLAttrib attributes[3];
	EGLDisplay display;

	/* The key as the one attribute. */
	attributes[0] = EGL_DISPLAY_KEY_ZEDBSD;
	attributes[1] = key;
	attributes[2] = EGL_NONE;
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, attributes);

	/* Succeeded: the display, or EGL_NO_DISPLAY. */
	return display;
}

/* Keys 1, 2 and 1 give two displays and the first again; key 0 is the one without attributes. */
static void
test_keys(void)
{
	static const EGLAttrib unknown[] = { EGL_WIDTH, 1, EGL_NONE };
	static const EGLint unknown_ext[] = { EGL_WIDTH, 1, EGL_NONE };
	const char *extensions;
	EGLDisplay first;
	EGLDisplay second;
	EGLDisplay again;
	EGLDisplay none;
	EGLDisplay zero;
	EGLDisplay refused;
	EGLint error;
	int listed;

	/* The client extension. */
	extensions = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
	listed = 0;
	if (extensions != NULL && strstr(extensions, "EGL_ZEDBSD_display_key") != NULL)
		listed = 1;
	check("keys: the client extension is listed", listed);

	/* One display a key. */
	first = display_of_key(1);
	second = display_of_key(2);
	again = display_of_key(1);
	check("keys: 1 and 2 are different displays", first != EGL_NO_DISPLAY && second != EGL_NO_DISPLAY && first != second);
	check("keys: 1 twice is the same display", first == again);

	/* Key 0 is the display without attributes. */
	none = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	zero = display_of_key(0);
	check("keys: 0 is the display without a key", none != EGL_NO_DISPLAY && none == zero && none != first);

	/* An unknown attribute is refused, in both spellings. */
	refused = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, unknown);
	error = eglGetError();
	check("keys: an unknown attribute is EGL_BAD_ATTRIBUTE", refused == EGL_NO_DISPLAY && error == EGL_BAD_ATTRIBUTE);
	refused = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, unknown_ext);
	error = eglGetError();
	check("keys: an unknown attribute of the EXT spelling is EGL_BAD_ATTRIBUTE",
	      refused == EGL_NO_DISPLAY && error == EGL_BAD_ATTRIBUTE);
}

/* Eight threads with displays of their own draw and read back at once; every pixel has the thread's colour. */
static void
test_threads(void)
{
	struct worker workers[THREADS];
	unsigned index;
	int started;
	int good;

	/* The threads. */
	started = 0;
	for (index = 0U; index < THREADS; index++) {
		memset(&workers[index], 0, sizeof(workers[index]));
		workers[index].key = (EGLAttrib)(index + 10U);
		if (pthread_create(&workers[index].thread, NULL, worker_run, &workers[index]) != 0)
			break;
		started++;
	}

	/* All of them done, and every draw right. */
	good = 1;
	for (index = 0U; index < (unsigned)started; index++) {
		(void)pthread_join(workers[index].thread, NULL);
		if (workers[index].good != ROUNDS)
			good = 0;
	}
	check("threads: 8 displays draw 200 times at once", started == THREADS && good);
}

/* One thread of the threads' case: its own display, context and scene, drawn and read ROUNDS times. */
static void *
worker_run(
	void *argument)
{
	struct worker *worker;
	struct session session;
	struct scene scene;
	EGLAttrib attributes[3];
	float colour[4];
	int status;
	int round;
	int drawn;

	/* The session of the thread's key. */
	worker = argument;
	attributes[0] = EGL_DISPLAY_KEY_ZEDBSD;
	attributes[1] = worker->key;
	attributes[2] = EGL_NONE;
	status = session_open(&session, attributes, 2);
	if (status != 0)
		return NULL;
	status = scene_open(&scene);
	if (status != 0) {
		session_close(&session);
		return NULL;
	}

	/* A colour that says which thread and which round drew it. */
	for (round = 0; round < ROUNDS; round++) {
		colour[0] = (float)(worker->key % 16) / 15.0f;
		colour[1] = (float)(round % 16) / 15.0f;
		colour[2] = 1.0f - colour[0];
		colour[3] = 1.0f;
		drawn = scene_draws(&scene, colour);
		if (drawn)
			worker->good++;
	}

	/* Succeeded: the count is the answer. */
	scene_close(&scene);
	session_close(&session);
	return NULL;
}

/* A fence made before a draw is signalled after glFinish: the recorded commands were submitted and done. */
static void
test_finish(void)
{
	static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
	struct session session;
	struct scene scene;
	GLsync fence;
	GLint before;
	GLint after;
	GLsizei length;
	int status;

	/* An ES 3 session. */
	status = session_open(&session, NULL, 3);
	if (status != 0) {
		check("finish: a session", 0);
		return;
	}
	status = scene_open(&scene);
	if (status != 0) {
		session_close(&session);
		check("finish: a session", 0);
		return;
	}

	/* A frame with commands recorded and not submitted. */
	glBindFramebuffer(GL_FRAMEBUFFER, scene.framebuffer);
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(red[0], red[1], red[2], red[3]);
	glClear(GL_COLOR_BUFFER_BIT);
	fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	before = 0;
	glGetSynciv(fence, GL_SYNC_STATUS, 1, &length, &before);

	/* glFinish submits them and waits. */
	glFinish();
	after = 0;
	glGetSynciv(fence, GL_SYNC_STATUS, 1, &length, &after);
	check("finish: the recorded commands are submitted and done", before == GL_UNSIGNALED && after == GL_SIGNALED);

	/* The scene is released. */
	glDeleteSync(fence);
	scene_close(&scene);
	session_close(&session);
}
