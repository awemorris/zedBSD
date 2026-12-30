/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebGL's layer under the JavaScript bindings: sessions, contexts, their
 * drawing buffers and the shared images that carry what they drew to the
 * page.  It draws with zedBSD's EGL and OpenGL ES, in a session of its own
 * for each origin and thread, so that a shader that loses one device leaves
 * the page's renderer alone.
 *
 * Every call on a session and on its contexts is made on the thread that
 * opened the session.
 */

#ifndef KEILAND_BROWSER_WEBGL_H
#define KEILAND_BROWSER_WEBGL_H

#include <GLES3/gl3.h>

#include <stddef.h>
#include <stdint.h>

/* The images one canvas turns over: one shown, one committed and one to draw into. */
#define WEBGL_IMAGES		3U

/* The most sessions of a process. */
#define WEBGL_SESSIONS		8U

/* The maker of shared images (gpu/share.h) and a shared image the page holds (paint/shared-image.h). */
struct gpu_share;
struct paint_shared_image;

/* One origin's drawing on one thread: an EGL display with a Vulkan device of its own. */
struct webgl_session;

/* One canvas's context. */
struct webgl_context;

/* What a page asks of its context, and what it was given. */
struct webgl_attributes {
	int alpha;
	int depth;
	int stencil;
	int antialias;
	int premultiplied_alpha;
	int preserve_drawing_buffer;
};

/*
 * Opens the session of an origin on the calling thread, or takes one more
 * hold of the one that is open.  Every call on the session and its contexts
 * is made on that thread.  Reports 0, ENOTSUP when EGL cannot give this
 * machine a device, EBUSY when WEBGL_SESSIONS are open, ENOMEM or EIO.
 */
int webgl_session_open(struct gpu_share *share, const char *origin, struct webgl_session **session);
void webgl_session_close(struct webgl_session *session);

/*
 * Makes a context of WebGL 1 or 2 and its drawing buffer.  The session lives
 * until its contexts are gone.  Reports 0, ENOTSUP (no such version, or a
 * device that cannot share images with the page's), ENOMEM or EIO.
 */
int webgl_context_create(struct webgl_session *session, unsigned version, const struct webgl_attributes *wanted, uint32_t width, uint32_t height, struct webgl_context **context);
void webgl_context_destroy(struct webgl_context *context);

/* The attributes and the size the context really has. */
void webgl_context_attributes(const struct webgl_context *context, struct webgl_attributes *attributes);
void webgl_context_size(const struct webgl_context *context, uint32_t *width, uint32_t *height);

/* Gives the drawing buffer a new size, its contents cleared.  0, ENOMEM or EIO (the context is lost). */
int webgl_context_resize(struct webgl_context *context, uint32_t width, uint32_t height);

/*
 * Makes the picture drawn so far a shared image the page may show, held once
 * for the caller (paint_shared_image_drop).  Reports 0, EALREADY when nothing
 * was drawn since the last one, EAGAIN when every image is still in use (the
 * drawing stays, to be presented later), ENOMEM, or EIO (lost).
 */
int webgl_context_present(struct webgl_context *context, struct paint_shared_image **image);

/* Whether the context is lost. */
int webgl_context_lost(const struct webgl_context *context);

/* The errors WebGL has and OpenGL ES has not. */
#define WEBGL_CONTEXT_LOST_WEBGL	0x9242U

/* Pixel storage a page sets that OpenGL ES has not. */
#define WEBGL_UNPACK_FLIP_Y			0x9240U
#define WEBGL_UNPACK_PREMULTIPLY_ALPHA		0x9241U
#define WEBGL_UNPACK_COLORSPACE_CONVERSION	0x9243U
#define WEBGL_BROWSER_DEFAULT			0x9244U

/* What kinds of object a page makes. */
enum webgl_kind {
	WEBGL_BUFFER = 1,
	WEBGL_SHADER,
	WEBGL_PROGRAM,
	WEBGL_TEXTURE,
	WEBGL_FRAMEBUFFER,
	WEBGL_RENDERBUFFER
};

/*
 * One object a page made.  holds counts who has it: the page's wrapper, the
 * bindings of the context, and other objects (a program its shaders).  The
 * context is NULL once it went; deleted is set by the page's delete call.
 * An object of a kind with more to know starts with this structure.
 */
struct webgl_object {
	enum webgl_kind kind;
	GLuint name;
	unsigned holds;
	int deleted;
	struct webgl_context *context;
	struct webgl_object *next;
	struct webgl_object *previous;
};

/* What a query gives: of which kind, count values in the array of that kind, a string or an object. */
enum webgl_value_kind {
	WEBGL_VALUE_NULL = 0,
	WEBGL_VALUE_BOOL,
	WEBGL_VALUE_INT,
	WEBGL_VALUE_UINT,
	WEBGL_VALUE_FLOAT,
	WEBGL_VALUE_BOOLS,
	WEBGL_VALUE_INTS,
	WEBGL_VALUE_UINTS,
	WEBGL_VALUE_FLOATS,
	WEBGL_VALUE_STRING,
	WEBGL_VALUE_OBJECT
};

/*
 * The answer of one query.  Booleans are 0 or 1 in integers; a single value
 * is the first of its array.  A string lives as long as the library, and no
 * hold is taken of an object.
 */
struct webgl_value {
	enum webgl_value_kind kind;
	unsigned count;
	union {
		int32_t integers[16];
		uint32_t unsigneds[16];
		float floats[16];
		const char *string;
		struct webgl_object *object;
	} as;
};

/* Called for a call refused: the function's WebGL name, the error and why.  message is the callee's to copy. */
typedef void webgl_report(void *owner, const char *function, GLenum error, const char *message);
void webgl_context_report(struct webgl_context *context, webgl_report *report, void *owner);

/*
 * The calls of the page.  A lost context does nothing for any of them and
 * records no error (getError tells of the loss once).  A call refused leaves
 * the state as it was.
 */
GLenum webgl_get_error(struct webgl_context *context);
void webgl_get_parameter(struct webgl_context *context, GLenum parameter, struct webgl_value *value);
int webgl_is_enabled(struct webgl_context *context, GLenum capability);
void webgl_clear(struct webgl_context *context, GLbitfield mask);

void webgl_enable(struct webgl_context *context, GLenum capability);
void webgl_disable(struct webgl_context *context, GLenum capability);
void webgl_blend_color(struct webgl_context *context, GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
void webgl_blend_equation(struct webgl_context *context, GLenum mode);
void webgl_blend_equation_separate(struct webgl_context *context, GLenum rgb, GLenum alpha);
void webgl_blend_func(struct webgl_context *context, GLenum source, GLenum destination);
void webgl_blend_func_separate(struct webgl_context *context, GLenum source_rgb, GLenum destination_rgb, GLenum source_alpha, GLenum destination_alpha);
void webgl_clear_color(struct webgl_context *context, GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
void webgl_clear_depth(struct webgl_context *context, GLfloat depth);
void webgl_clear_stencil(struct webgl_context *context, GLint stencil);
void webgl_color_mask(struct webgl_context *context, GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
void webgl_depth_mask(struct webgl_context *context, GLboolean flag);
void webgl_cull_face(struct webgl_context *context, GLenum mode);
void webgl_front_face(struct webgl_context *context, GLenum mode);
void webgl_depth_func(struct webgl_context *context, GLenum function);
void webgl_depth_range(struct webgl_context *context, GLfloat near_value, GLfloat far_value);
void webgl_hint(struct webgl_context *context, GLenum target, GLenum mode);
void webgl_line_width(struct webgl_context *context, GLfloat width);
void webgl_pixel_storei(struct webgl_context *context, GLenum parameter, GLint value);
void webgl_polygon_offset(struct webgl_context *context, GLfloat factor, GLfloat units);
void webgl_sample_coverage(struct webgl_context *context, GLfloat value, GLboolean invert);
void webgl_scissor(struct webgl_context *context, GLint x, GLint y, GLsizei width, GLsizei height);
void webgl_viewport(struct webgl_context *context, GLint x, GLint y, GLsizei width, GLsizei height);
void webgl_stencil_func(struct webgl_context *context, GLenum function, GLint reference, GLuint mask);
void webgl_stencil_func_separate(struct webgl_context *context, GLenum face, GLenum function, GLint reference, GLuint mask);
void webgl_stencil_mask(struct webgl_context *context, GLuint mask);
void webgl_stencil_mask_separate(struct webgl_context *context, GLenum face, GLuint mask);
void webgl_stencil_op(struct webgl_context *context, GLenum fail, GLenum depth_fail, GLenum pass);
void webgl_stencil_op_separate(struct webgl_context *context, GLenum face, GLenum fail, GLenum depth_fail, GLenum pass);

/*
 * Takes and lets go a hold of an object; the page's thread only.  The last one
 * lets the object go, after its context too.
 */
void webgl_object_retain(struct webgl_object *object);
void webgl_object_drop(struct webgl_object *object);

/*
 * Buffers and vertex attributes.  A lost context does nothing for any of them
 * (those that give a value give NULL, 0 or nothing).
 */

/* The divisor query of WebGL 2 and of the extension of WebGL 1. */
#define WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR	0x88FEU

struct webgl_object *webgl_create_buffer(struct webgl_context *context);
void webgl_delete_buffer(struct webgl_context *context, struct webgl_object *buffer);
int webgl_is_buffer(struct webgl_context *context, struct webgl_object *buffer);
void webgl_bind_buffer(struct webgl_context *context, GLenum target, struct webgl_object *buffer);

/* bufferData with a size: the bytes are 0. */
void webgl_buffer_data_size(struct webgl_context *context, GLenum target, int64_t size, GLenum usage);

/* bufferData and bufferSubData with bytes.  data is NULL only for the page's null; empty bytes come with a pointer that is not NULL. */
void webgl_buffer_data(struct webgl_context *context, GLenum target, const void *data, size_t bytes, GLenum usage);
void webgl_buffer_sub_data(struct webgl_context *context, GLenum target, int64_t offset, const void *data, size_t bytes);
void webgl_get_buffer_parameter(struct webgl_context *context, GLenum target, GLenum parameter, struct webgl_value *value);

void webgl_enable_vertex_attrib_array(struct webgl_context *context, GLuint index);
void webgl_disable_vertex_attrib_array(struct webgl_context *context, GLuint index);
void webgl_vertex_attrib_pointer(struct webgl_context *context, GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, int64_t offset);
void webgl_vertex_attrib_divisor(struct webgl_context *context, GLuint index, GLuint divisor);

/*
 * vertexAttrib1f to vertexAttrib4fv: function is the WebGL name the page
 * called, components how many numbers it takes and count how many values has.
 */
void webgl_vertex_attrib_floats(struct webgl_context *context, const char *function, GLuint index, unsigned components, const GLfloat *values, size_t count);
void webgl_get_vertex_attrib(struct webgl_context *context, GLuint index, GLenum parameter, struct webgl_value *value);
int64_t webgl_get_vertex_attrib_offset(struct webgl_context *context, GLuint index, GLenum parameter);

#endif
