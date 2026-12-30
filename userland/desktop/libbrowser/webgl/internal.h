/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of WebGL's layer share with each other (and with its C
 * test): the session, the context and the calls that reach the GL state.
 */

#ifndef KEILAND_BROWSER_WEBGL_INTERNAL_H
#define KEILAND_BROWSER_WEBGL_INTERNAL_H

#define GL_GLEXT_PROTOTYPES	1

#include "webgl/webgl.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <pthread.h>

/*
 * One origin's drawing on one thread.  It lives while it is held (opens not
 * yet closed) or a context of it does.  A lost session stays for its
 * contexts; once nothing holds it, a new open makes another.
 */
struct webgl_session {
	/* The display of this session alone (its key is its place in the table plus one), the config and a 1x1 pbuffer to record into. */
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;

	/* The maker of the images, the origin's own copy and the one thread that draws. */
	struct gpu_share *share;
	char *origin;
	pthread_t thread;

	/* Its place in the table, the opens not yet closed and the contexts alive. */
	unsigned slot;
	unsigned holds;
	unsigned contexts;

	/* Whether the config offers OpenGL ES 3, and whether a fatal error took the device. */
	int three;
	int lost;
};

/*
 * The drawing buffer of a context: the picture the page draws, which the
 * presented image is copied from.  A name of 0 is an object it has none of.
 */
struct webgl_drawbuffer {
	/* The size it really has. */
	uint32_t width;
	uint32_t height;

	/* The framebuffer object the page draws into, and the texture that holds the picture. */
	GLuint framebuffer;
	GLuint texture;

	/* The depth and stencil renderbuffer, when the page asked for either. */
	GLuint depth_stencil;

	/* With antialiasing: the page's framebuffer draws into this renderbuffer and is resolved into the texture's framebuffer. */
	GLuint color_samples;
	GLuint resolve;
};

/*
 * What the page set of OpenGL ES's state, kept so that the layer's own
 * drawing can be undone without asking OpenGL ES.  The two places of a pair
 * are front and back for stencils, color and alpha for blending.
 */
struct webgl_state {
	/* The capabilities. */
	int blend;
	int cull_face;
	int depth_test;
	int dither;
	int polygon_offset_fill;
	int sample_alpha_to_coverage;
	int sample_coverage;
	int scissor_test;
	int stencil_test;

	/* The rectangles. */
	GLint viewport[4];
	GLint scissor[4];

	/* The values a clear writes. */
	GLfloat clear_color[4];
	GLfloat clear_depth;
	GLint clear_stencil;

	/* What may be written. */
	GLboolean color_mask[4];
	GLboolean depth_mask;
	GLuint stencil_mask[2];

	/* Blending. */
	GLenum blend_source[2];
	GLenum blend_destination[2];
	GLenum blend_equation[2];
	GLfloat blend_color[4];

	/* The depth test. */
	GLenum depth_function;
	GLfloat depth_near;
	GLfloat depth_far;

	/* The stencil test. */
	GLenum stencil_function[2];
	GLint stencil_reference[2];
	GLuint stencil_value_mask[2];
	GLenum stencil_fail[2];
	GLenum stencil_depth_fail[2];
	GLenum stencil_pass[2];

	/* The rasterizer. */
	GLenum cull_mode;
	GLenum front_face;
	GLfloat line_width;
	GLfloat polygon_offset_factor;
	GLfloat polygon_offset_units;
	GLfloat sample_coverage_value;
	GLboolean sample_coverage_invert;

	/* The texture unit that bindings go to. */
	GLenum active_texture;
};

/*
 * One of the images a context's pictures are copied into, and the objects its
 * context draws into it with.  A place with no shared image is not made yet.
 */
struct webgl_image {
	/* The context whose lock guards busy, and the image as the page holds it. */
	struct webgl_context *owner;
	struct paint_shared_image *shared;

	/* The imported memory, the texture of it and the framebuffer of that. */
	GLuint memory;
	GLuint texture;
	GLuint framebuffer;

	/* Whether the page holds it. */
	int busy;
};

/*
 * One canvas's context: an OpenGL ES context of the session's display.
 */
struct webgl_context {
	/* The session it draws in, which lives at least as long. */
	struct webgl_session *session;

	/* The OpenGL ES context, the WebGL version asked for and whether the OpenGL ES context is of version 3. */
	EGLContext egl;
	unsigned version;
	int three;

	/* What the context was really given. */
	struct webgl_attributes attributes;

	/* The picture and the state the page set. */
	struct webgl_drawbuffer drawbuffer;
	struct webgl_state state;

	/* Whether something was drawn since the last picture, and whether the buffer is cleared before the next use. */
	int drawn;
	int clear_due;

	/* The images the pictures are copied into; lock guards their busy marks, and freed is signalled when the page lets one go. */
	struct webgl_image images[WEBGL_IMAGES];
	pthread_mutex_t lock;
	pthread_cond_t freed;

	/* The copy's program, vertex array and buffer, made at the first picture. */
	GLuint program;
	GLuint vertex_array;
	GLuint vertex_buffer;
	GLint mode_location;
};

/* The session of a context (session.c): made current, released, its recording submitted, and the session freed when nothing holds it. */
int webgl_session_current(struct webgl_context *context);
void webgl_session_uncurrent(struct webgl_context *context);
int webgl_session_flush(struct webgl_session *session);
void webgl_session_collect(struct webgl_session *session);

/* The drawing buffer (drawbuffer.c): made (0 or ENOMEM), its names deleted, cleared to its first contents, and resolved. */
int webgl_drawbuffer_make(struct webgl_context *context, uint32_t width, uint32_t height, struct webgl_drawbuffer *drawbuffer);
void webgl_drawbuffer_release(struct webgl_drawbuffer *drawbuffer);
void webgl_drawbuffer_clear(const struct webgl_context *context, const struct webgl_drawbuffer *drawbuffer);
void webgl_drawbuffer_resolve(const struct webgl_context *context);

/* The images (present.c): their lock and condition made and ended, the images let go, and the copy's objects deleted. */
int webgl_present_init(struct webgl_context *context);
void webgl_present_finish(struct webgl_context *context);
void webgl_present_drop(struct webgl_context *context, int current);
void webgl_present_release(struct webgl_context *context);

/* Reads away the errors OpenGL ES recorded; tells whether there was one (drawbuffer.c). */
int webgl_gl_failed(void);

/* The state the page sets (state.c): its first values. */
void webgl_state_init(struct webgl_context *context);

/* Puts every GL state that the layer's own drawing changes back to what the page set (state.c). */
void webgl_state_restore(struct webgl_context *context);

/* Makes the context current and its drawing buffer ready to use: cleared if a present left that to do.  0, or EIO when lost. */
int webgl_context_begin(struct webgl_context *context);

/* Notes that the drawing buffer was written, so the next present makes a picture. */
void webgl_context_drawn(struct webgl_context *context);

/* Marks the session of the context, and so all its contexts, lost. */
void webgl_context_lose(struct webgl_context *context);

#endif
