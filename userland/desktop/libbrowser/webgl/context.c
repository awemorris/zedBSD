/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A canvas's context: the OpenGL ES context of its session, what it was
 * really given, the calls that ready it for drawing, its loss and its end.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The extension that imports another device's memory. */
#define CONTEXT_SHARING		"GL_EXT_memory_object_fd"

/*
 * About the most bytes left in the recording before it is submitted.  The old copies of up to two submits are still
 * held while the next fills, so they take up to about three times this.
 */
#define CONTEXT_MOST_SPENT	(UINT64_C(128) << 20)

/* About the most work, in pixels drawn, left in the recording before it is submitted: within the time a device may take. */
#define CONTEXT_MOST_WORK	(UINT64_C(1) << 26)

/* A name of OpenGL ES's list that an extension of the page needs, and its bit of device_extensions. */
struct context_device_name {
	const char *name;
	unsigned bit;
};

/* The uses of the process's contexts, which order them (webgl_context_used). */
static uint64_t context_uses;

static void context_used_mark(struct webgl_context *context);
static void context_release(struct webgl_context *context);
static void context_egl_end(struct webgl_context *context);
static int context_egl_make(struct webgl_context *context);
static int context_check_sharing(const struct webgl_context *context);
static int context_extension_listed(const char *extensions, const char *name);
static void context_attributes_give(struct webgl_context *context, const struct webgl_attributes *wanted);
static void context_device_ask(struct webgl_context *context);
static void context_float_try(struct webgl_context *context);
static void context_limits_ask(struct webgl_context *context);
static GLint context_limit_most(GLint limit, GLint most);

/*
 * Makes a context of WebGL 1 or 2.
 */
int
webgl_context_create(
	struct webgl_session *session,
	unsigned version,
	const struct webgl_attributes *wanted,
	uint32_t width,
	uint32_t height,
	struct webgl_context **context)
{
	struct webgl_context *made;
	int error;

	*context = NULL;

	/* A version there is, on a session that draws. */
	if (version != 1U && version != 2U)
		return ENOTSUP;
	if (session->lost)
		return EIO;

	/* WebGL 2 is OpenGL ES 3. */
	if (version == 2U && !session->three)
		return ENOTSUP;

	/* The context, counted against its session from here on. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->session = session;
	made->version = version;
	made->egl = EGL_NO_CONTEXT;
	made->flying = -1;
	made->colours = 1U;
	made->back_drawn = 1;
	context_used_mark(made);
	webgl_arrays_init(made);
	error = webgl_present_init(made);
	if (error != 0) {
		free(made);
		return error;
	}
	session->contexts++;

	/* Its OpenGL ES context, made current. */
	error = context_egl_make(made);
	if (error == 0)
		error = webgl_session_current(made);

	/* A device that cannot share with the page's cannot show a picture. */
	if (error == 0)
		error = context_check_sharing(made);
	if (error != 0) {
		webgl_context_destroy(made);
		return error;
	}

	/* What it is given of what was asked, and a drawing buffer for it. */
	context_attributes_give(made, wanted);
	context_device_ask(made);
	context_float_try(made);
	context_limits_ask(made);
	error = webgl_drawbuffer_make(made, width, height, &made->drawbuffer);
	if (error != 0) {
		webgl_context_destroy(made);
		return error;
	}

	/* The state a new context has, with the viewport and the scissor of the buffer. */
	webgl_state_init(made);
	webgl_state_restore(made);

	/* WebGL 2's primitive restart is always on. */
	if (made->version == 2U)
		glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);

	/* Succeeded: a context. */
	*context = made;
	return 0;
}

/*
 * Ends a context.  Nothing of it is left: the session ends too when it was the
 * last thing that held it.
 */
void
webgl_context_destroy(
	struct webgl_context *context)
{
	struct webgl_session *session;

	/* No context. */
	if (context == NULL)
		return;
	session = context->session;

	/* The images and the drawing buffer go first. */
	context_release(context);

	/* The page's objects live on without the context. */
	webgl_object_forget(context);

	/* The OpenGL ES context, which frees what is left of it. */
	context_egl_end(context);
	webgl_present_finish(context);
	free(context);

	/* The session loses a context, and ends when nothing holds it. */
	session->contexts--;
	webgl_session_collect(session);
}

/*
 * Gives the attributes the context really has.
 */
void
webgl_context_attributes(
	const struct webgl_context *context,
	struct webgl_attributes *attributes)
{
	*attributes = context->attributes;
}

/*
 * Gives the size the drawing buffer really has.
 */
void
webgl_context_size(
	const struct webgl_context *context,
	uint32_t *width,
	uint32_t *height)
{
	*width = context->drawbuffer.width;
	*height = context->drawbuffer.height;
}

/*
 * Gives the drawing buffer a new size, its contents cleared.  The images of
 * the old size are let go; the page keeps the picture it shows.  Without
 * memory the old buffer stays.
 */
int
webgl_context_resize(
	struct webgl_context *context,
	uint32_t width,
	uint32_t height)
{
	struct webgl_drawbuffer made;
	int lost;
	int error;

	/* A lost context makes no call of OpenGL ES. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;

	/* Current on this thread. */
	error = webgl_session_current(context);
	if (error != 0)
		return error;

	/* The new buffer before the old one goes. */
	webgl_state_layer_begin(context);
	error = webgl_drawbuffer_make(context, width, height, &made);
	if (error != 0) {
		/* The bindings try a resize again for themselves, so no mark is left for a later call. */
		context->memory_short = 0;
		webgl_state_layer_end(context);
		return error;
	}

	/* The old images and buffer go; nothing was drawn into the new one. */
	webgl_present_drop(context, 1);
	webgl_memory_give(context, context->drawbuffer.taken);
	webgl_drawbuffer_release(&context->drawbuffer);
	context->drawbuffer = made;
	context->drawn = 0;
	context->clear_due = 0;
	webgl_state_layer_end(context);

	/* Succeeded: the new size. */
	return 0;
}

/*
 * Makes the context current and its drawing buffer ready to use.  A drawing
 * buffer that was presented without being preserved is cleared here, at the
 * next use, and not at all when nothing uses it.
 */
int
webgl_context_begin(
	struct webgl_context *context)
{
	int lost;
	int error;

	/* A lost context makes no call of OpenGL ES. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;

	/* Current on this thread. */
	error = webgl_session_current(context);
	if (error != 0)
		return error;
	context_used_mark(context);

	/* The names of the objects that went since the last use. */
	webgl_object_collect(context);

	/* The clear a present left to do. */
	if (context->clear_due) {
		webgl_state_layer_begin(context);
		webgl_drawbuffer_clear(context, &context->drawbuffer);
		context->clear_due = 0;
		webgl_state_layer_end(context);
	}

	/* Succeeded: ready to draw. */
	return 0;
}

/*
 * Makes the context current and deletes the names of the objects that went.
 */
void
webgl_context_collect(
	struct webgl_context *context)
{
	int lost;
	int error;

	/* A lost context holds nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Current on this thread. */
	error = webgl_session_current(context);
	if (error != 0)
		return;

	webgl_object_collect(context);
}

/*
 * When the context was last used.
 */
uint64_t
webgl_context_used(
	const struct webgl_context *context)
{
	return context->used;
}

/*
 * Tells whether the drawing buffer was written since its picture was last
 * shown or taken.
 */
int
webgl_context_pending(
	const struct webgl_context *context)
{
	/* Succeeded: whether a picture waits. */
	return context->drawn;
}

/*
 * The drawing buffer's picture was given away: every attachment is cleared
 * before the next use, whatever the attributes say.
 */
void
webgl_context_taken(
	struct webgl_context *context)
{
	/* No picture waits, and the next use clears. */
	context->drawn = 0;
	context->clear_due = 1;
}

/*
 * The drawing buffer's picture was shown: no picture waits, and one not
 * preserved is cleared before the next use.
 */
void
webgl_context_shown(
	struct webgl_context *context)
{
	/* The picture went with the recording's submit, and its work with it. */
	context->work = 0U;

	/* A preserved buffer keeps what it has. */
	context->drawn = 0;
	if (!context->attributes.preserve_drawing_buffer)
		webgl_context_taken(context);
}

/*
 * Notes that the drawing buffer was written.
 */
void
webgl_context_drawn(
	struct webgl_context *context)
{
	context->drawn = 1;
}

/*
 * Notes about how many bytes a call leaves in the recording and how much work,
 * in pixels drawn, it gives the device.  OpenGL ES keeps the old copies of the
 * buffers and the streams of the draws until a submit, and a device gives up on
 * a submit that runs too long, so a page that draws without a present is
 * submitted here.  The context is current.  A device that is gone is recorded
 * by the submit.
 */
void
webgl_context_spend(
	struct webgl_context *context,
	uint64_t bytes,
	uint64_t work)
{
	uint64_t total;

	/* The recording holds that much more, and that much more work, the sum held at the largest number. */
	context->spent += bytes;
	total = context->work + work;
	if (total < work)
		total = UINT64_MAX;
	context->work = total;
	if (context->spent <= CONTEXT_MOST_SPENT && context->work <= CONTEXT_MOST_WORK)
		return;

	/* Submitted without waiting; a submit waits only when the one before it still runs, which bounds what is held. */
	(void)webgl_session_submit(context->session);
	context->spent = 0U;
	context->work = 0U;
}

/*
 * Tells whether the context is lost.
 */
int
webgl_context_lost(
	const struct webgl_context *context)
{
	/* This context alone, or its session's device, which takes every context of the session. */
	if (context->lost)
		return 1;
	if (context->session->lost)
		return 1;

	/* Succeeded: it draws. */
	return 0;
}

/*
 * Tells whether the device of the context's session went.
 */
int
webgl_context_device_lost(
	const struct webgl_context *context)
{
	return context->session->lost;
}

/*
 * Loses this context alone, as the page asked: what it drew is submitted and
 * its drawing buffer, its images and its OpenGL ES context go, with every
 * object's memory.  The page keeps the pictures it shows and its objects, which
 * no call of a lost context reaches.  A lost context stays as it is.
 */
void
webgl_context_lose(
	struct webgl_context *context)
{
	/* Lost once already. */
	if (context->lost)
		return;

	/* The same steps as at the context's end, its objects kept. */
	context_release(context);
	context_egl_end(context);

	/* The memory of the objects went with the OpenGL ES context. */
	webgl_object_memory_give(context);

	/* The names of the objects that went with the OpenGL ES context are not deleted later. */
	context->dead_count = 0U;

	/* Nothing waits to be shown or cleared. */
	context->drawn = 0;
	context->clear_due = 0;
	context->spent = 0U;
	context->work = 0U;
	context->lost = 1;
}

/*
 * Makes the object a lost context's create call gives: of no GL name, and
 * deleted, so that the context's later calls refuse it.  NULL without memory.
 */
struct webgl_object *
webgl_context_lost_object(
	struct webgl_context *context,
	enum webgl_kind kind,
	size_t bytes)
{
	struct webgl_object *object;

	/* The page's object, of which OpenGL ES knows nothing. */
	object = webgl_object_make(context, kind, bytes, 0U);
	if (object == NULL)
		return NULL;
	object->deleted = 1;

	/* Succeeded: the object. */
	return object;
}

/* Marks a context used now. */
static void
context_used_mark(
	struct webgl_context *context)
{
	context->used = portable_atomic_add_fetch(&context_uses, 1U, PORTABLE_RELAXED);
}

/*
 * Lets go of the images the page was given and of the drawing buffer; a
 * session that lives submits what is recorded first, while every object it
 * names lives (a lost device runs nothing).
 */
static void
context_release(
	struct webgl_context *context)
{
	struct webgl_session *session;
	int current;
	int error;

	/* Current when there is a device and an OpenGL ES context to call. */
	session = context->session;
	current = 0;
	if (!session->lost && context->egl != EGL_NO_CONTEXT) {
		error = webgl_session_current(context);
		if (error == 0)
			current = 1;
	}
	if (current)
		(void)webgl_session_flush(session);

	/* The images first, so that no drop of the page's reaches them after, then the objects. */
	webgl_present_drop(context, current);

	/* The buffer's memory is counted no more, even when a lost device keeps it from being deleted here. */
	webgl_memory_give(context, context->drawbuffer.taken);
	context->drawbuffer.taken = 0U;
	if (current) {
		webgl_present_release(context);
		webgl_drawbuffer_release(&context->drawbuffer);
	}
}

/* Ends the OpenGL ES context, if there is one still. */
static void
context_egl_end(
	struct webgl_context *context)
{
	/* A lost context may have none. */
	if (context->egl == EGL_NO_CONTEXT)
		return;

	/* Released from the thread, then destroyed. */
	webgl_session_uncurrent(context);
	(void)eglDestroyContext(context->session->display, context->egl);
	context->egl = EGL_NO_CONTEXT;
}

/*
 * Makes the OpenGL ES context: ES 3 when the session has it (WebGL 1 falls back
 * to ES 2).  It is made without client arrays, so OpenGL ES reads a page's
 * vertices and indices from buffer objects alone.  0, ENOTSUP, ENOMEM or EIO.
 */
static int
context_egl_make(
	struct webgl_context *context)
{
	EGLint attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE, EGL_FALSE, EGL_NONE };
	struct webgl_session *session;
	EGLint error;

	/* OpenGL ES 3 when the config offers it. */
	session = context->session;
	if (session->three) {
		context->egl = eglCreateContext(session->display, session->config, EGL_NO_CONTEXT, attributes);
		if (context->egl != EGL_NO_CONTEXT) {
			context->three = 1;
			return 0;
		}

		/* Only WebGL 1 can be made with less. */
		error = eglGetError();
		if (error == EGL_BAD_ALLOC)
			return ENOMEM;
		if (context->version == 2U)
			return ENOTSUP;
	}

	/* OpenGL ES 2. */
	attributes[1] = 2;
	context->egl = eglCreateContext(session->display, session->config, EGL_NO_CONTEXT, attributes);
	if (context->egl == EGL_NO_CONTEXT) {
		error = eglGetError();
		if (error == EGL_BAD_ALLOC)
			return ENOMEM;
		return ENOTSUP;
	}

	/* Succeeded: an OpenGL ES 2 context. */
	return 0;
}

/* Tells whether the current context's device imports the page's images: the extension, and the same physical device and driver.  0 or ENOTSUP. */
static int
context_check_sharing(
	const struct webgl_context *context)
{
	GLubyte device[GL_UUID_SIZE_EXT];
	GLubyte driver[GL_UUID_SIZE_EXT];
	const char *extensions;
	int listed;
	int same;
	GLenum error;

	/* The extension that imports memory. */
	extensions = (const char *)glGetString(GL_EXTENSIONS);
	listed = context_extension_listed(extensions, CONTEXT_SHARING);
	if (!listed)
		return ENOTSUP;

	/* The two identifiers, which must be those of the maker's device. */
	memset(device, 0, sizeof(device));
	memset(driver, 0, sizeof(driver));
	glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0U, device);
	glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT, driver);
	error = glGetError();
	if (error != GL_NO_ERROR)
		return ENOTSUP;
	same = gpu_share_same_device(context->session->share, device, driver);
	if (!same)
		return ENOTSUP;

	/* Succeeded: images are shared. */
	return 0;
}

/* Tells whether a space-separated list of extensions holds a name. */
static int
context_extension_listed(
	const char *extensions,
	const char *name)
{
	const char *place;
	size_t length;
	int starts;
	int ends;

	/* A context that lists none. */
	if (extensions == NULL)
		return 0;

	/* Each occurrence, which must be a whole word. */
	length = strlen(name);
	place = strstr(extensions, name);
	while (place != NULL) {
		starts = 0;
		if (place == extensions || place[-1] == ' ')
			starts = 1;
		ends = 0;
		if (place[length] == ' ' || place[length] == '\0')
			ends = 1;
		if (starts && ends)
			return 1;
		place = strstr(place + length, name);
	}

	/* None. */
	return 0;
}

/* Fills in what the context is given: what was asked, with antialiasing only where four samples can be had. */
static void
context_attributes_give(
	struct webgl_context *context,
	const struct webgl_attributes *wanted)
{
	GLint samples;

	/* Antialiasing needs OpenGL ES 3's multisampled renderbuffers of four samples. */
	samples = 0;
	if (context->three)
		glGetIntegerv(GL_MAX_SAMPLES, &samples);

	/* Each attribute as a truth value. */
	memset(&context->attributes, 0, sizeof(context->attributes));
	if (wanted->alpha != 0)
		context->attributes.alpha = 1;
	if (wanted->depth != 0)
		context->attributes.depth = 1;
	if (wanted->stencil != 0)
		context->attributes.stencil = 1;
	if (wanted->antialias != 0 && samples >= 4)
		context->attributes.antialias = 1;
	if (wanted->premultiplied_alpha != 0)
		context->attributes.premultiplied_alpha = 1;
	if (wanted->preserve_drawing_buffer != 0)
		context->attributes.preserve_drawing_buffer = 1;
}

/* Reads once what the device's OpenGL ES lists that an extension of the page needs. */
static void
context_device_ask(
	struct webgl_context *context)
{
	static const struct context_device_name names[] = {
		{ "GL_EXT_texture_filter_anisotropic", WEBGL_DEVICE_ANISOTROPY },
		{ "GL_OES_texture_float", WEBGL_DEVICE_FLOAT },
		{ "GL_OES_texture_float_linear", WEBGL_DEVICE_FLOAT_LINEAR },
		{ "GL_OES_texture_half_float", WEBGL_DEVICE_HALF },
		{ "GL_OES_texture_half_float_linear", WEBGL_DEVICE_HALF_LINEAR },
		{ "GL_EXT_color_buffer_half_float", WEBGL_DEVICE_COLOR_HALF },
		{ "GL_EXT_float_blend", WEBGL_DEVICE_FLOAT_BLEND },
		{ "GL_ZEDBSD_independent_blend", WEBGL_DEVICE_INDEPENDENT_BLEND }
	};
	const char *extensions;
	size_t index;
	int listed;

	/* The list of the current context. */
	extensions = (const char *)glGetString(GL_EXTENSIONS);

	/* The bit of each name it lists. */
	context->device_extensions = 0U;
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		listed = context_extension_listed(extensions, names[index].name);
		if (listed)
			context->device_extensions |= names[index].bit;
	}
}

/*
 * Tries whether the device draws into floats: a texel of RGBA floats as the
 * colour of a framebuffer of the layer's own.  OpenGL ES names no list entry
 * that says it of this format alone.
 */
static void
context_float_try(
	struct webgl_context *context)
{
	GLuint texture;
	GLuint framebuffer;
	GLenum status;
	int failed;

	/* Without float textures there is nothing to try. */
	if ((context->device_extensions & WEBGL_DEVICE_FLOAT) == 0U)
		return;

	/* A level of one texel of floats, in a framebuffer. */
	texture = 0U;
	framebuffer = 0U;
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, NULL);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

	/* Both objects go, the bindings are a new context's again and no error is left. */
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	glBindTexture(GL_TEXTURE_2D, 0U);
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	failed = webgl_gl_failed();

	/* A framebuffer that is complete takes floats. */
	if (!failed && status == GL_FRAMEBUFFER_COMPLETE)
		context->device_extensions |= WEBGL_DEVICE_COLOR_FLOAT;
}

/* Asks OpenGL ES for the limits once, holding the units and the attributes to what a page is told of. */
static void
context_limits_ask(
	struct webgl_context *context)
{
	struct webgl_limits *limits;
	GLint attachments;
	GLint buffers;
	GLint64 largest;

	limits = &context->limits;
	memset(limits, 0, sizeof(*limits));

	/* The sizes. */
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limits->texture_size);
	glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, &limits->cube_map_size);
	glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &limits->renderbuffer_size);
	glGetIntegerv(GL_MAX_VIEWPORT_DIMS, limits->viewport);

	/* What a program may use. */
	glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &limits->vertex_attributes);
	glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, &limits->vertex_uniform_vectors);
	glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, &limits->fragment_uniform_vectors);
	glGetIntegerv(GL_MAX_VARYING_VECTORS, &limits->varying_vectors);
	glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &limits->texture_units);
	glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &limits->combined_units);
	glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &limits->vertex_units);

	/* The rasterizer. */
	glGetIntegerv(GL_SUBPIXEL_BITS, &limits->subpixel_bits);
	glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, limits->line_width_range);
	glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, limits->point_size_range);

	/* The most anisotropy, a name OpenGL ES knows only on a device that filters so. */
	if ((context->device_extensions & WEBGL_DEVICE_ANISOTROPY) != 0U)
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &limits->anisotropy);

	/* The largest index a draw may name: OpenGL ES 2 names none, and more than 32 bits is all of them. */
	limits->largest_index = UINT32_MAX;
	largest = 0;
	if (context->three)
		glGetInteger64v(GL_MAX_ELEMENT_INDEX, &largest);
	if (largest > 0 && largest < (GLint64)UINT32_MAX)
		limits->largest_index = (uint32_t)largest;

	/* The colours WEBGL_draw_buffers may give: both of the device's counts, at most the places a framebuffer has. */
	if (context->three) {
		attachments = 0;
		buffers = 0;
		glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &attachments);
		glGetIntegerv(GL_MAX_DRAW_BUFFERS, &buffers);
		limits->draw_buffers = context_limit_most(attachments, buffers);
		limits->draw_buffers = context_limit_most(limits->draw_buffers, (GLint)WEBGL_COLOURS);
	}

	/* The bindings have a fixed number of places. */
	limits->vertex_attributes = context_limit_most(limits->vertex_attributes, WEBGL_UNITS);
	limits->texture_units = context_limit_most(limits->texture_units, WEBGL_UNITS);
	limits->combined_units = context_limit_most(limits->combined_units, WEBGL_UNITS);
	limits->vertex_units = context_limit_most(limits->vertex_units, WEBGL_UNITS);
}

/* A limit of at most a number. */
static GLint
context_limit_most(
	GLint limit,
	GLint most)
{
	/* Held to it. */
	if (limit > most)
		return most;

	/* Succeeded: it is within. */
	return limit;
}
