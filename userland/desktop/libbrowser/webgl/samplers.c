/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the textures a draw samples: a unit two kinds of sampler
 * read and a texture drawn into while it is sampled (a feedback loop) refuse
 * the draw.  A texture whose filter reads mipmaps it has not all, and in
 * WebGL 1 one of sides that are no powers of two sampled in a way it does not
 * allow, reads (0, 0, 0, 1), so it is taken off its unit for the draw.  The
 * program's sampler units are kept by the uniform calls, so a draw asks
 * OpenGL ES nothing.
 */

#include "webgl/internal.h"

#include <stdint.h>
#include <string.h>

/* The kinds of sampler that read a unit. */
#define SAMPLER_KIND_2D		1U
#define SAMPLER_KIND_CUBE	2U

static void samplers_kinds(const struct webgl_link *link, unsigned *kinds);
static int samplers_check(struct webgl_context *context, const char *function, const unsigned *kinds);
static struct webgl_texture *samplers_texture(const struct webgl_context *context, unsigned unit, unsigned kind);
static int samplers_black(const struct webgl_context *context, struct webgl_texture *texture);
static int samplers_unfiltered(const struct webgl_context *context, const struct webgl_texture *texture);
static int samplers_mipmapped(const struct webgl_texture *texture);
static int samplers_chain(const struct webgl_texture *texture);
static int samplers_feedback(const struct webgl_context *context, const struct webgl_texture *texture);
static void samplers_hide(struct webgl_context *context, const unsigned *kinds);

/*
 * Checks the textures the program in use samples, before its draw: records
 * INVALID_OPERATION and gives 0 when the draw may not be made.  Else it
 * gives OpenGL ES no texture at each unit whose texture reads black, which
 * webgl_samplers_end puts back after the draw.
 */
int
webgl_samplers_begin(
	struct webgl_context *context,
	const char *function)
{
	const struct webgl_link *link;
	unsigned kinds[WEBGL_UNITS];
	int allowed;

	/* The kinds of sampler at each unit, from the program's uniforms. */
	link = webgl_program_current_link(context);
	memset(kinds, 0, sizeof(kinds));
	samplers_kinds(link, kinds);

	/* Nothing may be drawn when a unit or a texture is used two ways. */
	allowed = samplers_check(context, function, kinds);
	if (!allowed)
		return 0;

	/* The textures that read black are taken off their units. */
	samplers_hide(context, kinds);

	/* Succeeded: the draw may be made. */
	return 1;
}

/*
 * Puts back the page's textures that webgl_samplers_begin took off.  Without
 * any, OpenGL ES is not called.
 */
void
webgl_samplers_end(
	struct webgl_context *context)
{
	const struct webgl_object *texture;
	GLuint name;
	unsigned unit;

	/* Most draws took nothing off. */
	if (context->hidden_2d == 0U && context->hidden_cube == 0U)
		return;

	/* The page's name of each unit taken off, or none. */
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		if ((context->hidden_2d & (1U << unit)) != 0U) {
			texture = context->bindings.texture_2d[unit];
			name = 0U;
			if (texture != NULL)
				name = texture->name;
			glActiveTexture(GL_TEXTURE0 + unit);
			glBindTexture(GL_TEXTURE_2D, name);
		}
		if ((context->hidden_cube & (1U << unit)) != 0U) {
			texture = context->bindings.texture_cube[unit];
			name = 0U;
			if (texture != NULL)
				name = texture->name;
			glActiveTexture(GL_TEXTURE0 + unit);
			glBindTexture(GL_TEXTURE_CUBE_MAP, name);
		}
	}

	/* The page's active unit, and nothing taken off. */
	glActiveTexture(context->state.active_texture);
	context->hidden_2d = 0U;
	context->hidden_cube = 0U;
}

/* Marks at each unit the kinds of sampler of a link that read it. */
static void
samplers_kinds(
	const struct webgl_link *link,
	unsigned *kinds)
{
	const struct webgl_uniform *uniform;
	unsigned index;
	unsigned kind;
	GLint element;
	GLint unit;

	/* Each sampler uniform, each of its elements. */
	for (index = 0U; index < link->uniform_count; index++) {
		uniform = &link->uniforms[index];
		if (uniform->units == NULL)
			continue;
		kind = SAMPLER_KIND_2D;
		if (uniform->type == GL_SAMPLER_CUBE)
			kind = SAMPLER_KIND_CUBE;
		for (element = 0; element < uniform->size; element++) {
			/* kinds has a place for each unit and no more. */
			unit = uniform->units[element];
			if (unit < 0 || unit >= WEBGL_UNITS)
				continue;
			kinds[unit] |= kind;
		}
	}
}

/* Whether the textures at the units may be sampled by this draw; else records the error. */
static int
samplers_check(
	struct webgl_context *context,
	const char *function,
	const unsigned *kinds)
{
	struct webgl_texture *texture;
	unsigned unit;
	int black;
	int feedback;

	/* No unit is read by both kinds, and no texture read is also drawn into. */
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		if (kinds[unit] == (SAMPLER_KIND_2D | SAMPLER_KIND_CUBE)) {
			webgl_error(context, function, GL_INVALID_OPERATION, "a 2D and a cube map sampler read one texture unit");
			return 0;
		}
		if (kinds[unit] == 0U)
			continue;
		texture = samplers_texture(context, unit, kinds[unit]);
		if (texture == NULL)
			continue;
		black = samplers_black(context, texture);
		if (black)
			continue;
		feedback = samplers_feedback(context, texture);
		if (feedback) {
			webgl_error(context, function, GL_INVALID_OPERATION, "a texture drawn into is sampled");
			return 0;
		}
	}

	/* Succeeded: they may. */
	return 1;
}

/* The texture a sampler of one kind reads at a unit, or NULL for none. */
static struct webgl_texture *
samplers_texture(
	const struct webgl_context *context,
	unsigned unit,
	unsigned kind)
{
	struct webgl_object *object;

	/* The target of the sampler's kind. */
	object = context->bindings.texture_2d[unit];
	if (kind == SAMPLER_KIND_CUBE)
		object = context->bindings.texture_cube[unit];

	/* Succeeded: the texture, or none. */
	return (struct webgl_texture *)object;
}

/*
 * Whether a texture reads black although OpenGL ES may sample it: its filter
 * reads mipmaps it has not all, it is filtered linearly without its type's
 * linear extension, or in WebGL 1 its sides are no powers of two and it wraps
 * other than to the edge or is filtered with mipmaps.
 */
static int
samplers_black(
	const struct webgl_context *context,
	struct webgl_texture *texture)
{
	int power;
	int mipmapped;
	int unfiltered;

	/* A texture with no level 0 OpenGL ES reads black by itself. */
	if (!texture->levels[0][0].defined)
		return 0;

	/* A mipmap filter needs the whole chain, which is looked for again only after a level changed. */
	mipmapped = samplers_mipmapped(texture);
	if (mipmapped) {
		if (!texture->chain_known) {
			texture->chain_whole = samplers_chain(texture);
			texture->chain_known = 1;
		}
		if (!texture->chain_whole)
			return 1;
	}

	/* Floats and half floats without their linear extension are read by nearest filters alone. */
	unfiltered = samplers_unfiltered(context, texture);
	if (unfiltered)
		return 1;

	/* WebGL 2 samples every size; in WebGL 1, clamped to the edge and without mipmaps is allowed. */
	if (context->version != 1U)
		return 0;
	power = webgl_texture_power(texture);
	if (power)
		return 0;
	if (texture->wrap_s == GL_CLAMP_TO_EDGE && texture->wrap_t == GL_CLAMP_TO_EDGE && !mipmapped)
		return 0;

	/* Succeeded: it reads black. */
	return 1;
}

/* Whether a texture of floats or half floats is filtered linearly without the linear extension of its type. */
static int
samplers_unfiltered(
	const struct webgl_context *context,
	const struct webgl_texture *texture)
{
	GLenum type;

	/* The types that need one, when the page has not asked for it. */
	type = texture->levels[0][0].type;
	if (type != GL_FLOAT && type != GL_HALF_FLOAT_OES)
		return 0;
	if (type == GL_FLOAT && context->float_linear)
		return 0;
	if (type == GL_HALF_FLOAT_OES && context->half_linear)
		return 0;

	/* Nearest filters alone, between mipmaps too. */
	if (texture->mag_filter == GL_NEAREST &&
	    (texture->min_filter == GL_NEAREST || texture->min_filter == GL_NEAREST_MIPMAP_NEAREST))
		return 0;

	/* Succeeded: it is filtered linearly. */
	return 1;
}

/* Whether a texture's minification filter reads its mipmaps. */
static int
samplers_mipmapped(
	const struct webgl_texture *texture)
{
	/* The two filters without them. */
	if (texture->min_filter == GL_NEAREST || texture->min_filter == GL_LINEAR)
		return 0;

	/* Succeeded: it reads them. */
	return 1;
}

/* Whether a texture has every level of a mipmap chain, each face alike: halved down to 1 by 1, of the level 0's format and type. */
static int
samplers_chain(
	const struct webgl_texture *texture)
{
	const struct webgl_texture_level *base;
	const struct webgl_texture_level *level;
	GLsizei width;
	GLsizei height;
	unsigned faces;
	unsigned face;
	int index;

	/* A cube map has six faces. */
	faces = 1U;
	if (texture->target == GL_TEXTURE_CUBE_MAP)
		faces = WEBGL_FACES;
	base = &texture->levels[0][0];
	if (!base->defined)
		return 0;

	/* Each face's level 0, then its halves; the table holds the levels of the largest side. */
	for (face = 0U; face < faces; face++) {
		width = base->width;
		height = base->height;
		for (index = 0; index < WEBGL_LEVELS; index++) {
			level = &texture->levels[face][index];
			if (!level->defined ||
			    level->width != width ||
			    level->height != height ||
			    level->format != base->format ||
			    level->type != base->type)
				return 0;
			if (width <= 1 && height <= 1)
				break;
			if (width > 1)
				width /= 2;
			if (height > 1)
				height /= 2;
		}
	}

	/* Succeeded: the chain is whole. */
	return 1;
}

/*
 * Whether a texture that is sampled (not read black) is drawn into by the
 * framebuffer in use.  One filtered without mipmaps reads level 0 alone, one
 * with them every level.
 */
static int
samplers_feedback(
	const struct webgl_context *context,
	const struct webgl_texture *texture)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *attachment;
	unsigned place;
	int mipmapped;

	/* The drawing buffer is no texture of the page's. */
	if (context->bindings.framebuffer == NULL)
		return 0;

	/* Each place the texture is in. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	mipmapped = samplers_mipmapped(texture);
	for (place = 0U; place < WEBGL_PLACES; place++) {
		attachment = &framebuffer->places[place];
		if (attachment->object != &texture->object)
			continue;
		if (mipmapped || attachment->level == 0)
			return 1;
	}

	/* Not a loop. */
	return 0;
}

/* Takes off OpenGL ES each texture that reads black at a unit a sampler reads, and notes the unit. */
static void
samplers_hide(
	struct webgl_context *context,
	const unsigned *kinds)
{
	struct webgl_texture *texture;
	GLenum target;
	unsigned unit;
	int black;

	/* Each unit read, by the one kind that reads it. */
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		if (kinds[unit] == 0U)
			continue;
		texture = samplers_texture(context, unit, kinds[unit]);
		if (texture == NULL)
			continue;
		black = samplers_black(context, texture);
		if (!black)
			continue;
		target = GL_TEXTURE_2D;
		if (kinds[unit] == SAMPLER_KIND_CUBE) {
			target = GL_TEXTURE_CUBE_MAP;
			context->hidden_cube |= 1U << unit;
		} else {
			context->hidden_2d |= 1U << unit;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glBindTexture(target, 0U);
	}

	/* The page's active unit stays the layer's note of it. */
	if (context->hidden_2d != 0U || context->hidden_cube != 0U)
		glActiveTexture(context->state.active_texture);
}
