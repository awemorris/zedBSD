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
 * for each origin and agent, so that a shader that loses one device leaves
 * the page's renderer alone.
 *
 * The calls on a session and on its contexts are made by one thread at a time.
 * Threads that take turns (those of one agent, whose scripts reach each
 * other's canvases) each call webgl_thread_leave at the end of a turn: a
 * context is current on one thread at most, and a thread that kept one would
 * go on naming it after another thread ended it.
 */

#ifndef KEILAND_BROWSER_WEBGL_H
#define KEILAND_BROWSER_WEBGL_H

#include "gpu/session.h"

#include <GLES3/gl3.h>

#include <stddef.h>
#include <stdint.h>

/* The images one canvas turns over: one shown, one committed and one to draw into. */
#define WEBGL_IMAGES		3U

/* The most sessions of a process, which it shares with the other GPU sessions (gpu/session.h). */
#define WEBGL_SESSIONS		GPU_SESSIONS

/* The maker of shared images (gpu/share.h) and a shared image the page holds (paint/shared-image.h). */
struct gpu_share;
struct paint_shared_image;

/* One origin's drawing for one agent: an EGL display with a Vulkan device of its own. */
struct webgl_session;

/* One canvas's context. */
struct webgl_context;

/*
 * The extensions a context may have, in the order getSupportedExtensions
 * names them; WEBGL_EXTENSIONS is their count.
 */
enum webgl_extension {
	WEBGL_EXT_LOSE,
	WEBGL_EXT_VERTEX_ARRAY,
	WEBGL_EXT_INDEX_UINT,
	WEBGL_EXT_INSTANCED,
	WEBGL_EXT_DERIVATIVES,
	WEBGL_EXT_MINMAX,
	WEBGL_EXT_ANISOTROPIC,
	WEBGL_EXT_RENDERER_INFO,
	WEBGL_EXT_FLOAT,
	WEBGL_EXT_FLOAT_LINEAR,
	WEBGL_EXT_HALF_FLOAT,
	WEBGL_EXT_HALF_FLOAT_LINEAR,
	WEBGL_EXT_TEXTURE_LOD,
	WEBGL_EXT_FRAG_DEPTH,
	WEBGL_EXT_COLOR_FLOAT,
	WEBGL_EXT_COLOR_HALF_FLOAT,
	WEBGL_EXT_FLOAT_BLEND,
	WEBGL_EXT_DEPTH_TEXTURE,
	WEBGL_EXT_DRAW_BUFFERS,
	WEBGL_EXTENSIONS
};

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
 * Opens the session of an origin for an agent, or takes one more hold of the
 * one that is open.  agent is only compared, never read; the calls of one
 * agent's session are made by one thread at a time.  Reports 0, ENOTSUP when
 * EGL cannot give this machine a device or the program gave no threads, EBUSY
 * when the process's GPU sessions are all taken, EPERM for a site refused one
 * after a loss, ENOMEM or EIO.
 */
int webgl_session_open(struct gpu_share *share, const void *agent, const char *origin, struct webgl_session **session);
void webgl_session_close(struct webgl_session *session);

/* Leaves the calling thread without a current context, so that another thread may call or end any of them. */
void webgl_thread_leave(void);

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
 * The picture drawn so far, given to the page as a shared image in two steps
 * that do not wait for the device.  begin copies it and submits the copy: 0,
 * EALREADY when nothing was drawn since the last one, EBUSY when a picture
 * still runs, EAGAIN when every image is still in use (the drawing stays, to
 * be presented later), ENOMEM, or EIO (lost).  take gives the picture once the
 * device finished it, held once for the caller (paint_shared_image_drop): 0,
 * EALREADY when none was begun (or it went with the drawing buffer), EBUSY
 * while it runs, or EIO.
 */
int webgl_context_present_begin(struct webgl_context *context);
int webgl_context_present_take(struct webgl_context *context, struct paint_shared_image **image);

/*
 * As begin and take, waiting for the device (and a little for the page to let
 * an image go): for the tests and the paths that need the picture now.  A
 * picture still running is given when nothing was drawn after it, else let go.
 * Reports 0, EALREADY, EAGAIN, ENOMEM or EIO.
 */
int webgl_context_present(struct webgl_context *context, struct paint_shared_image **image);

/*
 * What happened to the drawing buffer's picture.  pending tells whether
 * something was drawn since it was last shown or taken.  shown: it was given
 * to the page, and a buffer that is not preserved is cleared before the next
 * use.  taken: it was given away, and every attachment is cleared before the
 * next use, whatever the attributes say.
 */
int webgl_context_pending(const struct webgl_context *context);
void webgl_context_shown(struct webgl_context *context);
void webgl_context_taken(struct webgl_context *context);

/*
 * The loss of a context.  lost tells whether it is, device_lost whether the
 * session's device went, which takes every context of the session.  lose
 * takes this context alone, by the page's request: its drawing buffer and its
 * objects' memory go (the page keeps the pictures it shows); it does nothing
 * to a lost one.
 */
int webgl_context_lost(const struct webgl_context *context);
int webgl_context_device_lost(const struct webgl_context *context);
void webgl_context_lose(struct webgl_context *context);

/*
 * Memory.  A call that needs more GPU memory than the process may hold is
 * refused with OUT_OF_MEMORY and changes nothing.  short tells whether a call
 * was refused for memory before it changed anything since it was last asked,
 * and forgets it; with defer set such a call records no error, so that its
 * caller may collect its heap and run it again.  bytes are those of the
 * drawing buffer and of the images that show it.
 */
int webgl_context_short(struct webgl_context *context);
void webgl_context_defer_short(struct webgl_context *context, int defer);
size_t webgl_context_bytes(const struct webgl_context *context);

/*
 * Gives back the memory of the objects that went since the context was last
 * used, which does not count as a use; for a context that lives.
 */
void webgl_context_collect(struct webgl_context *context);

/* When a context was last drawn with, read or set: a number larger than that of one used before it. */
uint64_t webgl_context_used(const struct webgl_context *context);

/* Whether a context has an extension, and the page's turning it on (getExtension). */
int webgl_extension_offered(const struct webgl_context *context, enum webgl_extension extension);
void webgl_extension_enable(struct webgl_context *context, enum webgl_extension extension);
void webgl_extension_expired(struct webgl_context *context, const char *function);

/* The errors WebGL has and OpenGL ES has not. */
#define WEBGL_CONTEXT_LOST_WEBGL	0x9242U

/* Pixel storage a page sets that OpenGL ES has not. */
#define WEBGL_UNPACK_FLIP_Y			0x9240U
#define WEBGL_UNPACK_PREMULTIPLY_ALPHA		0x9241U
#define WEBGL_UNPACK_COLORSPACE_CONVERSION	0x9243U
#define WEBGL_BROWSER_DEFAULT			0x9244U

/* The names of WEBGL_debug_renderer_info's strings. */
#define WEBGL_UNMASKED_VENDOR		0x9245U
#define WEBGL_UNMASKED_RENDERER		0x9246U

/* What kinds of object a page makes. */
enum webgl_kind {
	WEBGL_BUFFER = 1,
	WEBGL_SHADER,
	WEBGL_PROGRAM,
	WEBGL_TEXTURE,
	WEBGL_FRAMEBUFFER,
	WEBGL_RENDERBUFFER,
	WEBGL_VERTEX_ARRAY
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
	void *wrapper;	/* the page's object for this one, the bindings' to set and clear; NULL without one */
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
 * records no error (getError tells of the loss once); its create calls give an
 * object of no GL name, already deleted.  A call refused leaves the state as it
 * was.
 */
GLenum webgl_get_error(struct webgl_context *context);

/* Records INVALID_VALUE for a name with a zero character, which no call here can take: function is the WebGL name the page called. */
void webgl_refuse_name(struct webgl_context *context, const char *function);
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
 * Shaders and programs.  Both live on after their delete while something uses
 * them: a shader while a program has it, a program while it is in use.  A
 * call on one that is gone records INVALID_VALUE, one of another context
 * INVALID_OPERATION.
 */

/* An active attribute or uniform; name is the caller's to free. */
struct webgl_active {
	char *name;
	GLenum type;
	GLint size;
};

/* A new shader of a type, or NULL.  Its one hold is the caller's (webgl_object_drop). */
struct webgl_object *webgl_create_shader(struct webgl_context *context, GLenum type);
void webgl_delete_shader(struct webgl_context *context, struct webgl_object *shader);
int webgl_is_shader(struct webgl_context *context, const struct webgl_object *shader);

/* Keeps the source (bytes of it, any character); compile gives it to the compiler. */
void webgl_shader_source(struct webgl_context *context, struct webgl_object *shader, const char *source, size_t bytes);
void webgl_compile_shader(struct webgl_context *context, struct webgl_object *shader);

/* The source kept (the layer's, until the next source or the shader goes) and a copy of the log (the caller frees it); NULL for no answer. */
const char *webgl_get_shader_source(struct webgl_context *context, struct webgl_object *shader, size_t *bytes);
char *webgl_get_shader_info_log(struct webgl_context *context, struct webgl_object *shader);
void webgl_get_shader_parameter(struct webgl_context *context, struct webgl_object *shader, GLenum parameter, struct webgl_value *value);

/* range has room for two numbers.  1 when answered. */
int webgl_get_shader_precision_format(struct webgl_context *context, GLenum type, GLenum precision, GLint *range, GLint *bits);

/* A new program, or NULL; its one hold is the caller's. */
struct webgl_object *webgl_create_program(struct webgl_context *context);
void webgl_delete_program(struct webgl_context *context, struct webgl_object *program);
int webgl_is_program(struct webgl_context *context, const struct webgl_object *program);
void webgl_attach_shader(struct webgl_context *context, struct webgl_object *program, struct webgl_object *shader);
void webgl_detach_shader(struct webgl_context *context, struct webgl_object *program, struct webgl_object *shader);

/* The shaders attached, at most two, no hold taken.  1 when answered. */
int webgl_get_attached_shaders(struct webgl_context *context, struct webgl_object *program, struct webgl_object **shaders, unsigned *count);
void webgl_link_program(struct webgl_context *context, struct webgl_object *program);

/* A NULL program leaves none in use. */
void webgl_use_program(struct webgl_context *context, struct webgl_object *program);
void webgl_validate_program(struct webgl_context *context, struct webgl_object *program);
void webgl_get_program_parameter(struct webgl_context *context, struct webgl_object *program, GLenum parameter, struct webgl_value *value);
char *webgl_get_program_info_log(struct webgl_context *context, struct webgl_object *program);

/* The attributes of a program. */
void webgl_bind_attrib_location(struct webgl_context *context, struct webgl_object *program, GLuint index, const char *name);
GLint webgl_get_attrib_location(struct webgl_context *context, struct webgl_object *program, const char *name);

/* 1 when active holds the one at the index. */
int webgl_get_active_attrib(struct webgl_context *context, struct webgl_object *program, GLuint index, struct webgl_active *active);
int webgl_get_active_uniform(struct webgl_context *context, struct webgl_object *program, GLuint index, struct webgl_active *active);

/*
 * Where a uniform is: of which program, of which of its links, and which
 * element.  It belongs to its caller (the page's wrapper) and holds the
 * program; webgl_uniform_location_free lets both go.
 */
struct webgl_uniform_location;
void webgl_uniform_location_free(struct webgl_uniform_location *location);

/* A new location, or NULL when the program has no such uniform (with the error recorded when the call was refused). */
struct webgl_uniform_location *webgl_get_uniform_location(struct webgl_context *context, struct webgl_object *program, const char *name);
void webgl_get_uniform(struct webgl_context *context, struct webgl_object *program, const struct webgl_uniform_location *location, struct webgl_value *value);

/*
 * Sets a uniform of the current program: function is the WebGL name the page
 * called, components those of one element (1 to 4), and count how many
 * numbers values has.  one is nonzero for the calls that take their numbers
 * one by one.  A NULL location is ignored.
 */
void webgl_uniform_floats(struct webgl_context *context, const char *function, const struct webgl_uniform_location *location, unsigned components, int one, const GLfloat *values, size_t count);
void webgl_uniform_integers(struct webgl_context *context, const char *function, const struct webgl_uniform_location *location, unsigned components, int one, const GLint *values, size_t count);
void webgl_uniform_matrix(struct webgl_context *context, const char *function, const struct webgl_uniform_location *location, unsigned columns, int transpose, const GLfloat *values, size_t count);

/*
 * Buffers and vertex attributes.  A lost context does nothing for any of them
 * (those that give a value give NULL, 0 or nothing).
 */

/* The divisor query of WebGL 2 and of the extension of WebGL 1. */
#define WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR	0x88FEU

/* The vertex arrays of OES_vertex_array_object; webgl_expired_vertex_array is what an object of before a restore makes. */
struct webgl_object *webgl_create_vertex_array(struct webgl_context *context);
struct webgl_object *webgl_expired_vertex_array(struct webgl_context *context);
void webgl_delete_vertex_array(struct webgl_context *context, struct webgl_object *array);
int webgl_is_vertex_array(struct webgl_context *context, struct webgl_object *array);
void webgl_bind_vertex_array(struct webgl_context *context, struct webgl_object *array);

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

/*
 * The draws.  Nothing outside the bound buffers is ever read: a draw that
 * would is refused with INVALID_OPERATION and draws nothing.  The offset of
 * the indices is in bytes.
 */
void webgl_draw_arrays(struct webgl_context *context, GLenum mode, GLint first, GLsizei count);
void webgl_draw_elements(struct webgl_context *context, GLenum mode, GLsizei count, GLenum type, int64_t offset);
void webgl_draw_arrays_instanced(struct webgl_context *context, GLenum mode, GLint first, GLsizei count, GLsizei instances);
void webgl_draw_elements_instanced(struct webgl_context *context, GLenum mode, GLsizei count, GLenum type, int64_t offset, GLsizei instances);

/*
 * Textures.  A lost context does nothing for any of them (those that give a
 * value give NULL, 0 or nothing).  A texture keeps the target it was first
 * bound to.
 */

/* The page's bytes of an image: data is NULL only for the page's null, and element says what the view holds (GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_FLOAT, or 0 for another). */
struct webgl_bytes {
	const void *data;
	size_t count;		/* in bytes */
	GLenum element;
};

struct webgl_object *webgl_create_texture(struct webgl_context *context);
void webgl_delete_texture(struct webgl_context *context, struct webgl_object *texture);
int webgl_is_texture(struct webgl_context *context, const struct webgl_object *texture);
void webgl_active_texture(struct webgl_context *context, GLenum unit);
void webgl_bind_texture(struct webgl_context *context, GLenum target, struct webgl_object *texture);
void webgl_tex_parameter(struct webgl_context *context, const char *function, GLenum target, GLenum parameter, GLint value);
void webgl_get_tex_parameter(struct webgl_context *context, GLenum target, GLenum parameter, struct webgl_value *value);

/* The one float parameter of a texture, the anisotropy; every other name goes through the integer calls above. */
void webgl_tex_parameter_anisotropy(struct webgl_context *context, GLenum target, GLfloat value);
int webgl_get_tex_parameter_anisotropy(struct webgl_context *context, GLenum target, GLfloat *value);
void webgl_tex_image_2d(struct webgl_context *context, GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const struct webgl_bytes *bytes);
void webgl_tex_sub_image_2d(struct webgl_context *context, GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const struct webgl_bytes *bytes);
void webgl_generate_mipmap(struct webgl_context *context, GLenum target);

/*
 * A picture to upload: 0xAARRGGBB pixels, the top row first, their colours
 * not multiplied by alpha; pixels NULL is a transparent one.  settled is
 * nonzero for a picture whose colours and rows the page settled when it made
 * it: the unpack parameters are then not looked at, and multiplied says
 * whether its colours are uploaded multiplied.
 */
struct webgl_picture {
	const uint32_t *pixels;
	GLsizei width;
	GLsizei height;
	int settled;
	int multiplied;
};

void webgl_tex_image_picture(struct webgl_context *context, GLenum target, GLint level, GLint internal_format, GLenum format, GLenum type, const struct webgl_picture *picture);
void webgl_tex_sub_image_picture(struct webgl_context *context, GLenum target, GLint level, GLint x, GLint y, GLenum format, GLenum type, const struct webgl_picture *picture);

/* Records INVALID_VALUE for a source that has no picture now: function is the WebGL name the page called. */
void webgl_refuse_picture(struct webgl_context *context, const char *function);

/* Records OUT_OF_MEMORY for a source's picture too large to be made. */
void webgl_refuse_picture_size(struct webgl_context *context, const char *function);

/* Records INVALID_VALUE for a source with no size at all, and leaves the level of the call 0 by 0. */
void webgl_tex_image_sizeless(struct webgl_context *context, GLenum target, GLint level, GLint internal_format, GLenum format, GLenum type);
void webgl_tex_sub_image_sizeless(struct webgl_context *context, GLenum target, GLint level);

/* compressedTexImage2D and compressedTexSubImage2D: no compressed format is offered, so every one is refused. */
void webgl_compressed_refuse(struct webgl_context *context, const char *function, GLenum target);

/*
 * Framebuffers and renderbuffers.  A lost context does nothing for any of them
 * (those that give a value give NULL, 0 or nothing; checkFramebufferStatus
 * gives FRAMEBUFFER_UNSUPPORTED).  A NULL framebuffer is the drawing buffer.
 * A deleted texture or renderbuffer stays in the framebuffers not in use.
 */
struct webgl_object *webgl_create_framebuffer(struct webgl_context *context);
void webgl_delete_framebuffer(struct webgl_context *context, struct webgl_object *framebuffer);
int webgl_is_framebuffer(struct webgl_context *context, const struct webgl_object *framebuffer);
void webgl_bind_framebuffer(struct webgl_context *context, GLenum target, struct webgl_object *framebuffer);
GLenum webgl_check_framebuffer_status(struct webgl_context *context, GLenum target);
void webgl_framebuffer_texture_2d(struct webgl_context *context, GLenum target, GLenum attachment, GLenum face, struct webgl_object *texture, GLint level);
void webgl_framebuffer_renderbuffer(struct webgl_context *context, GLenum target, GLenum attachment, GLenum renderbuffer_target, struct webgl_object *renderbuffer);
void webgl_get_framebuffer_attachment_parameter(struct webgl_context *context, GLenum target, GLenum attachment, GLenum parameter, struct webgl_value *value);
/* drawBuffersWEBGL: function is the WebGL name the page called, count how many list has. */
void webgl_draw_buffers(struct webgl_context *context, const char *function, const GLenum *list, GLsizei count);
struct webgl_object *webgl_create_renderbuffer(struct webgl_context *context);
void webgl_delete_renderbuffer(struct webgl_context *context, struct webgl_object *renderbuffer);
int webgl_is_renderbuffer(struct webgl_context *context, const struct webgl_object *renderbuffer);
void webgl_bind_renderbuffer(struct webgl_context *context, GLenum target, struct webgl_object *renderbuffer);
void webgl_renderbuffer_storage(struct webgl_context *context, GLenum target, GLenum internal_format, GLsizei width, GLsizei height);
void webgl_get_renderbuffer_parameter(struct webgl_context *context, GLenum target, GLenum parameter, struct webgl_value *value);

/*
 * Reading back.  readPixels takes RGBA of unsigned bytes into the page's view
 * and leaves what lies outside what is read; copyTexImage2D and
 * copyTexSubImage2D copy what is drawn to into the bound texture.
 */

/* readPixels into the page's view: data is NULL for the page's null, count is in bytes, element as in struct webgl_bytes. */
void webgl_read_pixels(struct webgl_context *context, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *data, size_t count, GLenum element);
void webgl_copy_tex_image_2d(struct webgl_context *context, GLenum target, GLint level, GLenum internal_format, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
void webgl_copy_tex_sub_image_2d(struct webgl_context *context, GLenum target, GLint level, GLint to_x, GLint to_y, GLint x, GLint y, GLsizei width, GLsizei height);

/*
 * Reads the whole drawing buffer (not a framebuffer of the page's) for the
 * browser: RGBA bytes with the lowest row first, width times height of the
 * drawing buffer.  The page's state, errors and picture are left as they are.
 * 0, EINVAL when bytes is too few, or EIO when the context is lost or the
 * pixels cannot be read.
 */
int webgl_read_picture(struct webgl_context *context, unsigned char *rgba, size_t bytes);

/* About how many bytes an object keeps outside the page's heap; 0 for one that keeps none (any more). */
uint64_t webgl_object_bytes(const struct webgl_object *object);

#endif
