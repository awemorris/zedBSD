/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's cache of glyphs: the coverage of each glyph a text drew, as a
 * mask, kept for the next drawing of the same glyph.  A glyph's mask depends
 * on the font's face, glyph and size, on the linear part of the transform,
 * and on where in a pixel the pen stands (in quarters of a pixel, each way),
 * so those are its key; the text system's generation is in the key too, so
 * a face that was closed or changed gives its glyphs anew.  A colour emoji
 * has no outline and is not drawn here (canvas-text.c draws its picture).
 *
 * The cache belongs to a page (struct canvas_spares holds it) and is used on
 * the page's thread only.  When its masks and records pass
 * CANVAS_GLYPHS_LIMIT, all of them go; a drawing that holds a mask keeps it.
 */

#include "canvas/canvas.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* How many bytes of masks and records the cache holds before it starts over. */
#define CANVAS_GLYPHS_LIMIT	((size_t)4U * 1024U * 1024U)

/* The chains of the cache's table (a power of two). */
#define CANVAS_GLYPHS_BUCKETS	4096U

/* The longest side of a glyph's mask, in pixels; a larger glyph is drawn as a path. */
#define CANVAS_GLYPH_SIDE_MAX	256

/* The farthest a glyph's points may stand from the pen, in pixels, for it to be drawn as a mask. */
#define CANVAS_GLYPH_REACH	4096.0

/*
 * What makes two masks of glyphs the same.  It is zeroed before it is filled,
 * so that two keys are the same when their bytes are.
 */
struct canvas_glyph_key {
	uint64_t generation;
	/* Whether the glyph is a tone mark's moved up (1, or 0); as wide as the field above, so that the key has no padding. */
	uint64_t raised;
	int face;
	unsigned index;
	int bold;
	/* The bits of the font's size and of the transform's a, b, c and d. */
	uint32_t size;
	uint32_t linear[4];
	/* Where the pen stands in its pixel, in quarters (0 to 3). */
	unsigned phase_x;
	unsigned phase_y;
};

/*
 * One glyph kept: its key, the mask (NULL for a glyph without ink, or one
 * too large to keep as a mask: large), and the place of the mask's top left
 * from the pen's pixel.
 */
struct canvas_glyph_entry {
	struct canvas_glyph_key key;
	struct canvas_mask *mask;
	int left;
	int top;
	int large;
	struct canvas_glyph_entry *next;
};

/*
 * The cache: its table of chains (NULL until the first glyph is kept), the
 * bytes of what it holds, and the memory the drawing of a new glyph reuses.
 */
struct canvas_glyphs {
	struct canvas_glyph_entry **buckets;
	size_t bytes;
	struct canvas_glyph_scratch scratch;
	struct vec_path path;
	struct vec_lines lines;
	struct vec_coverage cover;
};

static int canvas_glyph_embolden_radius(struct text_system *system, const struct text_font *font, int face, unsigned index, int bold, const float linear[4]);
static void canvas_glyph_spread(uint8_t *line, size_t step, int count, int radius, uint8_t *copy);
static int canvas_glyph_embolden(struct canvas_glyph_image *image, int radius);
static int canvas_glyph_draw(struct canvas_glyphs *glyphs, struct text_system *system, const struct text_font *font, uint32_t code_point, const struct canvas_glyph_key *key, const float linear[4], struct canvas_glyph_image *image, int *cacheable);
static int canvas_glyph_fits(const struct truetype_glyph_outline *outline, double scale, const float linear[4]);
static int canvas_glyph_mask(struct canvas_glyphs *glyphs, struct canvas_glyph_image *image);
static void canvas_glyph_keep(struct canvas_glyphs *glyphs, const struct canvas_glyph_key *key, const struct canvas_glyph_image *image);
static size_t canvas_glyph_bytes(const struct canvas_mask *mask);
static uint32_t canvas_glyph_bits(float value);
static size_t canvas_glyph_bucket(const struct canvas_glyph_key *key);

/* Makes an empty cache of glyphs.  Returns 0, or ENOMEM. */
int
canvas_glyphs_create(
	struct canvas_glyphs **glyphs)
{
	struct canvas_glyphs *made;

	/* An empty cache: a zeroed path, lines and coverage are empty ones. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the cache. */
	*glyphs = made;
	return 0;
}

/* Forgets every glyph the cache holds (a drawing that holds a mask keeps it). */
void
canvas_glyphs_clear(
	struct canvas_glyphs *glyphs)
{
	struct canvas_glyph_entry *entry;
	struct canvas_glyph_entry *next;
	size_t bucket;

	/* A cache that kept nothing has no table. */
	if (glyphs == NULL || glyphs->buckets == NULL)
		return;

	/* Every chain, its masks let go of. */
	for (bucket = 0; bucket < CANVAS_GLYPHS_BUCKETS; bucket++) {
		for (entry = glyphs->buckets[bucket]; entry != NULL; entry = next) {
			next = entry->next;
			canvas_mask_release(entry->mask);
			free(entry);
		}
		glyphs->buckets[bucket] = NULL;
	}
	glyphs->bytes = 0;
}

/* Forgets the glyphs and frees the cache (NULL: none). */
void
canvas_glyphs_close(
	struct canvas_glyphs *glyphs)
{
	/* A page that got no cache has none to end. */
	if (glyphs == NULL)
		return;

	/* The glyphs, the table and the memory the drawing reused. */
	canvas_glyphs_clear(glyphs);
	free(glyphs->buckets);
	free(glyphs->scratch.points);
	free(glyphs->scratch.ends);
	vec_path_release(&glyphs->path);
	vec_lines_release(&glyphs->lines);
	vec_coverage_release(&glyphs->cover);
	free(glyphs);
}

/*
 * Gives the mask of a glyph as a text draws it: the glyph of a code point
 * (glyph, what text_glyph said of it) in a font, through the linear part of
 * the transform, with the pen phase_x and phase_y quarters of a pixel into
 * its pixel.  The mask is made and kept when the cache has none.  image
 * takes a hold on the mask, which the caller releases (canvas_mask_release);
 * it has no mask for a glyph without ink, and large set for one too large
 * to be drawn as a mask.
 *
 * Returns 0, or ENOMEM.
 */
int
canvas_glyph_take(
	struct canvas_glyphs *glyphs,
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	const struct text_glyph *glyph,
	const float linear[4],
	unsigned phase_x,
	unsigned phase_y,
	struct canvas_glyph_image *image)
{
	struct canvas_glyph_key key;
	struct canvas_glyph_entry *entry;
	size_t index;
	int cacheable;
	int error;

	/* Nothing to draw yet. */
	memset(image, 0, sizeof(*image));

	/* The key of the glyph as this drawing sees it. */
	memset(&key, 0, sizeof(key));
	key.generation = portable_atomic_load(&system->generation, PORTABLE_ACQUIRE);
	key.face = glyph->face;
	key.index = glyph->index;
	if (TRUETYPE_IS_RAISED(code_point))
		key.raised = 1U;
	key.bold = glyph->bold;
	key.size = canvas_glyph_bits(font->size);
	for (index = 0; index < 4U; index++)
		key.linear[index] = canvas_glyph_bits(linear[index]);
	key.phase_x = phase_x;
	key.phase_y = phase_y;

	/* A glyph kept from an earlier drawing. */
	if (glyphs->buckets != NULL) {
		for (entry = glyphs->buckets[canvas_glyph_bucket(&key)]; entry != NULL; entry = entry->next) {
			if (memcmp(&entry->key, &key, sizeof(key)) != 0)
				continue;
			canvas_mask_retain(entry->mask);
			image->mask = entry->mask;
			image->left = entry->left;
			image->top = entry->top;
			image->large = entry->large;
			return 0;
		}
	}

	/* A new one is drawn from its outline, and kept when it can be. */
	error = canvas_glyph_draw(glyphs, system, font, code_point, &key, linear, image, &cacheable);
	if (error != 0)
		return error;
	if (cacheable)
		canvas_glyph_keep(glyphs, &key, image);

	/* Succeeded: the caller holds the mask, when there is one. */
	return 0;
}

/*
 * Draws the mask of a glyph from its outline into image; *cacheable says
 * whether the cache may keep it (not when the outline could not be had, or
 * came from another face than the glyph's).  Returns 0, or ENOMEM.
 */
static int
canvas_glyph_draw(
	struct canvas_glyphs *glyphs,
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	const struct canvas_glyph_key *key,
	const float linear[4],
	struct canvas_glyph_image *image,
	int *cacheable)
{
	struct truetype_glyph_outline outline;
	struct canvas_glyph_map map;
	struct vec_matrix local;
	unsigned units_per_em;
	unsigned from;
	unsigned contour;
	double scale;
	int face;
	int fits;
	int error;

	/* The outline; a glyph whose outline cannot be had draws as nothing. */
	*cacheable = 0;
	units_per_em = 0U;
	face = -1;
	error = canvas_glyph_read(system, font, code_point, &glyphs->scratch, &outline, &units_per_em, &face);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	if (face == key->face)
		*cacheable = 1;
	if (units_per_em == 0U)
		return 0;

	/* A glyph too large for a mask is left to the path. */
	scale = (double)font->size / (double)units_per_em;
	fits = canvas_glyph_fits(&outline, scale, linear);
	if (!fits) {
		image->large = 1;
		return 0;
	}

	/* The contours as a path whose pen stands at its phase in the pixel (0, 0). */
	local.a = linear[0];
	local.b = linear[1];
	local.c = linear[2];
	local.d = linear[3];
	local.e = (float)key->phase_x * 0.25f;
	local.f = (float)key->phase_y * 0.25f;
	map.x = 0.0;
	map.y = 0.0;
	map.scale_x = scale;
	map.scale_y = scale;
	vec_path_reset(&glyphs->path);
	from = 0U;
	for (contour = 0; contour < outline.contour_count; contour++) {
		if (outline.contour_ends[contour] >= outline.point_count)
			break;
		canvas_glyph_contour(&glyphs->path, &local, &map, outline.points + from, outline.contour_ends[contour] + 1U - from);
		from = outline.contour_ends[contour] + 1U;
	}

	/* The path's coverage, made into the mask, then synthetically emboldened when bold without a bold face. */
	error = canvas_glyph_mask(glyphs, image);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		*cacheable = 0;
	if (error == 0 && image->mask != NULL) {
		int radius;

		radius = canvas_glyph_embolden_radius(system, font, face, key->index, key->bold, linear);
		if (radius > 0) {
			error = canvas_glyph_embolden(image, radius);
			if (error == ENOMEM)
				return ENOMEM;
			if (error != 0)
				*cacheable = 0;
		}
	}

	/* Succeeded: the image of the glyph, which may have no ink. */
	return 0;
}

/*
 * Computes the synthetic emboldening radius in 1/256 pixels for a bold glyph
 * whose face has no bold companion, matching the text system's emboldening.
 */
static int
canvas_glyph_embolden_radius(
	struct text_system *system,
	const struct text_font *font,
	int face,
	unsigned index,
	int bold,
	const float linear[4])
{
	double sx;
	double sy;
	double drawn;
	double ratio;

	if (!bold || face < 0 || face >= TEXT_FACES || system->faces[face].face == NULL)
		return 0;
	if (truetype_glyph_bold_face(system->faces[face].face, index))
		return 0;
	sx = hypot((double)linear[0], (double)linear[1]);
	sy = hypot((double)linear[2], (double)linear[3]);
	drawn = (double)font->size * 0.5 * (sx + sy);
	if (drawn <= 0.0)
		return 0;
	ratio = 1.0 / 24.0;
	if (drawn >= 36.0)
		ratio = 1.0 / 32.0;
	else if (drawn > 9.0)
		ratio = 1.0 / 24.0 + (drawn - 9.0) * (1.0 / 32.0 - 1.0 / 24.0) / 27.0;
	return (int)(drawn * ratio * 128.0 + 0.5);
}

/* Dilates one row or column of coverage bytes by radius (in 1/256 pixels). */
static void
canvas_glyph_spread(
	uint8_t *line,
	size_t step,
	int count,
	int radius,
	uint8_t *copy)
{
	int whole;
	int value;
	int next;
	int k;
	int x;

	for (x = 0; x < count; x++)
		copy[x] = line[(size_t)x * step];
	whole = radius >> 8;
	for (x = 0; x < count; x++) {
		value = 0;
		for (k = x - whole; k <= x + whole; k++) {
			if (k >= 0 && k < count && copy[k] > value)
				value = copy[k];
		}
		next = 0;
		k = x - whole - 1;
		if (k >= 0)
			next = copy[k];
		k = x + whole + 1;
		if (k < count && copy[k] > next)
			next = copy[k];
		if (next > value)
			value += ((next - value) * (radius & 255) + 128) >> 8;
		line[(size_t)x * step] = (uint8_t)value;
	}
}

/* Replaces image->mask with a padded, synthetically emboldened copy. */
static int
canvas_glyph_embolden(
	struct canvas_glyph_image *image,
	int radius)
{
	struct canvas_mask *old_mask;
	struct canvas_mask *grown;
	uint8_t *copy;
	int margin;
	int width;
	int height;
	int y;
	int x;

	old_mask = image->mask;
	margin = (radius + 255) >> 8;
	if (margin <= 0)
		return 0;
	width = old_mask->width + 2 * margin;
	height = old_mask->height + 2 * margin;
	if (width > CANVAS_GLYPH_SIDE_MAX || height > CANVAS_GLYPH_SIDE_MAX) {
		canvas_mask_release(old_mask);
		image->mask = NULL;
		image->large = 1;
		return 0;
	}
	grown = canvas_mask_create(width, height);
	if (grown == NULL)
		return ENOMEM;
	grown->kept = 1;
	for (y = 0; y < old_mask->height; y++) {
		memcpy(grown->alpha + (size_t)(y + margin) * (size_t)width + (size_t)margin,
		    old_mask->alpha + (size_t)y * (size_t)old_mask->width,
		    (size_t)old_mask->width);
	}
	copy = malloc((size_t)(width > height ? width : height));
	if (copy == NULL) {
		canvas_mask_release(grown);
		return ENOMEM;
	}
	for (y = 0; y < height; y++)
		canvas_glyph_spread(grown->alpha + (size_t)y * (size_t)width, 1U, width, radius, copy);
	for (x = 0; x < width; x++)
		canvas_glyph_spread(grown->alpha + (size_t)x, (size_t)width, height, radius, copy);
	free(copy);
	canvas_mask_release(old_mask);
	image->mask = grown;
	image->left -= margin;
	image->top -= margin;
	return 0;
}

/*
 * Tells whether a glyph's points, through the scale and the linear part of
 * the transform, stand within reach of the pen and span no more than a mask
 * holds.
 */
static int
canvas_glyph_fits(
	const struct truetype_glyph_outline *outline,
	double scale,
	const float linear[4])
{
	double x;
	double y;
	double point_x;
	double point_y;
	double low_x;
	double low_y;
	double high_x;
	double high_y;
	unsigned index;

	/* The box of the points, the curves' control points among them (which hold the curves). */
	low_x = 0.0;
	low_y = 0.0;
	high_x = 0.0;
	high_y = 0.0;
	for (index = 0; index < outline->point_count; index++) {
		point_x = (double)outline->points[index].x * scale;
		point_y = -(double)outline->points[index].y * scale;
		x = (double)linear[0] * point_x + (double)linear[2] * point_y;
		y = (double)linear[1] * point_x + (double)linear[3] * point_y;
		if (!(fabs(x) <= CANVAS_GLYPH_REACH && fabs(y) <= CANVAS_GLYPH_REACH))
			return 0;
		if (index == 0U || x < low_x)
			low_x = x;
		if (index == 0U || x > high_x)
			high_x = x;
		if (index == 0U || y < low_y)
			low_y = y;
		if (index == 0U || y > high_y)
			high_y = y;
	}

	/* The span, with a pixel left for the pen's phase and the rounding outward. */
	if (high_x - low_x > (double)(CANVAS_GLYPH_SIDE_MAX - 2))
		return 0;
	if (high_y - low_y > (double)(CANVAS_GLYPH_SIDE_MAX - 2))
		return 0;
	return 1;
}

/*
 * Rasterizes the glyph's path by the nonzero rule and copies its coverage
 * into a new mask of image (none for a path that covers nothing).  Returns
 * 0, ENOMEM, or another error for a path the rasterizer refused.
 */
static int
canvas_glyph_mask(
	struct canvas_glyphs *glyphs,
	struct canvas_glyph_image *image)
{
	struct vec_path_view view;
	struct canvas_mask *mask;
	const struct vec_tile *tile;
	const struct vec_run *run;
	size_t index;
	int32_t left;
	int32_t top;
	int32_t width;
	int32_t height;
	int32_t first;
	int32_t last;
	int32_t row;
	int32_t column;
	int error;

	/* A path with no commands covers nothing; a failed one reports its error. */
	if (glyphs->path.error != 0)
		return glyphs->path.error;
	if (glyphs->path.verb_count == 0U)
		return 0;

	/* The polylines and their coverage, with no clip (the glyph is placed later). */
	vec_path_view_of(&glyphs->path, &view);
	vec_lines_reset(&glyphs->lines);
	error = vec_flatten(&view, NULL, VEC_TOLERANCE_DEFAULT, &glyphs->lines);
	if (error != 0)
		return error;
	error = vec_rasterize(&glyphs->lines, VEC_FILL_NONZERO, 0.0f, 0.0f, NULL, &glyphs->cover);
	if (error != 0)
		return error;

	/* The box of the ink; nothing when the path covers no pixel. */
	left = glyphs->cover.bounds.left;
	top = glyphs->cover.bounds.top;
	width = glyphs->cover.bounds.right - left;
	height = glyphs->cover.bounds.bottom - top;
	if (width <= 0 || height <= 0)
		return 0;
	if (width > CANVAS_GLYPH_SIDE_MAX || height > CANVAS_GLYPH_SIDE_MAX) {
		image->large = 1;
		return 0;
	}
	mask = canvas_mask_create(width, height);
	if (mask == NULL)
		return ENOMEM;
	mask->kept = 1;

	/* The runs of full tiles, cut to the box. */
	for (index = 0; index < glyphs->cover.run_count; index++) {
		run = &glyphs->cover.runs[index];
		first = run->tx * VEC_TILE_SIZE - left;
		last = (run->tx + run->count) * VEC_TILE_SIZE - left;
		if (first < 0)
			first = 0;
		if (last > width)
			last = width;
		if (last <= first)
			continue;
		for (row = run->ty * VEC_TILE_SIZE - top; row < run->ty * VEC_TILE_SIZE - top + VEC_TILE_SIZE; row++) {
			if (row < 0 || row >= height)
				continue;
			memset(mask->alpha + (size_t)row * (size_t)width + (size_t)first, 255, (size_t)(last - first));
		}
	}

	/* The partly covered tiles, their alphas inside the box. */
	for (index = 0; index < glyphs->cover.tile_count; index++) {
		tile = &glyphs->cover.tiles[index];
		for (row = 0; row < VEC_TILE_SIZE; row++) {
			if (tile->ty * VEC_TILE_SIZE + row - top < 0 || tile->ty * VEC_TILE_SIZE + row - top >= height)
				continue;
			for (column = 0; column < VEC_TILE_SIZE; column++) {
				if (tile->tx * VEC_TILE_SIZE + column - left < 0 || tile->tx * VEC_TILE_SIZE + column - left >= width)
					continue;
				mask->alpha[(size_t)(tile->ty * VEC_TILE_SIZE + row - top) * (size_t)width + (size_t)(tile->tx * VEC_TILE_SIZE + column - left)] = tile->alpha[row * VEC_TILE_SIZE + column];
			}
		}
	}

	/* Succeeded: the mask and its place from the pen's pixel. */
	image->mask = mask;
	image->left = left;
	image->top = top;
	return 0;
}

/*
 * Keeps a glyph in the cache, holding its mask once more, after forgetting
 * everything when it would pass the limit.  Memory short keeps nothing.
 */
static void
canvas_glyph_keep(
	struct canvas_glyphs *glyphs,
	const struct canvas_glyph_key *key,
	const struct canvas_glyph_image *image)
{
	struct canvas_glyph_entry *entry;
	size_t bytes;
	size_t bucket;

	/* The table, made with the first glyph kept. */
	if (glyphs->buckets == NULL) {
		glyphs->buckets = calloc(CANVAS_GLYPHS_BUCKETS, sizeof(*glyphs->buckets));
		if (glyphs->buckets == NULL)
			return;
	}

	/* A cache that would grow past its limit starts over. */
	bytes = canvas_glyph_bytes(image->mask);
	if (glyphs->bytes + bytes > CANVAS_GLYPHS_LIMIT)
		canvas_glyphs_clear(glyphs);

	/* The entry at the head of its chain. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return;
	entry->key = *key;
	canvas_mask_retain(image->mask);
	entry->mask = image->mask;
	entry->left = image->left;
	entry->top = image->top;
	entry->large = image->large;
	bucket = canvas_glyph_bucket(key);
	entry->next = glyphs->buckets[bucket];
	glyphs->buckets[bucket] = entry;
	glyphs->bytes += bytes;
}

/* The bytes a glyph kept takes: its entry and its mask (NULL: none). */
static size_t
canvas_glyph_bytes(
	const struct canvas_mask *mask)
{
	size_t bytes;

	/* The entry, and the mask's record and alphas. */
	bytes = sizeof(struct canvas_glyph_entry);
	if (mask != NULL)
		bytes += sizeof(*mask) + (size_t)mask->width * (size_t)mask->height;
	return bytes;
}

/* Gives the bits of a number, which a key holds it by. */
static uint32_t
canvas_glyph_bits(
	float value)
{
	uint32_t bits;

	/* The bytes of the float, read as an integer. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The chain of the table a key belongs to: an FNV-1a hash of its bytes. */
static size_t
canvas_glyph_bucket(
	const struct canvas_glyph_key *key)
{
	const unsigned char *bytes;
	uint32_t hash;
	size_t index;

	/* Each byte of the key. */
	bytes = (const unsigned char *)key;
	hash = 2166136261U;
	for (index = 0; index < sizeof(*key); index++) {
		hash ^= bytes[index];
		hash *= 16777619U;
	}
	return (size_t)(hash & (CANVAS_GLYPHS_BUCKETS - 1U));
}
