/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the drawing buffer a shared image the page may show.  Each canvas
 * turns over WEBGL_IMAGES images: a picture is copied into one the page does
 * not use, every pixel of it, with a triangle that covers it and samples the
 * drawing buffer upside down (the image's rows run top to bottom), and the
 * recording is submitted and left to run.  The picture is the page's once a
 * fence says the device finished it, and one picture of a context runs at a
 * time.  The page's drop of the last hold frees the image again.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"

#include <errno.h>
#include <string.h>
#include <time.h>

/* The longest wait for an image the page still uses, and the nanoseconds of a second. */
#define PRESENT_WAIT		100000000L
#define PRESENT_SECOND		1000000000L

/* The triangle that covers the image, sampling the drawing buffer upside down. */
static const char present_vertex[] =
	"attribute vec2 position;\n"
	"varying vec2 place;\n"
	"void main()\n"
	"{\n"
	"	place = vec2(position.x * 0.5 + 0.5, 0.5 - position.y * 0.5);\n"
	"	gl_Position = vec4(position, 0.0, 1.0);\n"
	"}\n";

/* The picture's pixel: opaque without alpha (mode.x), premultiplied when the page's colours are not (mode.y). */
static const char present_fragment[] =
	"#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
	"precision highp float;\n"
	"#else\n"
	"precision mediump float;\n"
	"#endif\n"
	"uniform sampler2D picture;\n"
	"uniform vec2 mode;\n"
	"varying vec2 place;\n"
	"void main()\n"
	"{\n"
	"	vec4 colour = texture2D(picture, place);\n"
	"	if (mode.x > 0.5)\n"
	"		colour.a = 1.0;\n"
	"	if (mode.y > 0.5)\n"
	"		colour.rgb *= colour.a;\n"
	"	gl_FragColor = colour;\n"
	"}\n";

/* The corners of the covering triangle. */
static const GLfloat present_corners[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

static int present_start(struct webgl_context *context, int wait_image);
static int present_finish(struct webgl_context *context, struct paint_shared_image **image);
static int present_pick(struct webgl_context *context, int wait);
static int present_find(const struct webgl_context *context);
static int present_program(struct webgl_context *context);
static GLuint present_shader(GLenum kind, const char *source);
static int present_image_make(struct webgl_context *context, struct webgl_image *image);
static void present_image_delete(struct webgl_image *image);
static void present_image_free(void *context, struct paint_shared_image *shared);
static void present_copy(struct webgl_context *context, const struct webgl_image *image);

/*
 * Prepares what the images of a context are freed with: a lock and a
 * condition of the monotonic clock.  0, or ENOMEM with nothing left.
 */
int
webgl_present_init(
	struct webgl_context *context)
{
	pthread_condattr_t attributes;
	int error;

	/* The lock of the images' busy marks. */
	error = pthread_mutex_init(&context->lock, NULL);
	if (error != 0)
		return ENOMEM;

	/* The condition a freed image signals, timed by a clock that never steps. */
	error = pthread_condattr_init(&attributes);
	if (error == 0) {
		error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
		if (error == 0)
			error = pthread_cond_init(&context->freed, &attributes);
		(void)pthread_condattr_destroy(&attributes);
	}
	if (error != 0) {
		(void)pthread_mutex_destroy(&context->lock);
		return ENOMEM;
	}

	/* Succeeded: ready. */
	return 0;
}

/*
 * Ends what webgl_present_init prepared, after the images are dropped.
 */
void
webgl_present_finish(
	struct webgl_context *context)
{
	(void)pthread_cond_destroy(&context->freed);
	(void)pthread_mutex_destroy(&context->lock);
}

/*
 * Lets the images go: the page keeps the pictures it shows, and a picture
 * still running is waited for and let go.  Their OpenGL ES objects are deleted
 * when the context is current; a lost context's go with it.  The lock is not
 * held: a release waits for a freeing that takes it.
 */
void
webgl_present_drop(
	struct webgl_context *context,
	int current)
{
	struct webgl_image *image;
	unsigned index;

	/* A picture still running draws into an image's memory, which is done with before the image goes. */
	if (current && context->flying_sync != NULL) {
		(void)webgl_session_flush(context->session);
		glDeleteSync(context->flying_sync);
	}
	context->flying = -1;
	context->flying_sync = NULL;

	/* Each image, the maker's hold first so that nothing frees it after. */
	for (index = 0U; index < WEBGL_IMAGES; index++) {
		image = &context->images[index];
		paint_shared_image_release(image->shared);
		if (current)
			present_image_delete(image);
		memset(image, 0, sizeof(*image));
	}
}

/*
 * Deletes the copy's program, vertex array and buffer of the current context.
 */
void
webgl_present_release(
	struct webgl_context *context)
{
	/* A name of 0 is ignored. */
	glDeleteProgram(context->program);
	glDeleteVertexArrays(1, &context->vertex_array);
	glDeleteBuffers(1, &context->vertex_buffer);
	context->program = 0U;
	context->vertex_array = 0U;
	context->vertex_buffer = 0U;
}

/*
 * Copies the picture drawn so far into an image of the context's and submits
 * the copy without waiting for the device.
 */
int
webgl_context_present_begin(
	struct webgl_context *context)
{
	int error;

	/* An image must be free now: the page is not waited for either. */
	error = present_start(context, 0);
	if (error != 0)
		return error;

	/* Succeeded: the picture runs, to be taken once it is done. */
	return 0;
}

/*
 * Gives the picture a begin submitted, held once for the caller, when the
 * device has finished it.
 */
int
webgl_context_present_take(
	struct webgl_context *context,
	struct paint_shared_image **image)
{
	struct webgl_image *target;
	GLenum waited;
	GLenum reset;
	int lost;
	int error;

	*image = NULL;

	/* A lost context makes no call of OpenGL ES. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;

	/* None runs: none was begun, or it went with the drawing buffer. */
	if (context->flying < 0)
		return EALREADY;

	/* The fence of the copy's submission, asked without waiting; one already waited for has none. */
	if (context->flying_sync != NULL) {
		error = webgl_session_current(context);
		if (error != 0)
			return error;

		/* A device found lost ends the asking too, which the reset status tells apart. */
		waited = glClientWaitSync(context->flying_sync, 0U, 0U);
		reset = glGetGraphicsResetStatusEXT();
		if (reset != GL_NO_ERROR) {
			webgl_session_lose(context->session);
			return EIO;
		}

		/* The device still works on it. */
		if (waited == GL_TIMEOUT_EXPIRED)
			return EBUSY;

		/* A fence that could not be asked is answered by waiting for everything. */
		if (waited == GL_WAIT_FAILED) {
			error = webgl_session_flush(context->session);
			if (error != 0)
				return error;
		}

		/* The fence has said its last. */
		glDeleteSync(context->flying_sync);
		context->flying_sync = NULL;
	}

	/* The image is done, and the caller takes a hold of it. */
	target = &context->images[context->flying];
	context->flying = -1;
	paint_shared_image_retain(target->shared);

	/* Succeeded: a picture. */
	*image = target->shared;
	return 0;
}

/*
 * Makes the picture drawn so far a shared image, held once for the caller,
 * waiting for the device and a little for the page to let an image go.
 */
int
webgl_context_present(
	struct webgl_context *context,
	struct paint_shared_image **image)
{
	struct paint_shared_image *earlier;
	int lost;
	int error;

	*image = NULL;

	/* A lost context makes no call of OpenGL ES. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;

	/* A picture still running is the one drawn so far, unless more was drawn since, which replaces it. */
	if (context->flying >= 0) {
		error = present_finish(context, &earlier);
		if (error != 0)
			return error;
		if (!context->drawn) {
			*image = earlier;
			return 0;
		}

		/* Let go, which frees its image for the next. */
		paint_shared_image_drop(earlier);
	}

	/* Copied and submitted, then waited for and taken. */
	error = present_start(context, 1);
	if (error != 0)
		return error;
	error = present_finish(context, image);
	if (error != 0)
		return error;

	/* Succeeded: a picture. */
	return 0;
}

/* Copies the picture into a free image and submits the copy; wait_image waits a little for one.  0, EALREADY, EBUSY, EAGAIN, ENOMEM or EIO. */
static int
present_start(
	struct webgl_context *context,
	int wait_image)
{
	struct webgl_image *target;
	GLsync sync;
	int index;
	int lost;
	int error;

	/* A lost context makes no call of OpenGL ES. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;

	/* One picture runs at a time. */
	if (context->flying >= 0)
		return EBUSY;

	/* Nothing was drawn: the page keeps showing what it has. */
	if (!context->drawn)
		return EALREADY;

	/* An image the page does not use, found before anything is changed. */
	index = present_pick(context, wait_image);
	if (index < 0)
		return EAGAIN;
	target = &context->images[index];

	/* Current on this thread. */
	error = webgl_session_current(context);
	if (error != 0)
		return error;

	/* The copy's objects and the image, then the picture into it and the fence after it. */
	sync = NULL;
	webgl_state_layer_begin(context);
	error = present_program(context);
	if (error == 0 && target->shared == NULL)
		error = present_image_make(context, target);
	if (error == 0) {
		webgl_drawbuffer_resolve(context);
		present_copy(context, target);
		if (context->three)
			sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0U);
	}

	/* The page's state again, whether the copy was made or not. */
	webgl_state_layer_end(context);
	if (error != 0)
		return error;

	/* Submitted and left to run; without a fence (OpenGL ES 2) it is waited for. */
	if (sync != NULL)
		error = webgl_session_submit(context->session);
	else
		error = webgl_session_flush(context->session);
	if (error != 0) {
		glDeleteSync(sync);
		return error;
	}

	/* The recording went with the submit. */
	context->spent = 0U;

	/* The picture is on its way; an unpreserved buffer is cleared before its next use. */
	webgl_context_shown(context);

	/* The image is the page's from here until it drops it. */
	(void)pthread_mutex_lock(&context->lock);
	target->busy = 1;
	(void)pthread_mutex_unlock(&context->lock);
	context->flying = index;
	context->flying_sync = sync;

	/* Succeeded: the picture runs. */
	return 0;
}

/* Waits for the device and takes the picture that runs; 0 or EIO. */
static int
present_finish(
	struct webgl_context *context,
	struct paint_shared_image **image)
{
	int error;

	/* Current on this thread. */
	error = webgl_session_current(context);
	if (error != 0)
		return error;

	/* Everything submitted is done. */
	error = webgl_session_flush(context->session);
	if (error != 0)
		return error;

	/* So the picture is. */
	error = webgl_context_present_take(context, image);
	if (error != 0)
		return error;

	/* Succeeded: the picture. */
	return 0;
}

/* Gives an image to copy into, waiting a little for the page to let one go when asked; -1 when none is free. */
static int
present_pick(
	struct webgl_context *context,
	int wait)
{
	struct timespec deadline;
	int found;
	int error;

	/* The latest the wait may end. */
	(void)clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_nsec += PRESENT_WAIT;
	if (deadline.tv_nsec >= PRESENT_SECOND) {
		deadline.tv_sec++;
		deadline.tv_nsec -= PRESENT_SECOND;
	}

	/* Looked for again each time one is freed, until the deadline. */
	(void)pthread_mutex_lock(&context->lock);
	error = 0;
	found = present_find(context);
	while (wait && found < 0 && error == 0) {
		error = pthread_cond_timedwait(&context->freed, &context->lock, &deadline);
		found = present_find(context);
	}
	(void)pthread_mutex_unlock(&context->lock);

	/* Succeeded: what was found. */
	return found;
}

/* A made image the page does not use, else a place with none yet, else -1.  The lock is held. */
static int
present_find(
	const struct webgl_context *context)
{
	const struct webgl_image *image;
	unsigned index;

	/* One already made first, so that no more are made than are needed. */
	for (index = 0U; index < WEBGL_IMAGES; index++) {
		image = &context->images[index];
		if (image->shared != NULL && !image->busy)
			return (int)index;
	}

	/* Then a place to make one. */
	for (index = 0U; index < WEBGL_IMAGES; index++) {
		image = &context->images[index];
		if (image->shared == NULL)
			return (int)index;
	}

	/* None: every image is in use. */
	return -1;
}

/* Makes the copy's program, vertex array and buffer at the context's first picture; 0 or ENOMEM with none left. */
static int
present_program(
	struct webgl_context *context)
{
	GLuint vertex;
	GLuint fragment;
	GLint linked;
	int failed;

	/* Made already. */
	if (context->program != 0U)
		return 0;

	/* Errors seen from here on are the making's. */
	(void)webgl_gl_failed();

	/* The program; its shaders go once it is linked. */
	vertex = present_shader(GL_VERTEX_SHADER, present_vertex);
	fragment = present_shader(GL_FRAGMENT_SHADER, present_fragment);
	context->program = glCreateProgram();
	glAttachShader(context->program, vertex);
	glAttachShader(context->program, fragment);
	glBindAttribLocation(context->program, 0U, "position");
	glLinkProgram(context->program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	linked = GL_FALSE;
	glGetProgramiv(context->program, GL_LINK_STATUS, &linked);
	context->mode_location = glGetUniformLocation(context->program, "mode");

	/*
	 * A vertex array and a buffer of the layer's own, so that the page's are
	 * left as they are.  Both names are had before anything is bound, so the
	 * page's default vertex array (name 0) is never the one set up.
	 */
	glGenVertexArrays(1, &context->vertex_array);
	glGenBuffers(1, &context->vertex_buffer);
	if (context->vertex_array == 0U || context->vertex_buffer == 0U) {
		webgl_present_release(context);
		(void)webgl_gl_failed();
		return ENOMEM;
	}

	/* The corners, in the buffer the array reads. */
	glBindVertexArray(context->vertex_array);
	glBindBuffer(GL_ARRAY_BUFFER, context->vertex_buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(present_corners), present_corners, GL_STATIC_DRAW);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glEnableVertexAttribArray(0U);

	/* Nothing half made is kept. */
	failed = webgl_gl_failed();
	if (linked != GL_TRUE || failed) {
		webgl_present_release(context);
		(void)webgl_gl_failed();
		return ENOMEM;
	}

	/* Succeeded: ready to copy. */
	return 0;
}

/* Compiles one shader; a failure shows when the program is linked. */
static GLuint
present_shader(
	GLenum kind,
	const char *source)
{
	GLuint shader;

	shader = glCreateShader(kind);
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);

	/* Succeeded: the shader. */
	return shader;
}

/* Makes a shared image of the drawing buffer's size and the framebuffer that draws into it; 0 or ENOMEM with nothing left. */
static int
present_image_make(
	struct webgl_context *context,
	struct webgl_image *image)
{
	struct gpu_share_layout layout;
	GLsizei width;
	GLsizei height;
	GLenum status;
	int descriptor;
	int copy;
	int failed;
	int error;

	/* The memory, and a second descriptor of it for OpenGL ES to take. */
	error = gpu_share_make(context->session->share, context->drawbuffer.width, context->drawbuffer.height, &layout, &descriptor);
	if (error != 0)
		return ENOMEM;
	error = gpu_share_duplicate(descriptor, &copy);
	if (error != 0) {
		gpu_share_discard(descriptor);
		return ENOMEM;
	}

	/* The import; OpenGL ES owns the copy only when it records no error. */
	image->owner = context;
	(void)webgl_gl_failed();
	glCreateMemoryObjectsEXT(1, &image->memory);
	glImportMemoryFdEXT(image->memory, layout.bytes, GL_HANDLE_TYPE_OPAQUE_FD_EXT, copy);
	failed = webgl_gl_failed();
	if (failed) {
		gpu_share_discard(copy);
		gpu_share_discard(descriptor);
		present_image_delete(image);
		return ENOMEM;
	}

	/* A texture of that memory, on the first unit, and the framebuffer it is drawn through. */
	width = (GLsizei)layout.width;
	height = (GLsizei)layout.height;
	glActiveTexture(GL_TEXTURE0);
	glGenTextures(1, &image->texture);
	glBindTexture(GL_TEXTURE_2D, image->texture);
	glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, width, height, image->memory, 0U);
	glGenFramebuffers(1, &image->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, image->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	failed = webgl_gl_failed();
	if (status != GL_FRAMEBUFFER_COMPLETE || failed) {
		gpu_share_discard(descriptor);
		present_image_delete(image);
		(void)webgl_gl_failed();
		return ENOMEM;
	}

	/* The page's view of the memory, which takes the first descriptor. */
	error = paint_shared_image_make(&layout, descriptor, present_image_free, image, &image->shared);
	if (error != 0) {
		gpu_share_discard(descriptor);
		present_image_delete(image);
		return ENOMEM;
	}

	/* Succeeded: an image to copy into. */
	return 0;
}

/* Deletes an image's OpenGL ES objects. */
static void
present_image_delete(
	struct webgl_image *image)
{
	/* A name of 0 is ignored. */
	glDeleteFramebuffers(1, &image->framebuffer);
	glDeleteTextures(1, &image->texture);
	glDeleteMemoryObjectsEXT(1, &image->memory);
	image->framebuffer = 0U;
	image->texture = 0U;
	image->memory = 0U;
}

/* Frees an image the page no longer holds; called on the page's thread of the drop, with the image's lock taken. */
static void
present_image_free(
	void *context,
	struct paint_shared_image *shared)
{
	struct webgl_image *image;

	(void)shared;

	/* Only the mark and the waking: the drawing thread does the rest. */
	image = context;
	(void)pthread_mutex_lock(&image->owner->lock);
	image->busy = 0;
	(void)pthread_cond_signal(&image->owner->freed);
	(void)pthread_mutex_unlock(&image->owner->lock);
}

/* Draws the drawing buffer's picture into every pixel of an image.  It changes the state that webgl_state_restore puts back. */
static void
present_copy(
	struct webgl_context *context,
	const struct webgl_image *image)
{
	GLfloat opaque;
	GLfloat premultiply;

	/* What the fragment shader does with alpha. */
	opaque = 0.0f;
	if (!context->attributes.alpha)
		opaque = 1.0f;
	premultiply = 0.0f;
	if (!context->attributes.premultiplied_alpha)
		premultiply = 1.0f;

	/* Nothing may change, cut or drop a pixel. */
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_DITHER);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	glDisable(GL_SAMPLE_COVERAGE);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_STENCIL_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	/* The whole image, from the picture on the first unit. */
	glViewport(0, 0, (GLsizei)context->drawbuffer.width, (GLsizei)context->drawbuffer.height);
	glBindFramebuffer(GL_FRAMEBUFFER, image->framebuffer);
	glUseProgram(context->program);
	glBindVertexArray(context->vertex_array);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, context->drawbuffer.texture);
	glUniform2f(context->mode_location, opaque, premultiply);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}
