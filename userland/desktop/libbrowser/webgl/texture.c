/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures a page makes: the objects, their binding to the units, their
 * sampling parameters, the table of the levels they have and the mipmaps.
 * WebGL 1 refuses more than OpenGL ES does (no sized formats, no chain of
 * mipmaps on a side that is not a power of two), so the layer keeps its own
 * table of what each level is and checks every call before OpenGL ES sees it.
 * A depth texture (WEBGL_depth_texture) is read with nearest filters whatever
 * the page set, which OpenGL ES is given in their place: it reads one with a
 * linear filter as black.  The calls that upload pixels are in
 * texture-pixels.c.
 */

#include "webgl/internal.h"

#include <string.h>

/* A level of fewer bytes than this keeps OpenGL ES's own copy too (libGLESv2's GLES_LEVEL_KEEP). */
#define TEXTURE_LEVEL_KEPT	(64U * 1024U)

static struct webgl_object **texture_binding(struct webgl_context *context, GLenum target);
static struct webgl_texture *texture_kind_bound(struct webgl_context *context, GLenum target, const char *function);
static void texture_name_delete(struct webgl_context *context, struct webgl_texture *texture);
static GLint *texture_parameter_place(struct webgl_texture *texture, GLenum parameter);
static int texture_parameter_valid(GLenum parameter, GLint value);
static unsigned texture_face(GLenum target);
static uint64_t texture_level_bytes(GLsizei width, GLsizei height, GLenum type);
static int texture_power_of_two(GLsizei side);
static uint64_t texture_levels_bytes(const struct webgl_texture *texture);
static int texture_mipmap_check(struct webgl_context *context, const struct webgl_texture *texture, unsigned faces);
static uint64_t texture_chain(struct webgl_texture *texture, unsigned faces);

/*
 * Makes a texture for the page, with one hold; a lost context's has no GL name.
 * NULL when there is no memory.
 */
struct webgl_object *
webgl_create_texture(
	struct webgl_context *context)
{
	struct webgl_object *object;
	struct webgl_texture *texture;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_TEXTURE, sizeof(*texture));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The name of OpenGL ES's texture. */
	name = 0U;
	glGenTextures(1, &name);
	if (name == 0U) {
		webgl_error(context, "createTexture", GL_OUT_OF_MEMORY, "no memory for a texture");
		return NULL;
	}

	/* The object the page holds; without memory the name goes back. */
	object = webgl_object_make(context, WEBGL_TEXTURE, sizeof(*texture), name);
	if (object == NULL) {
		glDeleteTextures(1, &name);
		webgl_error(context, "createTexture", GL_OUT_OF_MEMORY, "no memory for a texture");
		return NULL;
	}

	/* The sampling a new texture of OpenGL ES has; no target until it is first bound. */
	texture = (struct webgl_texture *)object;
	texture->min_filter = GL_NEAREST_MIPMAP_LINEAR;
	texture->mag_filter = GL_LINEAR;
	texture->wrap_s = GL_REPEAT;
	texture->wrap_t = GL_REPEAT;

	/* Succeeded: a texture. */
	return object;
}

/*
 * Deletes a texture: every unit and the framebuffer in use let it go, and
 * OpenGL ES's texture goes at once unless another framebuffer of the page's
 * still has it.  The object stays while it is held.
 */
void
webgl_delete_texture(
	struct webgl_context *context,
	struct webgl_object *texture)
{
	struct webgl_bindings *bindings;
	struct webgl_texture *deleted;
	unsigned unit;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing, and neither does deleting nothing or again. */
	lost = webgl_context_lost(context);
	if (lost)
		return;
	if (texture == NULL)
		return;
	if (texture->deleted)
		return;
	usable = webgl_object_check(context, texture, WEBGL_TEXTURE, "deleteTexture");
	if (!usable)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A hold of this call's own keeps the object while its bindings let go. */
	webgl_object_retain(texture);

	/* Each unit that has it lets it go, under both targets, in OpenGL ES too: its name may outlive this call. */
	bindings = &context->bindings;
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		/* The unit's 2D binding. */
		if (bindings->texture_2d[unit] == texture) {
			bindings->texture_2d[unit] = NULL;
			webgl_object_drop(texture);
			glActiveTexture(GL_TEXTURE0 + unit);
			glBindTexture(GL_TEXTURE_2D, 0U);
		}

		/* The unit's cube map binding. */
		if (bindings->texture_cube[unit] == texture) {
			bindings->texture_cube[unit] = NULL;
			webgl_object_drop(texture);
			glActiveTexture(GL_TEXTURE0 + unit);
			glBindTexture(GL_TEXTURE_CUBE_MAP, 0U);
		}
	}
	glActiveTexture(context->state.active_texture);

	/* The framebuffer in use lets it go. */
	webgl_framebuffer_forget(context, texture);
	texture->deleted = 1;

	/* OpenGL ES's texture goes now, unless a framebuffer the page is not using holds it. */
	deleted = (struct webgl_texture *)texture;
	if (deleted->attached == 0U)
		texture_name_delete(context, deleted);
	webgl_object_drop(texture);
}

/*
 * Tells whether an object is a texture of this context that was bound once and
 * not deleted.
 */
int
webgl_is_texture(
	struct webgl_context *context,
	const struct webgl_object *texture)
{
	const struct webgl_texture *bound;
	int lost;

	/* A lost context has no textures. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* A texture of this context that is still there. */
	if (texture == NULL)
		return 0;
	if (texture->context != context)
		return 0;
	if (texture->kind != WEBGL_TEXTURE)
		return 0;
	if (texture->deleted)
		return 0;

	/* One that was never bound is not a texture yet. */
	bound = (const struct webgl_texture *)texture;
	if (bound->target == 0U)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/*
 * Selects the unit that the binding and the texture calls work on.
 */
void
webgl_active_texture(
	struct webgl_context *context,
	GLenum unit)
{
	int lost;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A unit the device has. */
	if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0 + (GLenum)context->limits.combined_units) {
		webgl_error(context, "activeTexture", GL_INVALID_ENUM, "texture is not a texture unit");
		return;
	}

	/* The page's unit, and OpenGL ES's. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	context->state.active_texture = unit;
	glActiveTexture(unit);
}

/*
 * Binds a texture (or none) to the 2D or cube map target of the active unit,
 * which settles the target of a new texture.
 */
void
webgl_bind_texture(
	struct webgl_context *context,
	GLenum target,
	struct webgl_object *texture)
{
	struct webgl_object **place;
	struct webgl_texture *bound;
	GLuint name;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The two targets of WebGL 1. */
	if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
		webgl_error(context, "bindTexture", GL_INVALID_ENUM, "target is not a texture target");
		return;
	}

	/* A texture of this context, of the target's sort or not bound yet. */
	bound = NULL;
	if (texture != NULL) {
		usable = webgl_object_check(context, texture, WEBGL_TEXTURE, "bindTexture");
		if (!usable)
			return;
		bound = (struct webgl_texture *)texture;
		if (bound->target != 0U && bound->target != target) {
			webgl_error(context, "bindTexture", GL_INVALID_OPERATION, "a texture keeps the target it was first bound to");
			return;
		}
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The new one is held before the old one is let go, so that binding the same one again keeps it. */
	name = 0U;
	if (bound != NULL) {
		bound->target = target;
		webgl_object_retain(texture);
		name = texture->name;
	}
	place = texture_binding(context, target);
	webgl_object_drop(*place);
	*place = texture;
	glBindTexture(target, name);
}

/*
 * Sets a sampling parameter of the texture bound to a target.  function is
 * the WebGL name the page called.
 */
void
webgl_tex_parameter(
	struct webgl_context *context,
	const char *function,
	GLenum target,
	GLenum parameter,
	GLint value)
{
	struct webgl_texture *texture;
	GLint *place;
	GLint given;
	int lost;
	int valid;
	int begun;
	int depth;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the texture bound to it. */
	texture = texture_kind_bound(context, target, function);
	if (texture == NULL)
		return;

	/* A parameter WebGL 1 has, and a value of it. */
	place = texture_parameter_place(texture, parameter);
	if (place == NULL) {
		webgl_error(context, function, GL_INVALID_ENUM, "pname is not a texture parameter");
		return;
	}
	valid = texture_parameter_valid(parameter, value);
	if (!valid) {
		webgl_error(context, function, GL_INVALID_ENUM, "the value is not one of the parameter's");
		return;
	}

	/* The layer's copy and OpenGL ES's parameter. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	*place = value;

	/* A depth texture is read with nearest filters in OpenGL ES. */
	given = value;
	depth = webgl_texture_depth(texture);
	if (depth && (parameter == GL_TEXTURE_MIN_FILTER || parameter == GL_TEXTURE_MAG_FILTER))
		given = GL_NEAREST;
	glTexParameteri(target, parameter, given);
}

/*
 * Answers getTexParameter for the texture bound to a target.  A refused
 * question gives nothing.
 */
void
webgl_get_tex_parameter(
	struct webgl_context *context,
	GLenum target,
	GLenum parameter,
	struct webgl_value *value)
{
	struct webgl_texture *texture;
	const GLint *place;
	int lost;

	/* A refused question gives nothing. */
	memset(value, 0, sizeof(*value));

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the texture bound to it. */
	texture = texture_kind_bound(context, target, "getTexParameter");
	if (texture == NULL)
		return;

	/* The question. */
	place = texture_parameter_place(texture, parameter);
	if (place == NULL) {
		webgl_error(context, "getTexParameter", GL_INVALID_ENUM, "pname is not a texture parameter");
		return;
	}

	/* The enum that was last set, or a new texture's. */
	value->kind = WEBGL_VALUE_UINT;
	value->count = 1U;
	value->as.unsigneds[0] = (uint32_t)*place;
}

/*
 * Sets the anisotropy of the texture bound to a target, the one float
 * parameter of a texture (EXT_texture_filter_anisotropic).  OpenGL ES keeps
 * it as given and holds it to the device's most when it samples.  Before the
 * page asked for the extension the name is no parameter.
 */
void
webgl_tex_parameter_anisotropy(
	struct webgl_context *context,
	GLenum target,
	GLfloat value)
{
	struct webgl_texture *texture;
	int lost;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the texture bound to it. */
	texture = texture_kind_bound(context, target, "texParameter");
	if (texture == NULL)
		return;

	/* A name of the extension, and at least one sample (a NaN is not). */
	if (!context->anisotropic) {
		webgl_error(context, "texParameter", GL_INVALID_ENUM, "pname is not a texture parameter");
		return;
	}
	if (!(value >= 1.0f)) {
		webgl_error(context, "texParameter", GL_INVALID_VALUE, "the anisotropy is less than 1");
		return;
	}

	/* OpenGL ES's parameter, which it keeps. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, value);
}

/*
 * Answers getTexParameter for the anisotropy of the texture bound to a
 * target.  Returns 1 with the value; 0 for a refused question.
 */
int
webgl_get_tex_parameter_anisotropy(
	struct webgl_context *context,
	GLenum target,
	GLfloat *value)
{
	struct webgl_texture *texture;
	int lost;
	int begun;

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* The target and the texture bound to it. */
	texture = texture_kind_bound(context, target, "getTexParameter");
	if (texture == NULL)
		return 0;

	/* A name of the extension. */
	if (!context->anisotropic) {
		webgl_error(context, "getTexParameter", GL_INVALID_ENUM, "pname is not a texture parameter");
		return 0;
	}

	/* OpenGL ES keeps the value. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return 0;
	glGetTexParameterfv(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, value);

	/* Succeeded: answered. */
	return 1;
}

/*
 * Makes every level below level 0 of the texture bound to a target.
 */
void
webgl_generate_mipmap(
	struct webgl_context *context,
	GLenum target)
{
	struct webgl_texture *texture;
	struct webgl_texture planned;
	uint64_t made;
	unsigned faces;
	int lost;
	int ready;
	int begun;
	int failed;
	int error;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the texture bound to it. */
	texture = texture_kind_bound(context, target, "generateMipmap");
	if (texture == NULL)
		return;

	/* A level 0 there is a chain of: the same on every face of a cube map. */
	faces = 1U;
	if (target == GL_TEXTURE_CUBE_MAP)
		faces = WEBGL_FACES;
	ready = texture_mipmap_check(context, texture, faces);
	if (!ready)
		return;

	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The levels the chain will have are counted first, on a copy of the table. */
	planned = *texture;
	(void)texture_chain(&planned, faces);
	error = webgl_texture_reserve(context, texture, planned.bytes);
	if (error != 0) {
		webgl_memory_refused(context, "generateMipmap", "no memory for the mipmaps");
		return;
	}

	/* OpenGL ES makes the levels, its errors kept apart from this call's. */
	webgl_error_gather(context);
	glGenerateMipmap(target);
	failed = webgl_gl_failed();
	if (failed) {
		webgl_texture_settle(context, texture);
		webgl_error(context, "generateMipmap", GL_OUT_OF_MEMORY, "no memory for the mipmaps");
		return;
	}

	/* The table follows what OpenGL ES made, and what was given stays in the recording until a submit. */
	made = texture_chain(texture, faces);
	webgl_texture_settle(context, texture);
	webgl_context_spend(context, made, 0U);
}

/*
 * The bytes a texture would hold with a level of an image target of a size.
 */
uint64_t
webgl_texture_bytes_with(
	const struct webgl_texture *texture,
	GLenum target,
	GLint level,
	GLsizei width,
	GLsizei height,
	GLenum type)
{
	const struct webgl_texture_level *old;
	uint64_t bytes;
	uint64_t made;
	unsigned face;

	/* The level that is there goes. */
	bytes = texture_levels_bytes(texture);
	face = texture_face(target);
	old = &texture->levels[face][level];
	if (old->defined) {
		made = texture_level_bytes(old->width, old->height, old->type);
		bytes -= made;
	}

	/* The new one comes. */
	made = texture_level_bytes(width, height, type);
	bytes += made;

	/* What an image of those levels takes. */
	bytes = webgl_memory_image(bytes);

	/* Succeeded: the count. */
	return bytes;
}

/*
 * Counts a texture's memory up to a number of bytes before OpenGL ES is given
 * a level.  0, or ENOMEM.
 */
int
webgl_texture_reserve(
	struct webgl_context *context,
	struct webgl_texture *texture,
	uint64_t bytes)
{
	int error;

	/* A texture that does not grow takes nothing more. */
	if (bytes <= texture->taken)
		return 0;
	error = webgl_memory_take(context, bytes - texture->taken);
	if (error != 0)
		return error;

	/* Succeeded: counted. */
	texture->taken = bytes;
	return 0;
}

/*
 * Gives back what a texture counted beyond its levels.
 */
void
webgl_texture_settle(
	struct webgl_context *context,
	struct webgl_texture *texture)
{
	/* Nothing beyond them. */
	if (texture->taken <= texture->bytes)
		return;

	webgl_memory_give(context, texture->taken - texture->bytes);
	texture->taken = texture->bytes;
}

/*
 * Refuses compressedTexImage2D and compressedTexSubImage2D: no compressed
 * format is offered, so every one is refused.
 */
void
webgl_compressed_refuse(
	struct webgl_context *context,
	const char *function,
	GLenum target)
{
	int lost;
	int image;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A target that is none is told apart from a format that is not offered. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, function, GL_INVALID_ENUM, "target is not a texture target");
		return;
	}
	webgl_error(context, function, GL_INVALID_ENUM, "no compressed format is offered");
}

/*
 * Records INVALID_VALUE for a source of a picture that has none now: an image
 * not loaded or broken, a video without a frame, a canvas without area or a
 * closed ImageBitmap.
 */
void
webgl_refuse_picture(
	struct webgl_context *context,
	const char *function)
{
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The page's source has no picture. */
	webgl_error(context, function, GL_INVALID_VALUE, "the source has no picture");
}

/*
 * Records OUT_OF_MEMORY for a source whose picture is larger than one is made
 * at, or than there is memory for: an SVG image asked for at a huge size.
 */
void
webgl_refuse_picture_size(
	struct webgl_context *context,
	const char *function)
{
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* No picture of that size can be made. */
	webgl_error(context, function, GL_OUT_OF_MEMORY, "the source is too large");
}

/*
 * texImage2D of a source that has no size at all: records INVALID_VALUE and
 * leaves the level 0 by 0.  A call in error otherwise changes nothing, but
 * the conformance tests ask for the empty level here.  A call that is wrong
 * besides records its own error and leaves the level.
 */
void
webgl_tex_image_sizeless(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint internal_format,
	GLenum format,
	GLenum type)
{
	struct webgl_bytes none;
	int depth;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A depth level takes no source of pictures. */
	depth = webgl_depth_format(format);
	if (depth && context->depth_textures) {
		webgl_error(context, "texImage2D", GL_INVALID_OPERATION, "a depth level takes no picture");
		return;
	}

	/* An image of no texels, with the checks every one has. */
	memset(&none, 0, sizeof(none));
	webgl_tex_image_2d(context, target, level, internal_format, 0, 0, 0, format, type, &none);
	webgl_refuse_picture(context, "texImage2D");
}

/*
 * texSubImage2D of a source that has no size at all: records INVALID_VALUE
 * and, as the conformance tests ask, leaves a level that was made 0 by 0 in
 * its own format and type.
 */
void
webgl_tex_sub_image_sizeless(
	struct webgl_context *context,
	GLenum target,
	GLint level)
{
	const struct webgl_texture_level *made;
	struct webgl_object **place;
	struct webgl_bytes none;
	GLenum kind;
	int image;
	int depth;

	/* The texture the target names, if there is one; a face stands for its cube map. */
	image = webgl_texture_image_target(target);
	kind = GL_TEXTURE_CUBE_MAP;
	if (target == GL_TEXTURE_2D)
		kind = GL_TEXTURE_2D;
	place = texture_binding(context, kind);

	/* A level that was made is made again with no texels. */
	made = NULL;
	if (image && place != NULL && *place != NULL)
		made = webgl_texture_level_find((const struct webgl_texture *)*place, target, level);

	/* A depth level takes no source of pictures. */
	depth = 0;
	if (made != NULL)
		depth = webgl_depth_format(made->format);
	if (depth) {
		webgl_error(context, "texSubImage2D", GL_INVALID_OPERATION, "a depth level takes no picture");
		return;
	}

	/* The level again, of no texels. */
	if (made != NULL) {
		memset(&none, 0, sizeof(none));
		webgl_tex_image_2d(context, target, level, (GLint)made->format, 0, 0, 0, made->format, made->type, &none);
	}
	webgl_refuse_picture(context, "texSubImage2D");
}

/*
 * Tells whether a target names one image of a texture: the 2D target or one
 * face of a cube map.
 */
int
webgl_texture_image_target(
	GLenum target)
{
	/* The one image of a 2D texture. */
	if (target == GL_TEXTURE_2D)
		return 1;

	/* The six faces, whose numbers are in a row. */
	if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
		return 1;

	/* Not an image. */
	return 0;
}

/*
 * Gives the texture bound to a target, which may also be a face of a cube
 * map.  Without one the error is recorded and NULL is given.
 */
struct webgl_texture *
webgl_texture_bound(
	struct webgl_context *context,
	GLenum target,
	const char *function)
{
	struct webgl_texture *texture;
	GLenum kind;
	int image;

	/* A face stands for the cube map target it is of. */
	kind = target;
	image = webgl_texture_image_target(target);
	if (image && target != GL_TEXTURE_2D)
		kind = GL_TEXTURE_CUBE_MAP;

	/* The texture of that target. */
	texture = texture_kind_bound(context, kind, function);
	if (texture == NULL)
		return NULL;

	/* Succeeded: the texture. */
	return texture;
}

/*
 * Gives the count of levels a texture of an image target can have: the
 * largest side halved down to 1.
 */
GLint
webgl_texture_level_count(
	const struct webgl_context *context,
	GLenum target)
{
	GLint largest;
	GLint count;

	/* The largest side of the target's sort. */
	largest = context->limits.texture_size;
	if (target != GL_TEXTURE_2D)
		largest = context->limits.cube_map_size;

	/* One level for each halving that leaves something, as far as the table goes. */
	count = 0;
	while (count < (GLint)WEBGL_LEVELS && (largest >> count) > 0)
		count++;

	/* Succeeded: the count. */
	return count;
}

/*
 * Checks the target, level, size and border of an image a call would make,
 * and records the error of the first that is wrong.  Tells whether all are
 * right.
 */
int
webgl_texture_image_check(
	struct webgl_context *context,
	const char *function,
	GLenum target,
	GLint level,
	GLsizei width,
	GLsizei height,
	GLint border)
{
	GLint levels;
	GLint largest;
	int image;
	int wide;
	int high;

	/* An image of a texture. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, function, GL_INVALID_ENUM, "target is not a texture image target");
		return 0;
	}

	/* A level the largest side has. */
	levels = webgl_texture_level_count(context, target);
	if (level < 0 || level >= levels) {
		webgl_error(context, function, GL_INVALID_VALUE, "level is not a level");
		return 0;
	}

	/* A size from nothing to what the level can have. */
	largest = context->limits.texture_size;
	if (target != GL_TEXTURE_2D)
		largest = context->limits.cube_map_size;
	largest >>= level;
	if (width < 0 || height < 0) {
		webgl_error(context, function, GL_INVALID_VALUE, "the size is negative");
		return 0;
	}
	if (width > largest || height > largest) {
		webgl_error(context, function, GL_INVALID_VALUE, "the size is past the largest of the level");
		return 0;
	}

	/* A face of a cube map is square. */
	if (target != GL_TEXTURE_2D && width != height) {
		webgl_error(context, function, GL_INVALID_VALUE, "a face of a cube map is not square");
		return 0;
	}

	/* The levels below the first have sides of powers of two (WebGL 1). */
	wide = texture_power_of_two(width);
	high = texture_power_of_two(height);
	if (level > 0 &&
	    ((width != 0 && !wide) ||
	     (height != 0 && !high))) {
		webgl_error(context, function, GL_INVALID_VALUE, "a side of a level above 0 is not a power of two");
		return 0;
	}

	/* No border. */
	if (border != 0) {
		webgl_error(context, function, GL_INVALID_VALUE, "the border is not 0");
		return 0;
	}

	/* Succeeded: the image can be made. */
	return 1;
}

/*
 * Gives what the table has of a level of an image target, or NULL when there
 * is no such level.
 */
const struct webgl_texture_level *
webgl_texture_level_find(
	const struct webgl_texture *texture,
	GLenum target,
	GLint level)
{
	const struct webgl_texture_level *found;
	unsigned face;

	/* A level the table has a place for. */
	if (level < 0 || level >= (GLint)WEBGL_LEVELS)
		return NULL;

	/* One that was made. */
	face = texture_face(target);
	found = &texture->levels[face][level];
	if (!found->defined)
		return NULL;

	/* Succeeded: the level. */
	return found;
}

/*
 * Records what a level of an image target is, and counts the bytes of the
 * whole texture again.  The level is a place the table has.
 */
void
webgl_texture_level_set(
	struct webgl_texture *texture,
	GLenum target,
	GLint level,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type)
{
	struct webgl_texture_level *made;
	uint64_t bytes;
	unsigned face;

	/* The level as OpenGL ES has it now. */
	face = texture_face(target);
	made = &texture->levels[face][level];
	made->defined = 1;
	made->width = width;
	made->height = height;
	made->format = format;
	made->type = type;

	/* Whether the mipmap chain is whole is found again. */
	texture->chain_known = 0;

	/* Counted from the table, so that a level that was made again counts once. */
	bytes = texture_levels_bytes(texture);
	texture->bytes = webgl_memory_image(bytes);
}

/*
 * Tells whether level 0 of a texture has sides of powers of two.
 */
int
webgl_texture_power(
	const struct webgl_texture *texture)
{
	const struct webgl_texture_level *base;
	int wide;
	int high;

	/* Level 0 of the first face, which stands for every face of a cube map that is complete. */
	base = &texture->levels[0][0];
	if (!base->defined)
		return 0;

	/* Both sides. */
	wide = texture_power_of_two(base->width);
	if (!wide)
		return 0;
	high = texture_power_of_two(base->height);
	if (!high)
		return 0;

	/* Succeeded: both are. */
	return 1;
}

/*
 * Tells whether a format is one of depth, with or without a stencil.
 */
int
webgl_depth_format(
	GLenum format)
{
	/* The two of WEBGL_depth_texture. */
	if (format == GL_DEPTH_COMPONENT || format == GL_DEPTH_STENCIL)
		return 1;

	/* Not one. */
	return 0;
}

/*
 * Tells whether level 0 of a texture is of a depth format.
 */
int
webgl_texture_depth(
	const struct webgl_texture *texture)
{
	const struct webgl_texture_level *base;
	int depth;

	/* Level 0 of the first face; a cube map has no depth level. */
	base = &texture->levels[0][0];
	if (!base->defined)
		return 0;
	depth = webgl_depth_format(base->format);

	/* Succeeded: whether it is. */
	return depth;
}

/*
 * Gives OpenGL ES the filters of a texture bound to its target on the active
 * unit: the page's, or nearest ones for a depth texture.
 */
void
webgl_texture_filters_give(
	const struct webgl_texture *texture)
{
	GLint minify;
	GLint magnify;
	int depth;

	/* A depth texture, of level 0 alone, needs no mipmap filter either. */
	minify = texture->min_filter;
	magnify = texture->mag_filter;
	depth = webgl_texture_depth(texture);
	if (depth) {
		minify = GL_NEAREST;
		magnify = GL_NEAREST;
	}
	glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, minify);
	glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, magnify);
}

/* The binding place of a target of the active unit, or NULL when there is no such target. */
static struct webgl_object **
texture_binding(
	struct webgl_context *context,
	GLenum target)
{
	unsigned unit;

	/* The two targets of the unit the page chose. */
	unit = context->state.active_texture - GL_TEXTURE0;
	switch (target) {
	case GL_TEXTURE_2D:
		return &context->bindings.texture_2d[unit];
	case GL_TEXTURE_CUBE_MAP:
		return &context->bindings.texture_cube[unit];
	default:
		break;
	}

	/* Not a target. */
	return NULL;
}

/* The texture bound to the 2D or cube map target of the active unit for a call; reports why there is none. */
static struct webgl_texture *
texture_kind_bound(
	struct webgl_context *context,
	GLenum target,
	const char *function)
{
	struct webgl_object **place;

	/* The target. */
	place = texture_binding(context, target);
	if (place == NULL) {
		webgl_error(context, function, GL_INVALID_ENUM, "target is not a texture target");
		return NULL;
	}

	/* The texture. */
	if (*place == NULL) {
		webgl_error(context, function, GL_INVALID_OPERATION, "no texture is bound");
		return NULL;
	}

	/* Succeeded: the texture. */
	return (struct webgl_texture *)*place;
}

/* Gives back OpenGL ES's texture of a deleted one, after which it counts nothing.  The context is current. */
static void
texture_name_delete(
	struct webgl_context *context,
	struct webgl_texture *texture)
{
	/* A name of 0 is not deleted again when the object goes. */
	glDeleteTextures(1, &texture->object.name);
	texture->object.name = 0U;
	texture->bytes = 0U;
	webgl_memory_give(context, texture->taken);
	texture->taken = 0U;
}

/* Where a texture keeps a parameter of WebGL 1, or NULL when there is no such parameter. */
static GLint *
texture_parameter_place(
	struct webgl_texture *texture,
	GLenum parameter)
{
	/* The four of WebGL 1. */
	switch (parameter) {
	case GL_TEXTURE_MIN_FILTER:
		return &texture->min_filter;
	case GL_TEXTURE_MAG_FILTER:
		return &texture->mag_filter;
	case GL_TEXTURE_WRAP_S:
		return &texture->wrap_s;
	case GL_TEXTURE_WRAP_T:
		return &texture->wrap_t;
	default:
		break;
	}

	/* Not a parameter. */
	return NULL;
}

/* Tells whether a value is one a parameter takes. */
static int
texture_parameter_valid(
	GLenum parameter,
	GLint value)
{
	/* The values of the parameter's sort: how to shrink, how to grow or what lies past the edge. */
	switch (parameter) {
	case GL_TEXTURE_MIN_FILTER:
		if (value == GL_NEAREST ||
		    value == GL_LINEAR ||
		    value == GL_NEAREST_MIPMAP_NEAREST ||
		    value == GL_LINEAR_MIPMAP_NEAREST ||
		    value == GL_NEAREST_MIPMAP_LINEAR ||
		    value == GL_LINEAR_MIPMAP_LINEAR)
			return 1;
		break;
	case GL_TEXTURE_MAG_FILTER:
		if (value == GL_NEAREST || value == GL_LINEAR)
			return 1;
		break;
	default:
		if (value == GL_REPEAT ||
		    value == GL_CLAMP_TO_EDGE ||
		    value == GL_MIRRORED_REPEAT)
			return 1;
		break;
	}

	/* Not one of them. */
	return 0;
}

/* The place of an image target's face in the table: 0 for a 2D texture. */
static unsigned
texture_face(
	GLenum target)
{
	/* The faces are numbered from the positive X one. */
	if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
		return target - GL_TEXTURE_CUBE_MAP_POSITIVE_X;

	/* The one image of the others. */
	return 0U;
}

/* Tells whether a side is a power of two; 0 is none. */
static int
texture_power_of_two(
	GLsizei side)
{
	/* One bit alone. */
	if (side <= 0)
		return 0;
	if ((side & (side - 1)) != 0)
		return 0;

	/* Succeeded: it is. */
	return 1;
}

/*
 * About how many bytes OpenGL ES keeps of a level: the device's image, and,
 * for a level too small to be let go or of depths, which never are, its own
 * copy.  A texel takes what its type keeps (webgl_texel_kept) in each.
 */
static uint64_t
texture_level_bytes(
	GLsizei width,
	GLsizei height,
	GLenum type)
{
	uint64_t bytes;
	uint64_t texel;
	int depths;

	/* The image's. */
	texel = webgl_texel_kept(type);
	bytes = (uint64_t)width * (uint64_t)height * texel;

	/* The copy of a small level, or of one of depths, stays. */
	depths = type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT || type == GL_UNSIGNED_INT_24_8;
	if (depths || bytes < TEXTURE_LEVEL_KEPT)
		bytes *= 2U;

	/* Succeeded: the count. */
	return bytes;
}

/* About how many bytes OpenGL ES keeps of all the levels of a texture. */
static uint64_t
texture_levels_bytes(
	const struct webgl_texture *texture)
{
	const struct webgl_texture_level *level;
	uint64_t bytes;
	uint64_t made;
	unsigned face;
	unsigned index;

	/* Each level that was made, of each face. */
	bytes = 0U;
	for (face = 0U; face < WEBGL_FACES; face++) {
		for (index = 0U; index < WEBGL_LEVELS; index++) {
			level = &texture->levels[face][index];
			if (!level->defined)
				continue;
			made = texture_level_bytes(level->width, level->height, level->type);
			bytes += made;
		}
	}

	/* Succeeded: the count. */
	return bytes;
}

/*
 * Checks that the texture has a level 0 to make a chain of: a size of powers
 * of two, on a cube map the same size, format and type on every face, and
 * for floats or half floats their linear extension, which the levels are made
 * by.  Records the error and tells whether it has.
 */
static int
texture_mipmap_check(
	struct webgl_context *context,
	const struct webgl_texture *texture,
	unsigned faces)
{
	const struct webgl_texture_level *first;
	const struct webgl_texture_level *other;
	unsigned face;
	int power;
	int depth;

	/* A level 0 that has pixels. */
	first = &texture->levels[0][0];
	if (!first->defined || first->width == 0 || first->height == 0) {
		webgl_error(context, "generateMipmap", GL_INVALID_OPERATION, "level 0 has no pixels");
		return 0;
	}

	/* A depth texture has level 0 alone. */
	depth = webgl_texture_depth(texture);
	if (depth) {
		webgl_error(context, "generateMipmap", GL_INVALID_OPERATION, "a depth texture has no mipmaps");
		return 0;
	}

	/* Sides of powers of two (WebGL 1). */
	power = webgl_texture_power(texture);
	if (!power) {
		webgl_error(context, "generateMipmap", GL_INVALID_OPERATION, "a side of level 0 is not a power of two");
		return 0;
	}

	/* Floats and half floats are filtered down to the levels only with their linear extension. */
	if ((first->type == GL_FLOAT && !context->float_linear) ||
	    (first->type == GL_HALF_FLOAT_OES && !context->half_linear)) {
		webgl_error(context, "generateMipmap", GL_INVALID_OPERATION, "the type is not filtered linearly");
		return 0;
	}

	/* The faces of a cube map are alike. */
	for (face = 1U; face < faces; face++) {
		other = &texture->levels[face][0];
		if (!other->defined ||
		    other->width != first->width ||
		    other->height != first->height ||
		    other->format != first->format ||
		    other->type != first->type) {
			webgl_error(context, "generateMipmap", GL_INVALID_OPERATION, "the faces of the cube map are not alike");
			return 0;
		}
	}

	/* Succeeded: a chain can be made. */
	return 1;
}

/* Records the levels of a chain below level 0, each half the one above it, down to one texel; gives the bytes they keep. */
static uint64_t
texture_chain(
	struct webgl_texture *texture,
	unsigned faces)
{
	const struct webgl_texture_level *base;
	GLenum target;
	GLsizei width;
	GLsizei height;
	uint64_t texels;
	uint64_t texel;
	uint64_t made;
	GLint level;
	unsigned face;

	/* Each face's chain. */
	made = 0U;
	for (face = 0U; face < faces; face++) {
		target = GL_TEXTURE_2D;
		if (faces > 1U)
			target = GL_TEXTURE_CUBE_MAP_POSITIVE_X + face;
		base = &texture->levels[face][0];
		width = base->width;
		height = base->height;
		texel = webgl_texel_kept(base->type);

		/* The sides halve, but never to nothing. */
		for (level = 1; width > 1 || height > 1; level++) {
			width /= 2;
			if (width < 1)
				width = 1;
			height /= 2;
			if (height < 1)
				height = 1;
			webgl_texture_level_set(texture, target, level, width, height, base->format, base->type);
			texels = (uint64_t)width * (uint64_t)height;
			made += texels * texel;
		}
	}

	/* Succeeded: what the levels hold. */
	return made;
}
