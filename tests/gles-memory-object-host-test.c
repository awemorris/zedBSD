/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of zedBSD's libEGL and libGLESv2 without a screen: surfaceless
 * displays, rendering into framebuffer objects and reading it back, and
 * drawing into an image another Vulkan device exported
 * (GL_EXT_memory_object).  It runs on the host's Vulkan (lavapipe) and
 * prints one line a case.
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan.h>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The side of the framebuffer object the triangle is drawn into. */
#define SIDE	16

/* The threads that draw at once, and how often each draws and reads back. */
#define THREADS	8
#define ROUNDS	200

/* The size of the shared image, how often it is drawn over, and how often memory is imported and let go. */
#define SHARED_WIDTH	256
#define SHARED_HEIGHT	128
#define SHARED_ROUNDS	100
#define IMPORTS		1000

/* The most images the barriers watched hand outside. */
#define HANDED_IMAGES	64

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

/*
 * Another Vulkan device of the same driver, which makes an image, exports
 * its memory as a file descriptor, and reads what was drawn into it.
 */
struct exporter {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkImage image;
	VkDeviceMemory memory;
	VkDeviceSize bytes;
	VkBuffer buffer;
	VkDeviceMemory buffer_memory;
	const unsigned char *pixels;
	unsigned char device_uuid[VK_UUID_SIZE];
	unsigned char driver_uuid[VK_UUID_SIZE];
	PFN_vkGetMemoryFdKHR get_fd;
};

/* The shared image in GL: its memory object, its texture and a framebuffer object drawing into it. */
struct target {
	GLuint memory;
	GLuint texture;
	GLuint framebuffer;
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

/* The shaders of a quad that samples a texture over the whole viewport. */
static const char *const sample_vertex_source =
	"attribute vec2 position;\n"
	"varying vec2 place;\n"
	"void main() { place = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const sample_fragment_source =
	"precision mediump float;\n"
	"uniform sampler2D source;\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = texture2D(source, place); }\n";

/* The colours the shared image is drawn in. */
static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
static const float blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
static const float yellow[4] = { 1.0f, 1.0f, 0.0f, 1.0f };

/* How many cases failed. */
static int failures;

/*
 * What the barriers of the libraries do to the images they hand outside
 * (watched by this file's vkCmdPipelineBarrier): the images handed, how
 * often one was taken back with its contents, and how often one handed
 * before was discarded.  Only the thread of the sharing cases writes them.
 */
static VkImage handed[HANDED_IMAGES];
static unsigned handed_count;
static unsigned taken_back;
static unsigned discarded;

/* The loader's vkCmdPipelineBarrier, which this file's passes every call on to. */
static pthread_once_t barrier_once = PTHREAD_ONCE_INIT;
static PFN_vkCmdPipelineBarrier barrier_next;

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
static void test_share(void);
static void test_listed(void);
static void test_identifiers(const struct exporter *exporter);
static void test_draws(struct exporter *exporter, struct session *session, struct scene *scene, struct target *target);
static void test_blits(struct exporter *exporter, struct scene *scene, struct target *target);
static void test_errors(struct exporter *exporter, struct target *target);
static void test_descriptors(struct exporter *exporter, struct scene *scene);
static void test_deleted_first(struct exporter *exporter, struct scene *scene, struct target *target);
static int exporter_open(struct exporter *exporter);
static void exporter_close(struct exporter *exporter);
static uint32_t exporter_type(const struct exporter *exporter, uint32_t bits, VkMemoryPropertyFlags wanted);
static int exporter_fd(const struct exporter *exporter);
static int exporter_read(struct exporter *exporter);
static int exporter_halves(struct exporter *exporter, const float left[4], const float right[4]);
static int exporter_bands(struct exporter *exporter, const float first[4], const float second[4]);
static int pixel_is(const unsigned char *pixel, const float colour[4]);
static int target_open(struct target *target, const struct exporter *exporter);
static void target_close(struct target *target);
static void draw_box(struct scene *scene, GLuint framebuffer, int x, int y, int width, int height, const float colour[4]);
static int error_is(GLenum wanted);
static unsigned descriptors_open(void);
static void barrier_find(void);
static void barrier_watch(const VkImageMemoryBarrier *barrier);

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

	/* Another device's image, drawn into. */
	test_share();

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/*
 * The vkCmdPipelineBarrier the libraries call: watches what happens to the
 * images handed outside, and records the barrier with the loader's.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdPipelineBarrier(
	VkCommandBuffer command,
	VkPipelineStageFlags before,
	VkPipelineStageFlags after,
	VkDependencyFlags dependency,
	uint32_t memory_count,
	const VkMemoryBarrier *memories,
	uint32_t buffer_count,
	const VkBufferMemoryBarrier *buffers,
	uint32_t image_count,
	const VkImageMemoryBarrier *images)
{
	uint32_t index;

	/* The loader's own, found once. */
	(void)pthread_once(&barrier_once, barrier_find);

	/* Each image's barrier seen. */
	for (index = 0U; index < image_count; index++)
		barrier_watch(&images[index]);

	/* Recorded as asked. */
	barrier_next(command, before, after, dependency, memory_count, memories, buffer_count, buffers, image_count, images);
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

/* Another device's image is drawn into through GL_EXT_memory_object, and the other device reads it. */
static void
test_share(void)
{
	struct exporter exporter;
	struct session session;
	struct scene scene;
	struct target target;
	int status;

	/* The other device, then an ES 3 session with the triangle's scene. */
	status = exporter_open(&exporter);
	if (status != 0) {
		check("share: the exporting device", 0);
		return;
	}
	status = session_open(&session, NULL, 3);
	if (status == 0)
		status = scene_open(&scene);
	if (status != 0) {
		check("share: a session", 0);
		return;
	}

	/* What the context offers, and whom it names. */
	test_listed();
	test_identifiers(&exporter);

	/* The shared image as a texture, drawn into. */
	status = target_open(&target, &exporter);
	check("share: the other device's image is a framebuffer object's texture", status == 0);
	if (status == 0) {
		test_draws(&exporter, &session, &scene, &target);
		test_blits(&exporter, &scene, &target);
		test_errors(&exporter, &target);
		test_descriptors(&exporter, &scene);
		test_deleted_first(&exporter, &scene, &target);
		target_close(&target);
	}

	/* Everything released, the validation layer seeing what is left. */
	scene_close(&scene);
	session_close(&session);
	exporter_close(&exporter);
}

/* The two extensions are in glGetString's list and in glGetStringi's, which GL_NUM_EXTENSIONS counts. */
static void
test_listed(void)
{
	const char *extensions;
	const char *name;
	GLint count;
	GLint index;
	int memory;
	int descriptor;

	/* The one string. */
	extensions = (const char *)glGetString(GL_EXTENSIONS);
	memory = 0;
	if (extensions != NULL && strstr(extensions, "GL_EXT_memory_object ") != NULL)
		memory = 1;
	descriptor = 0;
	if (extensions != NULL && strstr(extensions, "GL_EXT_memory_object_fd") != NULL)
		descriptor = 1;
	check("share: glGetString lists the extensions", memory && descriptor);

	/* One name each. */
	count = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &count);
	memory = 0;
	descriptor = 0;
	for (index = 0; index < count; index++) {
		name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)index);
		if (name == NULL)
			continue;
		if (strcmp(name, "GL_EXT_memory_object") == 0)
			memory = 1;
		if (strcmp(name, "GL_EXT_memory_object_fd") == 0)
			descriptor = 1;
	}
	check("share: glGetStringi names the extensions", memory && descriptor);
}

/* The device's and the driver's identifiers are those Vulkan gives the exporting device. */
static void
test_identifiers(
	const struct exporter *exporter)
{
	GLubyte device[GL_UUID_SIZE_EXT];
	GLubyte driver[GL_UUID_SIZE_EXT];
	GLint devices;
	int same;
	int error;

	/* One device, named as the exporter's. */
	devices = 0;
	glGetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &devices);
	memset(device, 0, sizeof(device));
	memset(driver, 0, sizeof(driver));
	glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, device);
	glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT, driver);
	error = error_is(GL_NO_ERROR);
	same = 0;
	if (memcmp(device, exporter->device_uuid, VK_UUID_SIZE) == 0 && memcmp(driver, exporter->driver_uuid, VK_UUID_SIZE) == 0)
		same = 1;
	check("share: the identifiers are the exporter's", devices == 1 && error && same);
}

/* Draws, glFinish, glFlush, glReadPixels and a context made current again all reach the other device. */
static void
test_draws(
	struct exporter *exporter,
	struct session *session,
	struct scene *scene,
	struct target *target)
{
	unsigned char pixel[4];
	float left[4];
	float right[4];
	int round;
	int good;
	int status;
	int matches;

	/* Left red, right blue. */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, red);
	draw_box(scene, target->framebuffer, SHARED_WIDTH / 2, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, blue);
	glFinish();
	matches = exporter_halves(exporter, red, blue);
	check("share: left red and right blue reach the other device", matches && error_is(GL_NO_ERROR));

	/* The same image over and over, in other colours. */
	good = 0;
	for (round = 0; round < SHARED_ROUNDS; round++) {
		left[0] = (float)(round % 16) / 15.0f;
		left[1] = 0.0f;
		left[2] = 1.0f - left[0];
		left[3] = 1.0f;
		right[0] = 0.0f;
		right[1] = left[0];
		right[2] = left[2];
		right[3] = 1.0f;
		draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, left);
		draw_box(scene, target->framebuffer, SHARED_WIDTH / 2, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, right);
		glFinish();
		matches = exporter_halves(exporter, left, right);
		if (matches)
			good++;
	}
	check("share: 100 rounds on one image", good == SHARED_ROUNDS && error_is(GL_NO_ERROR));

	/* glFlush submits what writes the image. */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, green);
	glFlush();
	matches = exporter_halves(exporter, green, green);
	check("share: glFlush submits what writes the image", matches);

	/* Also after the context stopped being current in between (which hands the image back without submitting). */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, blue);
	(void)eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglMakeCurrent(session->display, session->surface, session->surface, session->context);
	glFlush();
	matches = exporter_halves(exporter, blue, blue);
	check("share: glFlush submits after a context is made current again", matches && error_is(GL_NO_ERROR));

	/* A context made current again in the same frame keeps what it drew. */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, yellow);
	(void)eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglMakeCurrent(session->display, session->surface, session->surface, session->context);
	draw_box(scene, target->framebuffer, SHARED_WIDTH / 2, 0, SHARED_WIDTH / 2, SHARED_HEIGHT, red);
	glFinish();
	matches = exporter_halves(exporter, yellow, red);
	check("share: a context made current again keeps the frame's drawing", matches && error_is(GL_NO_ERROR));

	/* glReadPixels reads what was drawn. */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, blue);
	memset(pixel, 0, sizeof(pixel));
	glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
	glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	status = error_is(GL_NO_ERROR);
	matches = pixel_is(pixel, blue);
	check("share: glReadPixels reads the image back", status && matches);

	/* The image keeps what was drawn across glFinish, for a reading... */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, green);
	glFinish();
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	status = error_is(GL_NO_ERROR);
	matches = pixel_is(pixel, green);
	check("share: glReadPixels after glFinish reads what was drawn", status && matches);

	/* ...and for a part cleared after it. */
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, red);
	glFinish();
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, SHARED_WIDTH / 2, SHARED_HEIGHT);
	glClearColor(blue[0], blue[1], blue[2], blue[3]);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	glFinish();
	matches = exporter_halves(exporter, blue, red);
	check("share: a part cleared after glFinish leaves the rest", matches && error_is(GL_NO_ERROR));

	/* Once handed out, an image is only ever taken back with its contents. */
	check("share: an image handed out is never discarded again", discarded == 0U && taken_back > 0U);
}

/* A multisample renderbuffer resolved by a blit into the image, straight and upside down. */
static void
test_blits(
	struct exporter *exporter,
	struct scene *scene,
	struct target *target)
{
	GLuint renderbuffer;
	GLuint single;
	GLuint multisampled;
	GLuint resolved;
	int matches;

	/* A four sample renderbuffer with its framebuffer object, the lower half green and the upper yellow. */
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT);
	glGenFramebuffers(1, &multisampled);
	glBindFramebuffer(GL_FRAMEBUFFER, multisampled);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	draw_box(scene, multisampled, 0, 0, SHARED_WIDTH, SHARED_HEIGHT / 2, green);
	draw_box(scene, multisampled, 0, SHARED_HEIGHT / 2, SHARED_WIDTH, SHARED_HEIGHT / 2, yellow);

	/* Resolved straight into the image. */
	glBindFramebuffer(GL_READ_FRAMEBUFFER, multisampled);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
	glBlitFramebuffer(0, 0, SHARED_WIDTH, SHARED_HEIGHT, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glFinish();
	matches = exporter_bands(exporter, green, yellow);
	check("share: a multisample blit reaches the other device", matches && error_is(GL_NO_ERROR));

	/* Upside down, through a single sample renderbuffer (a multisample blit cannot turn over). */
	glGenRenderbuffers(1, &single);
	glBindRenderbuffer(GL_RENDERBUFFER, single);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT);
	glGenFramebuffers(1, &resolved);
	glBindFramebuffer(GL_FRAMEBUFFER, resolved);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, single);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, multisampled);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolved);
	glBlitFramebuffer(0, 0, SHARED_WIDTH, SHARED_HEIGHT, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, resolved);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target->framebuffer);
	glBlitFramebuffer(0, 0, SHARED_WIDTH, SHARED_HEIGHT, 0, SHARED_HEIGHT, SHARED_WIDTH, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glFinish();
	matches = exporter_bands(exporter, yellow, green);
	check("share: an upside down blit reaches the other device", matches && error_is(GL_NO_ERROR));

	/* The renderbuffers and their objects. */
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &multisampled);
	glDeleteFramebuffers(1, &resolved);
	glDeleteRenderbuffers(1, &renderbuffer);
	glDeleteRenderbuffers(1, &single);
}

/* The calls that must fail fail with their errors, and leave a descriptor they did not take open. */
static void
test_errors(
	struct exporter *exporter,
	struct target *target)
{
	static const unsigned char texel[4] = { 0, 0, 0, 0 };
	GLuint memory;
	GLuint texture;
	int fd;
	int second;
	int flags;
	int good;

	/* A descriptor of another kind of handle. */
	glCreateMemoryObjectsEXT(1, &memory);
	fd = exporter_fd(exporter);
	glImportMemoryFdEXT(memory, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT + 1, fd);
	good = error_is(GL_INVALID_ENUM);
	check("errors: another handle type is GL_INVALID_ENUM", good);
	glImportMemoryFdEXT(memory + 100, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
	good = error_is(GL_INVALID_VALUE);
	check("errors: an import into no memory object is GL_INVALID_VALUE", good);

	/* Imported once; a second import fails and its descriptor stays the caller's. */
	glImportMemoryFdEXT(memory, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
	good = error_is(GL_NO_ERROR);
	second = exporter_fd(exporter);
	glImportMemoryFdEXT(memory, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, second);
	good = good && error_is(GL_INVALID_OPERATION);
	flags = fcntl(second, F_GETFD);
	check("errors: a second import is GL_INVALID_OPERATION and keeps the descriptor", good && flags != -1);
	close(second);

	/* The one shape of storage. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexStorageMem2DEXT(GL_TEXTURE_3D, 1, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, memory, 0);
	good = error_is(GL_INVALID_ENUM);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 2, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, memory, 0);
	good = good && error_is(GL_INVALID_VALUE);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGB8, SHARED_WIDTH, SHARED_HEIGHT, memory, 0);
	good = good && error_is(GL_INVALID_ENUM);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, memory, 256);
	good = good && error_is(GL_INVALID_VALUE);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, SHARED_WIDTH * 4, SHARED_HEIGHT * 4, memory, 0);
	good = good && error_is(GL_INVALID_VALUE);
	check("errors: another shape of storage is refused", good);

	/* The CPU writes no texel of a shared image. */
	glBindTexture(GL_TEXTURE_2D, target->texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
	good = error_is(GL_INVALID_OPERATION);
	glGenerateMipmap(GL_TEXTURE_2D);
	good = good && error_is(GL_INVALID_OPERATION);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, memory, 0);
	good = good && error_is(GL_INVALID_OPERATION);
	check("errors: the CPU cannot change a shared image", good);

	/* The objects of the errors. */
	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteTextures(1, &texture);
	glDeleteMemoryObjectsEXT(1, &memory);
	good = glIsMemoryObjectEXT(memory) == GL_FALSE && glIsMemoryObjectEXT(target->memory) == GL_TRUE;
	check("errors: a deleted name is no memory object", good && error_is(GL_NO_ERROR));
}

/* Memory imported and let go a thousand times, with and without a texture, leaves no descriptor open. */
static void
test_descriptors(
	struct exporter *exporter,
	struct scene *scene)
{
	GLuint memory;
	GLuint texture;
	unsigned before;
	unsigned after;
	int round;
	int fd;
	int good;

	/* What is open before (a frame first, for what the driver opens on the first use). */
	draw_box(scene, scene->framebuffer, 0, 0, SIDE, SIDE, red);
	glFinish();
	before = descriptors_open();

	/* Each round imports a new descriptor of the same memory. */
	for (round = 0; round < IMPORTS; round++) {
		glCreateMemoryObjectsEXT(1, &memory);
		fd = exporter_fd(exporter);
		glImportMemoryFdEXT(memory, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
		if ((round & 1) != 0) {
			glGenTextures(1, &texture);
			glBindTexture(GL_TEXTURE_2D, texture);
			glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, memory, 0);
			glDeleteTextures(1, &texture);
		}
		glDeleteMemoryObjectsEXT(1, &memory);
	}

	/* A frame, so the deletions are done. */
	draw_box(scene, scene->framebuffer, 0, 0, SIDE, SIDE, red);
	glFinish();
	after = descriptors_open();
	good = error_is(GL_NO_ERROR);
	printf("descriptors: %u before, %u after\n", before, after);
	check("errors: 1000 imports leave no descriptor open", good && before == after);
}

/* A texture keeps its memory after the memory object is deleted: it is drawn into and sampled. */
static void
test_deleted_first(
	struct exporter *exporter,
	struct scene *scene,
	struct target *target)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint position;
	unsigned char pixel[4];
	int matches;

	/* The memory object goes first. */
	glDeleteMemoryObjectsEXT(1, &target->memory);
	target->memory = 0;
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, yellow);
	glFinish();
	matches = exporter_halves(exporter, yellow, yellow);
	check("share: a texture draws after its memory object is deleted", matches && error_is(GL_NO_ERROR));

	/* A program that samples the shared texture, drawn into the scene's framebuffer object. */
	vertex = shader_compile(GL_VERTEX_SHADER, sample_vertex_source);
	fragment = shader_compile(GL_FRAGMENT_SHADER, sample_fragment_source);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	position = glGetAttribLocation(program, "position");
	draw_box(scene, target->framebuffer, 0, 0, SHARED_WIDTH, SHARED_HEIGHT, green);
	glFinish();
	glBindTexture(GL_TEXTURE_2D, target->texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, scene->framebuffer);
	glViewport(0, 0, SIDE, SIDE);
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "source"), 0);
	glVertexAttribPointer((GLuint)position, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray((GLuint)position);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	matches = pixel_is(pixel, green);
	check("share: the shared texture is sampled", matches && error_is(GL_NO_ERROR));
	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteProgram(program);
}

/* Opens the exporting device with its image of exportable memory and a buffer to read it into.  Returns 0 or -1. */
static int
exporter_open(
	struct exporter *exporter)
{
	static const char *const instance_names[] = {
		VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME
	};
	static const char *const device_names[] = {
		VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME
	};
	VkInstanceCreateInfo instance;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	PFN_vkGetPhysicalDeviceProperties2KHR properties2;
	VkPhysicalDeviceIDProperties identifiers;
	VkPhysicalDeviceProperties2 properties;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo commands;
	VkFenceCreateInfo fence;
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo image;
	VkExportMemoryAllocateInfo export;
	VkMemoryAllocateInfo allocate;
	VkMemoryRequirements requirements;
	VkBufferCreateInfo buffer;
	VkResult result;
	float priority;
	uint32_t count;
	void *mapped;

	/* The instance with the sharing queries. */
	memset(exporter, 0, sizeof(*exporter));
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.enabledExtensionCount = 2U;
	instance.ppEnabledExtensionNames = instance_names;
	result = vkCreateInstance(&instance, NULL, &exporter->instance);
	if (result != VK_SUCCESS)
		return -1;
	count = 1U;
	result = vkEnumeratePhysicalDevices(exporter->instance, &count, &exporter->physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U)
		return -1;

	/* Its identifiers. */
	properties2 = (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(exporter->instance, "vkGetPhysicalDeviceProperties2KHR");
	memset(&identifiers, 0, sizeof(identifiers));
	identifiers.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &identifiers;
	properties2(exporter->physical, &properties);
	memcpy(exporter->device_uuid, identifiers.deviceUUID, VK_UUID_SIZE);
	memcpy(exporter->driver_uuid, identifiers.driverUUID, VK_UUID_SIZE);

	/* A device with one queue (lavapipe's first family draws). */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = exporter->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	device.enabledExtensionCount = 2U;
	device.ppEnabledExtensionNames = device_names;
	result = vkCreateDevice(exporter->physical, &device, NULL, &exporter->device);
	if (result != VK_SUCCESS)
		return -1;
	vkGetDeviceQueue(exporter->device, exporter->family, 0U, &exporter->queue);
	exporter->get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(exporter->device, "vkGetMemoryFdKHR");
	if (exporter->get_fd == NULL)
		return -1;

	/* What records the readback. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = exporter->family;
	result = vkCreateCommandPool(exporter->device, &pool, NULL, &exporter->pool);
	if (result != VK_SUCCESS)
		return -1;
	memset(&commands, 0, sizeof(commands));
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = exporter->pool;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	commands.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(exporter->device, &commands, &exporter->command);
	if (result != VK_SUCCESS)
		return -1;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(exporter->device, &fence, NULL, &exporter->fence);
	if (result != VK_SUCCESS)
		return -1;

	/* The image, its memory exportable and without a dedicated allocation. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.pNext = &external;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = VK_FORMAT_R8G8B8A8_UNORM;
	image.extent.width = SHARED_WIDTH;
	image.extent.height = SHARED_HEIGHT;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
		      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	result = vkCreateImage(exporter->device, &image, NULL, &exporter->image);
	if (result != VK_SUCCESS)
		return -1;
	vkGetImageMemoryRequirements(exporter->device, exporter->image, &requirements);
	memset(&export, 0, sizeof(export));
	export.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	export.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &export;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = exporter_type(exporter, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	result = vkAllocateMemory(exporter->device, &allocate, NULL, &exporter->memory);
	if (result != VK_SUCCESS)
		return -1;
	result = vkBindImageMemory(exporter->device, exporter->image, exporter->memory, 0U);
	if (result != VK_SUCCESS)
		return -1;
	exporter->bytes = requirements.size;

	/* The buffer the image is read into, mapped. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)SHARED_WIDTH * SHARED_HEIGHT * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	result = vkCreateBuffer(exporter->device, &buffer, NULL, &exporter->buffer);
	if (result != VK_SUCCESS)
		return -1;
	vkGetBufferMemoryRequirements(exporter->device, exporter->buffer, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = exporter_type(exporter, requirements.memoryTypeBits,
						 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	result = vkAllocateMemory(exporter->device, &allocate, NULL, &exporter->buffer_memory);
	if (result != VK_SUCCESS)
		return -1;
	result = vkBindBufferMemory(exporter->device, exporter->buffer, exporter->buffer_memory, 0U);
	if (result != VK_SUCCESS)
		return -1;
	result = vkMapMemory(exporter->device, exporter->buffer_memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
	if (result != VK_SUCCESS)
		return -1;
	exporter->pixels = mapped;

	/* Succeeded: the image can be exported and read. */
	return 0;
}

/* Releases the exporting device. */
static void
exporter_close(
	struct exporter *exporter)
{
	/* Every object, then the device and the instance. */
	vkDestroyBuffer(exporter->device, exporter->buffer, NULL);
	vkFreeMemory(exporter->device, exporter->buffer_memory, NULL);
	vkDestroyImage(exporter->device, exporter->image, NULL);
	vkFreeMemory(exporter->device, exporter->memory, NULL);
	vkDestroyFence(exporter->device, exporter->fence, NULL);
	vkDestroyCommandPool(exporter->device, exporter->pool, NULL);
	vkDestroyDevice(exporter->device, NULL);
	vkDestroyInstance(exporter->instance, NULL);
}

/* Returns the first memory type of the bits with every wanted property, or the first of the bits. */
static uint32_t
exporter_type(
	const struct exporter *exporter,
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t index;

	/* The wanted ones first, in the order of their numbers. */
	vkGetPhysicalDeviceMemoryProperties(exporter->physical, &memory);
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}

	/* Then any. */
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U)
			return index;
	}

	/* Succeeded or not, a number. */
	return 0U;
}

/* Exports the image's memory as a new file descriptor, or -1. */
static int
exporter_fd(
	const struct exporter *exporter)
{
	VkMemoryGetFdInfoKHR info;
	VkResult result;
	int fd;

	/* The descriptor of the memory. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	info.memory = exporter->memory;
	info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	fd = -1;
	result = exporter->get_fd(exporter->device, &info, &fd);
	if (result != VK_SUCCESS)
		return -1;

	/* Succeeded: the descriptor. */
	return fd;
}

/* Takes the image in the general layout from outside and copies it into the buffer.  Returns 0 or -1. */
static int
exporter_read(
	struct exporter *exporter)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	VkResult result;

	/* The commands: the image taken, then copied out. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	result = vkBeginCommandBuffer(exporter->command, &begin);
	if (result != VK_SUCCESS)
		return -1;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	barrier.dstQueueFamilyIndex = exporter->family;
	barrier.image = exporter->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(exporter->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = SHARED_WIDTH;
	copy.imageExtent.height = SHARED_HEIGHT;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(exporter->command, exporter->image, VK_IMAGE_LAYOUT_GENERAL, exporter->buffer, 1U, &copy);

	/* The image handed back outside, for the library to take with its contents. */
	barrier.srcAccessMask = 0U;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = exporter->family;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	vkCmdPipelineBarrier(exporter->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	result = vkEndCommandBuffer(exporter->command);
	if (result != VK_SUCCESS)
		return -1;

	/* Submitted and waited for. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &exporter->command;
	result = vkQueueSubmit(exporter->queue, 1U, &submit, exporter->fence);
	if (result != VK_SUCCESS)
		return -1;
	result = vkWaitForFences(exporter->device, 1U, &exporter->fence, VK_TRUE, 10000000000ULL);
	if (result != VK_SUCCESS)
		return -1;
	(void)vkResetFences(exporter->device, 1U, &exporter->fence);

	/* Succeeded: the pixels are in the buffer. */
	return 0;
}

/* Reports whether the image's left half has one colour and its right half another. */
static int
exporter_halves(
	struct exporter *exporter,
	const float left[4],
	const float right[4])
{
	const float *colour;
	unsigned x;
	unsigned y;
	int status;
	int matches;

	/* The image read. */
	status = exporter_read(exporter);
	if (status != 0)
		return 0;

	/* Every pixel. */
	for (y = 0U; y < SHARED_HEIGHT; y++) {
		for (x = 0U; x < SHARED_WIDTH; x++) {
			colour = left;
			if (x >= SHARED_WIDTH / 2)
				colour = right;
			matches = pixel_is(exporter->pixels + (size_t)(y * SHARED_WIDTH + x) * 4U, colour);
			if (!matches)
				return 0;
		}
	}

	/* Succeeded: both halves. */
	return 1;
}

/* Reports whether the image's first half of rows has one colour and the rest another. */
static int
exporter_bands(
	struct exporter *exporter,
	const float first[4],
	const float second[4])
{
	const float *colour;
	unsigned x;
	unsigned y;
	int status;
	int matches;

	/* The image read. */
	status = exporter_read(exporter);
	if (status != 0)
		return 0;

	/* Every pixel. */
	for (y = 0U; y < SHARED_HEIGHT; y++) {
		colour = first;
		if (y >= SHARED_HEIGHT / 2)
			colour = second;
		for (x = 0U; x < SHARED_WIDTH; x++) {
			matches = pixel_is(exporter->pixels + (size_t)(y * SHARED_WIDTH + x) * 4U, colour);
			if (!matches)
				return 0;
		}
	}

	/* Succeeded: both bands. */
	return 1;
}

/* Reports whether an RGBA8 pixel has a colour, within one step a channel. */
static int
pixel_is(
	const unsigned char *pixel,
	const float colour[4])
{
	unsigned channel;
	int wanted;

	/* Each channel. */
	for (channel = 0U; channel < 4U; channel++) {
		wanted = (int)(colour[channel] * 255.0f + 0.5f);
		if ((int)pixel[channel] > wanted + 1 || (int)pixel[channel] + 1 < wanted)
			return 0;
	}

	/* Succeeded: the colour. */
	return 1;
}

/* Imports the exporter's image as a texture with a framebuffer object over it.  Returns 0 or -1. */
static int
target_open(
	struct target *target,
	const struct exporter *exporter)
{
	GLenum complete;
	int fd;
	int good;

	/* The memory imported. */
	memset(target, 0, sizeof(*target));
	fd = exporter_fd(exporter);
	if (fd < 0)
		return -1;
	glCreateMemoryObjectsEXT(1, &target->memory);
	glImportMemoryFdEXT(target->memory, exporter->bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);

	/* The texture of its image, and the framebuffer object. */
	glGenTextures(1, &target->texture);
	glBindTexture(GL_TEXTURE_2D, target->texture);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, SHARED_WIDTH, SHARED_HEIGHT, target->memory, 0);
	glGenFramebuffers(1, &target->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target->texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	glBindTexture(GL_TEXTURE_2D, 0);
	good = error_is(GL_NO_ERROR);
	if (!good || complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;

	/* Succeeded: the image can be drawn into. */
	return 0;
}

/* Releases the shared image's objects. */
static void
target_close(
	struct target *target)
{
	/* Each object (a deleted name is 0, which deletes nothing). */
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteFramebuffers(1, &target->framebuffer);
	glDeleteTextures(1, &target->texture);
	glDeleteMemoryObjectsEXT(1, &target->memory);
}

/* Fills a box of a framebuffer object with a colour through the scene's program. */
static void
draw_box(
	struct scene *scene,
	GLuint framebuffer,
	int x,
	int y,
	int width,
	int height,
	const float colour[4])
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

	/* The triangle over the whole viewport, which is the box. */
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glViewport(x, y, width, height);
	glUseProgram(scene->program);
	glUniform4fv(scene->colour, 1, colour);
	glVertexAttribPointer((GLuint)scene->position, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray((GLuint)scene->position);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* Reports whether the first error since the last reading is one. */
static int
error_is(
	GLenum wanted)
{
	GLenum error;

	/* Read, which clears it. */
	error = glGetError();
	if (error != wanted) {
		printf("error 0x%04x, wanted 0x%04x\n", error, wanted);
		return 0;
	}

	/* Succeeded: the one wanted. */
	return 1;
}

/* Finds the loader's vkCmdPipelineBarrier behind this file's. */
static void
barrier_find(void)
{
	void *symbol;

	/* The next definition after the test's own. */
	symbol = dlsym(RTLD_NEXT, "vkCmdPipelineBarrier");
	if (symbol == NULL) {
		printf("no vkCmdPipelineBarrier behind the test's\n");
		exit(1);
	}

	/* Succeeded: the calls go on to it. */
	memcpy(&barrier_next, &symbol, sizeof(barrier_next));
}

/*
 * Counts what an image's barrier does to an image handed outside: the
 * library's handing out (which remembers the image), its taking back with
 * the contents, and a discard of an image handed before.
 */
static void
barrier_watch(
	const VkImageMemoryBarrier *barrier)
{
	unsigned index;
	int known;

	/* Whether the image was handed outside before. */
	known = 0;
	for (index = 0U; index < handed_count; index++) {
		if (handed[index] == barrier->image)
			known = 1;
	}

	/* Handed out, from where the library keeps it. */
	if (barrier->oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
	    barrier->dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL) {
		if (!known && handed_count < HANDED_IMAGES) {
			handed[handed_count] = barrier->image;
			handed_count++;
		}
		return;
	}

	/* Taken back with its contents. */
	if (barrier->oldLayout == VK_IMAGE_LAYOUT_GENERAL &&
	    barrier->srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL &&
	    barrier->newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
		taken_back++;
		return;
	}

	/* Its contents thrown away, after they were handed once. */
	if (known && barrier->oldLayout == VK_IMAGE_LAYOUT_UNDEFINED)
		discarded++;
}

/* Returns how many file descriptors the process has open (with the one that lists them). */
static unsigned
descriptors_open(void)
{
	DIR *directory;
	struct dirent *entry;
	unsigned count;

	/* Each entry of the process's descriptors. */
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return 0U;
	count = 0U;
	while ((entry = readdir(directory)) != NULL) {
		if (entry->d_name[0] != '.')
			count++;
	}
	closedir(directory);

	/* Succeeded: the count. */
	return count;
}
