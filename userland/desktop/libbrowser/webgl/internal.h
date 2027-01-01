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
 * One origin's drawing for one agent.  It lives while it is held (opens not
 * yet closed) or a context of it does.  A lost session stays for its
 * contexts; once nothing holds it, a new open makes another.
 */
struct webgl_session {
	/* The display of this session alone (its key is its place in the table plus one), the config and a 1x1 pbuffer to record into, of unwaited swaps. */
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;

	/* The maker of the images, the origin's own copy and the agent whose threads draw, one at a time (only compared, never read). */
	struct gpu_share *share;
	char *origin;
	const void *agent;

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

	/* The bytes counted for the buffer and for the images that show it (memory.c). */
	uint64_t taken;
};

/* The most texture units and vertex attributes a page is told of. */
#define WEBGL_UNITS		16

/*
 * What a page has bound, all NULL until the calls that bind are made.  Each
 * binding holds its object.
 */
struct webgl_bindings {
	struct webgl_object *array_buffer;
	struct webgl_object *vertex_array;	/* NULL for the default arrays */
	struct webgl_object *program;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	struct webgl_object *texture_2d[WEBGL_UNITS];
	struct webgl_object *texture_cube[WEBGL_UNITS];
};

/*
 * The limits of the device, asked of OpenGL ES once when the context is made
 * and answered from here afterwards.
 */
struct webgl_limits {
	GLint texture_size;
	GLint cube_map_size;
	GLint renderbuffer_size;
	GLint viewport[2];
	GLint vertex_attributes;
	GLint vertex_uniform_vectors;
	GLint fragment_uniform_vectors;
	GLint varying_vectors;
	GLint texture_units;
	GLint combined_units;
	GLint vertex_units;
	GLint subpixel_bits;
	GLfloat line_width_range[2];
	GLfloat point_size_range[2];

	/* The largest index a draw of an indexed buffer may name. */
	uint32_t largest_index;

	/* The most colours WEBGL_draw_buffers may give a framebuffer, at most WEBGL_COLOURS; 0 without OpenGL ES 3. */
	GLint draw_buffers;

	/* The most anisotropy a texture takes, on a device that filters so. */
	GLfloat anisotropy;
};

/* The GL name of an object that went, to be deleted when its context is next used, with the bytes counted for it. */
struct webgl_dead {
	enum webgl_kind kind;
	GLuint name;
	uint64_t bytes;
};

/*
 * The bits of device_extensions: anisotropic filtering, float and half float
 * textures and their linear filtering, drawing into floats (found by a try,
 * not by a name) and into half floats, blending into floats, and colour
 * attachments that blend and mask each alone.
 */
#define WEBGL_DEVICE_ANISOTROPY		0x01U
#define WEBGL_DEVICE_FLOAT		0x02U
#define WEBGL_DEVICE_FLOAT_LINEAR	0x04U
#define WEBGL_DEVICE_HALF		0x08U
#define WEBGL_DEVICE_HALF_LINEAR	0x10U
#define WEBGL_DEVICE_COLOR_FLOAT	0x20U
#define WEBGL_DEVICE_COLOR_HALF		0x40U
#define WEBGL_DEVICE_FLOAT_BLEND	0x80U
#define WEBGL_DEVICE_INDEPENDENT_BLEND	0x100U

/* The most levels a texture has (a side of 16384), and the faces. */
#define WEBGL_LEVELS	15
#define WEBGL_FACES	6

/* What one level of a texture's face is, as the last call that made it left it; none while defined is 0. */
struct webgl_texture_level {
	int defined;
	GLsizei width;
	GLsizei height;
	GLenum format;
	GLenum type;
};

/*
 * A texture.  The layer keeps the table of its levels, which WebGL's checks
 * read, and the sampling the page set, so that neither is asked of OpenGL ES.
 */
struct webgl_texture {
	struct webgl_object object;
	GLenum target;		/* 0 until it is first bound */
	GLint min_filter;
	GLint mag_filter;
	GLint wrap_s;
	GLint wrap_t;
	uint64_t bytes;		/* of all the levels, as OpenGL ES keeps them */
	uint64_t taken;		/* the bytes counted for them (memory.c) */
	unsigned attached;	/* the places of framebuffers it is in; a deleted one keeps its name while any is */
	struct webgl_texture_level levels[WEBGL_FACES][WEBGL_LEVELS];	/* face 0 alone for a 2D one */

	/* Whether every level of the mipmap chain is there, as a draw last found it; not known after a level changes. */
	int chain_known;
	int chain_whole;
};

/* The most colour places of a framebuffer; all after the first are of WEBGL_draw_buffers. */
#define WEBGL_COLOURS	8U

/*
 * The places of a framebuffer.  The colour places after the first come last,
 * so that the others keep their numbers; WEBGL_PLACE_COLOR_1 is colour 1.
 */
enum webgl_place {
	WEBGL_PLACE_COLOR,
	WEBGL_PLACE_DEPTH,
	WEBGL_PLACE_STENCIL,
	WEBGL_PLACE_DEPTH_STENCIL,
	WEBGL_PLACE_COLOR_1,
	WEBGL_PLACES = WEBGL_PLACE_COLOR_1 + 7
};

/* What is attached to one place: object (held) is NULL, a texture or a renderbuffer; face is the texture's target. */
struct webgl_attachment {
	struct webgl_object *object;
	GLenum face;
	GLint level;
};

/*
 * A framebuffer of the page's.  The layer keeps what is in each place, which
 * decides whether it is complete, and gives OpenGL ES the same.
 */
struct webgl_framebuffer {
	struct webgl_object object;
	int bound_once;
	struct webgl_attachment places[WEBGL_PLACES];

	/* A bit for each colour (bit i colour i): in coloured when its place has something, in drawn when draw buffer i is not NONE. */
	unsigned coloured;
	unsigned drawn;
};

/*
 * A renderbuffer.  format is the one the page asked for, 0 while it has no
 * storage; its storage is cleared when made.
 */
struct webgl_renderbuffer {
	struct webgl_object object;
	int bound_once;
	GLenum format;
	GLsizei width;
	GLsizei height;
	uint64_t bytes;		/* as OpenGL ES keeps them */
	uint64_t taken;		/* the bytes counted for them (memory.c) */
	unsigned attached;	/* the places of framebuffers it is in; a deleted one keeps its name while any is */
};

/* The order of the sizes of the parts of a format: webgl_format_bits. */
#define WEBGL_BITS		6

/* What a buffer may be bound to; its first binding settles it for good. */
enum webgl_buffer_type {
	WEBGL_BUFFER_UNDECIDED = 0,
	WEBGL_BUFFER_INDICES,
	WEBGL_BUFFER_OTHER
};

/* How many ranges of a buffer of indices have their largest index kept. */
#define WEBGL_RANGES		8

/* A range of indices whose largest is known, until the buffer's bytes change. */
struct webgl_range {
	GLenum type;
	int restarts;		/* the type's largest index restarted a primitive */
	int none;		/* every index of it restarts */
	uint32_t count;
	uint32_t largest;
	uint64_t offset;
};

/*
 * A buffer.  copy is the layer's own copy of the bytes of a buffer of
 * indices (NULL for others and for no bytes), which a draw reads to know the
 * vertices it reaches; it always equals what OpenGL ES was given.  The
 * ranges drawn last keep what was read, the oldest giving way.
 */
struct webgl_buffer {
	struct webgl_object object;
	enum webgl_buffer_type type;
	uint64_t size;
	GLenum usage;
	unsigned char *copy;
	uint64_t taken;		/* the bytes counted for the store and the copy (memory.c) */
	struct webgl_range ranges[WEBGL_RANGES];
	unsigned range_count;
	unsigned range_next;
};

/* One vertex attribute's array.  buffer holds its object. */
struct webgl_vertex_attribute {
	struct webgl_object *buffer;
	int enabled;
	GLint size;
	GLenum type;
	GLboolean normalized;

	/* The stride and the offset as the page gave them, and the divisor. */
	GLsizei stride;
	uint64_t offset;
	GLuint divisor;

	/* The bytes of one element, those from one to the next, and what the shader sees it as (GL_FLOAT, GL_INT or GL_UNSIGNED_INT). */
	uint32_t bytes;
	uint32_t step;
	GLenum base;
};

/* What a vertex array object has: the buffer of the indices and the attributes. */
struct webgl_vertex_array {
	struct webgl_object *element_buffer;
	struct webgl_vertex_attribute attributes[WEBGL_UNITS];
};

/* A vertex array object of OES_vertex_array_object; it starts with the object. */
struct webgl_vertex_array_object {
	struct webgl_object object;
	struct webgl_vertex_array arrays;
	int bound;		/* isVertexArray is false before the first bind */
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
	int rasterizer_discard;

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

	/* The hints. */
	GLenum generate_mipmap_hint;
	GLenum fragment_derivative_hint;

	/* How pixels are read and written; the last three are the layer's own, which OpenGL ES has not. */
	GLint pack_alignment;
	GLint unpack_alignment;
	int unpack_flip_y;
	int unpack_premultiply_alpha;
	GLenum unpack_colorspace_conversion;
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

	/* What the page has bound, and the limits of the device. */
	struct webgl_bindings bindings;
	struct webgl_limits limits;

	/* The extensions of shaders the page enabled (GL_WEB_SHADER_*_BIT_ZEDBSD), and the number of the last link of any of its programs. */
	GLbitfield shader_extensions;
	uint64_t link_serial;

	/* The arrays the page has without a vertex array object, and those in use. */
	struct webgl_vertex_array default_arrays;
	struct webgl_vertex_array *arrays;

	/* The value of each attribute whose array is off, and what it was set as (GL_FLOAT, GL_INT or GL_UNSIGNED_INT). */
	GLfloat current[WEBGL_UNITS][4];
	GLenum current_base[WEBGL_UNITS];

	/* Whether WebGL 1's extension of instanced arrays is on. */
	int instanced_arrays;

	/* Whether WebGL 1's extension of indices of 32 bits is on. */
	int element_index_uint;

	/* Whether WebGL 1's extension of vertex array objects is on. */
	int vertex_arrays;

	/* Whether WebGL 1's extension of the minimum and maximum blend equations is on. */
	int blend_minmax;

	/* Whether WebGL 1's extension of anisotropic filtering, and that of the renderer's names, are on. */
	int anisotropic;
	int renderer_info;

	/* Whether WebGL 1's extensions of float and half float textures, and those of their linear filtering, are on. */
	int float_textures;
	int float_linear;
	int half_textures;
	int half_linear;

	/* Whether WebGL 1's extensions of drawing into floats and half floats, and of blending into floats, are on. */
	int color_float;
	int color_half_float;
	int float_blend;

	/* Whether WebGL 1's extension of depth textures is on. */
	int depth_textures;

	/*
	 * The colours a framebuffer of the page's may hold: 1 until
	 * WEBGL_draw_buffers is on, then the device's most.  back_drawn says
	 * whether the drawing buffer's one draw buffer is BACK (else NONE).
	 */
	unsigned colours;
	int back_drawn;

	/* What the device's OpenGL ES lists that an extension of the page needs (WEBGL_DEVICE_*), read once when the context is made. */
	unsigned device_extensions;

	/* The units whose texture a draw has taken off OpenGL ES (samplers.c), a bit each; 0 between calls. */
	uint32_t hidden_2d;
	uint32_t hidden_cube;

	/* About how many bytes the calls left in the recording since it was last submitted (webgl_context_spend). */
	uint64_t spent;

	/* About how much work, in pixels drawn, they give the device (webgl_context_spend). */
	uint64_t work;

	/*
	 * The bytes of GPU memory counted for the context, those of names that
	 * could not be kept to delete (both memory.c and object.c), whether a
	 * call was refused for memory before it changed anything, and whether
	 * that refusal is left for the caller to report.
	 */
	uint64_t held;
	uint64_t orphaned;
	int memory_short;
	int defer_short;

	/* When it was last used: a count over the process, which orders its contexts. */
	uint64_t used;

	/* The errors not yet asked for (one bit a kind), the reports made, and whether the loss was told. */
	unsigned errors;
	unsigned reports;
	int lost_told;

	/* Whether this context alone was lost, by the page's request: its OpenGL ES context is gone. */
	int lost;

	/* Whom a refused call is told to, if anyone. */
	webgl_report *report;
	void *report_owner;

	/* The objects the page made and not yet let go, and the GL names of those that went. */
	struct webgl_object *objects;
	struct webgl_dead *dead;
	size_t dead_count;
	size_t dead_capacity;

	/* The image a picture submitted and not yet taken runs into (-1: none), and the fence after the copy (NULL once waited for). */
	int flying;
	GLsync flying_sync;

	/* The copy's program, vertex array and buffer, made at the first picture. */
	GLuint program;
	GLuint vertex_array;
	GLuint vertex_buffer;
	GLint mode_location;
};

/*
 * One active uniform of a linked program, as the last link left it: its name
 * without "[0]", whether it is an array, its type and length, and the place
 * OpenGL ES gave its first element (-1: a built-in one, which none sets).
 * units holds the texture unit of each element of a sampler, as the uniform
 * calls left it (0 after a link), and is NULL for others.
 */
struct webgl_uniform {
	char *name;
	int array;
	GLenum type;
	GLint size;
	GLint location;
	GLint *units;
};

/* One active attribute of a linked program. */
struct webgl_attribute {
	char *name;
	GLenum type;
	GLint size;
	GLint location;
};

/*
 * The generic attributes a linked program reads, by location: used says
 * whether, base what the shader sees it as (GL_FLOAT, GL_INT or
 * GL_UNSIGNED_INT).  A matrix takes a place a column, an array one an element.
 */
struct webgl_inputs {
	int used[WEBGL_UNITS];
	GLenum base[WEBGL_UNITS];
};

/*
 * What a program's last link gave.  serial is new at every link, also a
 * failed one, so that the uniform places of the earlier links are known;
 * the tables are empty unless linked.
 */
struct webgl_link {
	uint64_t serial;
	int linked;
	unsigned outputs;	/* bit i draw buffer i: what the fragment shader writes */
	struct webgl_uniform *uniforms;
	unsigned uniform_count;
	struct webgl_attribute *attributes;
	unsigned attribute_count;
};

/*
 * The programs (program.c).  webgl_program_link readies the context and gives
 * the link of a program the page may still use, else NULL (the error is
 * recorded); webgl_program_current_link that of the program in use, or NULL;
 * webgl_program_name_in_use the GL name to draw with (0: none can);
 * webgl_program_ready whether a draw can use the program in use.  The two ends
 * are what a shader or a program does when its last hold goes.
 */
struct webgl_link *webgl_program_link(struct webgl_context *context, struct webgl_object *program, const char *function);
struct webgl_link *webgl_program_current_link(const struct webgl_context *context);
GLuint webgl_program_name_in_use(const struct webgl_context *context);
int webgl_program_ready(const struct webgl_context *context);
void webgl_shader_end(struct webgl_object *object);
void webgl_program_end(struct webgl_object *object);

/* The inputs of the current program, or NULL when it cannot draw (program.c). */
const struct webgl_inputs *webgl_program_inputs(struct webgl_context *context);

/* The names of attributes and uniforms (uniform.c): whether WebGL lets one be given (else INVALID_VALUE), and whether it is one of the reserved. */
int webgl_name_check(struct webgl_context *context, const char *name, const char *function);
int webgl_name_reserved(const char *name);

/*
 * The session of a context (session.c): made current, released, its recording
 * submitted (left to run) or flushed (waited for), marked lost (with every
 * context of it), and freed when nothing holds it.
 */
int webgl_session_current(struct webgl_context *context);
int webgl_session_submit(struct webgl_session *session);
void webgl_session_lose(struct webgl_session *session);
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

/*
 * Around the layer's own calls of OpenGL ES (state.c): begin keeps the errors
 * the page's calls recorded and lets nothing discard the layer's drawing;
 * end puts the page's state back and reads away the layer's own errors.
 */
void webgl_state_layer_begin(struct webgl_context *context);
void webgl_state_layer_end(struct webgl_context *context);

/* The place that says whether a capability of the page's is on, or NULL when there is no such one (state.c). */
int *webgl_state_capability(struct webgl_context *context, GLenum capability);

/* Whether the stencil test really runs: the page's, unless the drawing buffer has no stencil (state.c). */
int webgl_state_stencil_tested(const struct webgl_context *context);

/* Remembers an error of a WebGL call and reports it (error.c). */
void webgl_error(struct webgl_context *context, const char *function, GLenum error, const char *message);

/* Moves the errors OpenGL ES recorded for the page's calls into the context's (error.c). */
void webgl_error_gather(struct webgl_context *context);

/* vertex-array.c: the page's vertex arrays. */
GLuint webgl_vertex_array_name(const struct webgl_context *context);
int webgl_arrays_hold_elsewhere(const struct webgl_context *context, const struct webgl_object *buffer);
void webgl_vertex_array_end(struct webgl_object *object);

/* extension.c: what the page's extensions let the context do. */
int webgl_derivative_hint_exists(const struct webgl_context *context);

/* Makes an object of a kind (bytes: the size of the structure that starts with it) with one hold, for a GL name.  NULL without memory. */
struct webgl_object *webgl_object_make(struct webgl_context *context, enum webgl_kind kind, size_t bytes, GLuint name);

/* Whether a call may use the object: of the kind, this context's and not deleted.  Else reports INVALID_OPERATION. */
int webgl_object_check(struct webgl_context *context, const struct webgl_object *object, enum webgl_kind kind, const char *function);

/* Lets the GL names of the objects that went while the context was not in use go; webgl_context_begin calls it. */
void webgl_object_collect(struct webgl_context *context);

/*
 * The textures (texture.c).  webgl_texture_image_target tells whether a
 * target names one image (2D or a cube face); webgl_texture_bound gives the
 * texture bound to a target, which may be a face, and records the error
 * without one; webgl_texture_level_count and webgl_texture_image_check are
 * the checks of a new image; the level calls read and write the table; and
 * webgl_texture_power tells whether level 0 has sides of powers of two.
 */
int webgl_texture_image_target(GLenum target);
struct webgl_texture *webgl_texture_bound(struct webgl_context *context, GLenum target, const char *function);
GLint webgl_texture_level_count(const struct webgl_context *context, GLenum target);
int webgl_texture_image_check(struct webgl_context *context, const char *function, GLenum target, GLint level, GLsizei width, GLsizei height, GLint border);
const struct webgl_texture_level *webgl_texture_level_find(const struct webgl_texture *texture, GLenum target, GLint level);
void webgl_texture_level_set(struct webgl_texture *texture, GLenum target, GLint level, GLsizei width, GLsizei height, GLenum format, GLenum type);
int webgl_texture_power(const struct webgl_texture *texture);

/*
 * Depth textures (texture.c): whether a format is DEPTH_COMPONENT or
 * DEPTH_STENCIL, whether level 0 of a texture is of one, and the filters
 * OpenGL ES is given for a texture bound to its target, which are nearest for
 * a depth one whatever the page set (the context is current).
 */
int webgl_depth_format(GLenum format);
int webgl_texture_depth(const struct webgl_texture *texture);
void webgl_texture_filters_give(const struct webgl_texture *texture);

/*
 * The samplers of a draw (samplers.c): begin checks the textures the program
 * in use samples (0 with the error recorded when the draw may not be made)
 * and takes off those that read black, which end puts back.
 */
int webgl_samplers_begin(struct webgl_context *context, const char *function);
void webgl_samplers_end(struct webgl_context *context);

/*
 * The framebuffers (framebuffer.c).  webgl_framebuffer_usable tells whether
 * the framebuffer in use can be drawn to and read, else records
 * INVALID_FRAMEBUFFER_OPERATION (the context is current);
 * webgl_framebuffer_extent and webgl_framebuffer_colour give the size and the
 * colour format (GL_RGBA, GL_RGB, or 0 without one) of what is drawn to and
 * read now, webgl_framebuffer_colour_type the type that colour is kept in
 * (GL_UNSIGNED_BYTE, GL_HALF_FLOAT_OES or GL_FLOAT); webgl_framebuffer_forget takes a texture or a renderbuffer that
 * the page deletes out of the framebuffer in use; and webgl_framebuffer_end is
 * what a framebuffer does when its last hold goes, with no call of OpenGL ES.
 */
int webgl_framebuffer_usable(struct webgl_context *context, const char *function);

/* Whether the framebuffer in use has a stencil: the drawing buffer's attribute, or the page's attachments (framebuffer.c). */
int webgl_framebuffer_has_stencil(const struct webgl_context *context);
void webgl_framebuffer_extent(const struct webgl_context *context, GLsizei *width, GLsizei *height);
GLenum webgl_framebuffer_colour(const struct webgl_context *context);
GLenum webgl_framebuffer_colour_type(const struct webgl_context *context);
void webgl_framebuffer_forget(struct webgl_context *context, const struct webgl_object *object);
unsigned webgl_framebuffer_targets(const struct webgl_context *context);
int webgl_framebuffer_floats_drawn(const struct webgl_context *context);
void webgl_framebuffer_end(struct webgl_object *object);

/* The bits of red, green, blue, alpha, depth and stencil of a renderbuffer's format (type 0) or a texture's format and type (renderbuffer.c). */
void webgl_format_bits(GLenum format, GLenum type, GLint *bits);

/* Gives OpenGL ES the values that differ between the drawing buffer and the page's own framebuffers (state.c). */
void webgl_state_target_changed(struct webgl_context *context);

/* Gives back the GL name of a deleted object that a framebuffer kept, to be deleted when the context is next used (object.c). */
void webgl_object_name_queue(struct webgl_object *object);

/* What a buffer does when its last hold goes (buffer.c). */
void webgl_buffer_end(struct webgl_object *object);

/*
 * The vertex arrays (attribute.c): the first values of a new context, the
 * holds of one let go, and a buffer that is being deleted taken out of the
 * attributes in use.
 */
void webgl_arrays_init(struct webgl_context *context);
void webgl_arrays_default(struct webgl_vertex_array *arrays);
void webgl_arrays_release(struct webgl_vertex_array *arrays);
void webgl_arrays_forget(struct webgl_context *context, const struct webgl_object *buffer);

/* Gives back the bytes counted for a context's objects, whose memory goes with its OpenGL ES context (object.c). */
void webgl_object_memory_give(struct webgl_context *context);

/* Lets the bindings go and cuts every object loose from a context that ends. */
void webgl_object_forget(struct webgl_context *context);

/* Makes the context current and its drawing buffer ready to use: cleared if a present left that to do.  0, or EIO when lost. */
int webgl_context_begin(struct webgl_context *context);

/* Notes that the drawing buffer was written, so the next present makes a picture. */
void webgl_context_drawn(struct webgl_context *context);

/* Notes the bytes a call leaves in the recording and its work in pixels; past either limit the recording is submitted without waiting (context.c). */
void webgl_context_spend(struct webgl_context *context, uint64_t bytes, uint64_t work);

/*
 * The GPU memory of WebGL (memory.c): take counts bytes before they are
 * allocated (0, or ENOMEM and the mark of webgl_context_short), give gives
 * them back, held is what every context holds together, and refused marks
 * a call refused before it changed anything and records its OUT_OF_MEMORY
 * unless it is deferred.
 */
int webgl_memory_take(struct webgl_context *context, uint64_t bytes);
void webgl_memory_give(struct webgl_context *context, uint64_t bytes);
uint64_t webgl_memory_held(void);
void webgl_memory_refused(struct webgl_context *context, const char *function, const char *message);

/*
 * The least one image counts: the smallest piece of memory the device gives,
 * and OpenGL ES's record of the texture, which are there whatever its size.
 */
#define WEBGL_IMAGE_LEAST	(16U * 1024U)

/* What a texture or renderbuffer of some bytes of texels counts: nothing for none, else at least WEBGL_IMAGE_LEAST (memory.c). */
uint64_t webgl_memory_image(uint64_t bytes);

/* The bytes one copy of a texel of a type takes in OpenGL ES, 2, 4, 8 or 16 (texture-pixels.c). */
uint64_t webgl_texel_kept(GLenum type);

/* The most bytes one level may take in OpenGL ES (webgl_texel_kept a texel). */
#define WEBGL_MOST_LEVEL_BYTES	(UINT64_C(1) << 30)

/*
 * A texture's count of memory (texture.c): bytes_with is what it would hold
 * with a level of a size, reserve counts that many before OpenGL ES is given
 * the level (0 or ENOMEM), and settle gives back what the levels do not use.
 */
uint64_t webgl_texture_bytes_with(const struct webgl_texture *texture, GLenum target, GLint level, GLsizei width, GLsizei height, GLenum type);
int webgl_texture_reserve(struct webgl_context *context, struct webgl_texture *texture, uint64_t bytes);
void webgl_texture_settle(struct webgl_context *context, struct webgl_texture *texture);

/* The object a lost context's create call gives (context.c): of no GL name and already deleted, so that no later call takes it. */
struct webgl_object *webgl_context_lost_object(struct webgl_context *context, enum webgl_kind kind, size_t bytes);

#endif
