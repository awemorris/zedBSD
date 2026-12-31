/* -*- coding: utf-8; indent-tabs-mode: t; tab-width: 8; c-basic-offset: 8; -*- */

/*
 * Playfield Engine
 * Glyph HAL for OpenGL
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 1996-2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include <strato/strato.h>

#include <ctype.h>
#include <assert.h>

/*
 * Shared glyph compositing forward declarations
 */
static void draw_glyph_func(
	unsigned char * RESTRICT font,
	int font_width,
	int font_height,
	int margin_left,
	int margin_top,
	hal_pixel_t * RESTRICT image,
	int image_width,
	int image_height,
	int image_x,
	int image_y,
	hal_pixel_t color);
static void draw_glyph_dim_func(
	unsigned char * RESTRICT font,
	int font_width,
	int font_height,
	int margin_left,
	int margin_top,
	hal_pixel_t * RESTRICT image,
	int image_width,
	int image_height,
	int image_x,
	int image_y,
	hal_pixel_t color);

#if !defined(HAL_USE_OWN_FONT)

/*
 * FreeType2 headers
 */

#include <ft2build.h>

#include FT_FREETYPE_H
#include <freetype/ftstroke.h>

/*
 * The scale constant
 */
#define SCALE	(64)

/*
 * FreeType2 objects
 */
static FT_Library library;
static FT_Face face[HAL_GLYPH_DATA_COUNT];
static FT_Byte *file_content[HAL_GLYPH_DATA_COUNT];

/*
 * Forward declarations
 */
static bool draw_glyph_with_outline(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim);
static bool draw_glyph_without_outline(
	struct hal_image *img,
	int font_type,
	int font_size,
	int base_font_size,
	int x,
	int y,
	hal_pixel_t color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim);

#else

#include "fontstroke.h"

#include <truetype/truetype.h>

#include <stdlib.h>
#include <string.h>

/* Font slots and cached pixel size per slot. */
static struct truetype_face *face[HAL_GLYPH_DATA_COUNT];
static uint8_t *file_content[HAL_GLYPH_DATA_COUNT];
static int last_pixel_size[HAL_GLYPH_DATA_COUNT];

/* Forward declarations for the own-font renderer. */
static bool own_draw_glyph_with_outline(struct hal_image *img, int font_index, int font_size, int base_font_size, int outline_size, int x, int y, hal_pixel_t color, hal_pixel_t outline_color, unsigned glyph_index, int *ret_w, int *ret_h, bool is_dim);
static bool own_draw_glyph_without_outline(struct hal_image *img, int font_index, int font_size, int base_font_size, int x, int y, hal_pixel_t color, unsigned glyph_index, int *ret_w, int *ret_h, bool is_dim);
static void draw_missing_glyph_box(struct hal_image *img, int font_size, int base_font_size, int outline_size, int x, int y, hal_pixel_t color, hal_pixel_t outline_color, int *ret_w, int *ret_h, bool is_dim);

#endif /* !defined(HAL_USE_OWN_FONT) */

#if !defined(HAL_USE_OWN_FONT)

/*
 * Initialize the font render.
 */
bool
hal_init_glyph(void)
{
#ifdef USE_DLL
	cleanup_glyph();
#endif
	return true;
}

/*
 * Cleanup the font renderer.
 */
void
hal_cleanup_glyph(void)
{
	int i;

	for (i = 0; i < HAL_GLYPH_DATA_COUNT; i++)
		hal_destroy_glyph_data(i);

	if (library != NULL) {
		FT_Done_FreeType(library);
		library = NULL;
	}
}

/*
 * Load a font file.
 */
bool
hal_load_glyph_data(
	int index,
	const uint8_t *data,
	size_t len)
{
	FT_Error err;

	assert(index >= 0 && index < HAL_GLYPH_DATA_COUNT);

	/* Initialize FreeType2 if required. */
	if (library == NULL) {
		err = FT_Init_FreeType(&library);
		if (err != 0) {
			hal_log_error("FT_Init_FreeType() failed.");
			return false;
		}
	}

	/* Destroy a font if required. */
	hal_destroy_glyph_data(index);

	/* Allocate a buffer to hold the data. */
	file_content[index] = malloc(len);
	if (file_content[index] == NULL) {
		hal_log_out_of_memory();
		return false;
	}

	/* Copy the data. */
	memcpy(file_content[index], data, len);

	/* Load the content font. */
	err = FT_New_Memory_Face(library,
				 file_content[index],
				 (FT_Long)len,
				 0,
				 &face[index]);
	if (err != 0) {
		hal_log_error("Failed to load a font file.");
		return false;
	}

	/* Preload font glyphs. */
	hal_get_glyph_width(index, 8, 'A');

	return true;
}

/*
 * Destroy a font.
 */
void
hal_destroy_glyph_data(
	int index)
{
	if (face[index] != NULL) {
		FT_Done_Face(face[index]);
		face[index] = NULL;
	}
	if (file_content[index] != NULL) {
		free(file_content[index]);
		file_content[index] = NULL;
	}
}

#else

/*
 * Initialize the font renderer.
 */
bool
hal_init_glyph(void)
{
	/* Reports successful initialization. */
	return true;
}

/*
 * Cleanup the font renderer.
 */
void
hal_cleanup_glyph(void)
{
	int i;

	/* Releases every loaded font slot in order. */
	for (i = 0; i < HAL_GLYPH_DATA_COUNT; i++)
		hal_destroy_glyph_data(i);
}

/*
 * Load a font file into a glyph slot.
 */
bool
hal_load_glyph_data(
	int index,
	const uint8_t *data,
	size_t len)
{
	int error;

	assert(index >= 0 && index < HAL_GLYPH_DATA_COUNT);

	/* Rejects out-of-range slots and empty font buffers. */
	if (index < 0 || index >= HAL_GLYPH_DATA_COUNT ||
	    data == NULL || len == 0) {
		hal_log_error("Invalid font data arguments.");
		return false;
	}

	/* Releases any font already bound to this slot. */
	hal_destroy_glyph_data(index);

	/* Copies the caller's font bytes so the face outlives the call. */
	file_content[index] = malloc(len);
	if (file_content[index] == NULL) {
		hal_log_out_of_memory();
		return false;
	}

	memcpy(file_content[index], data, len);

	/* Opens the face over the owned font memory. */
	error = truetype_open(file_content[index], len, 0U, &face[index]);
	if (error != 0) {
		hal_log_error("Failed to load a font file.");
		free(file_content[index]);
		file_content[index] = NULL;
		face[index] = NULL;
		return false;
	}

	last_pixel_size[index] = 0;

	/* Preloads an ASCII glyph as the FreeType branch does. */
	hal_get_glyph_width(index, 8, 'A');

	/* Reports successful font loading. */
	return true;
}

/*
 * Destroy a font slot.
 */
void
hal_destroy_glyph_data(
	int index)
{
	/* Ignores out-of-range slot indices safely. */
	if (index < 0 || index >= HAL_GLYPH_DATA_COUNT)
		return;

	/* Closes the face before freeing the memory buffer it points into. */
	if (face[index] != NULL) {
		truetype_close(face[index]);
		face[index] = NULL;
	}

	if (file_content[index] != NULL) {
		free(file_content[index]);
		file_content[index] = NULL;
	}

	last_pixel_size[index] = 0;
}

/*
 * Draw a glyph with or without an outline.
 */
bool
hal_draw_glyph(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	unsigned glyph_index;
	int error;
	bool ok;

	/* Validates output pointers and font slot state. */
	if (ret_w == NULL || ret_h == NULL)
		return false;
	if (font_index < 0 || font_index >= HAL_GLYPH_DATA_COUNT ||
	    face[font_index] == NULL || font_size <= 0) {
		*ret_w = 0;
		*ret_h = 0;
		return false;
	}

	/* Updates the face pixel size only when it differs from the last size. */
	if (last_pixel_size[font_index] != font_size) {
		error = truetype_set_pixel_size(face[font_index], (unsigned)font_size);
		if (error != 0) {
			hal_log_error("truetype_set_pixel_size() failed.");
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}
		last_pixel_size[font_index] = font_size;
	}

	/* Maps the Unicode codepoint to a glyph index (0 for missing glyphs). */
	glyph_index = truetype_glyph_index(face[font_index], codepoint);

	/* Draws with or without outline depending on outline_size. */
	if (outline_size <= 0) {
		ok = own_draw_glyph_without_outline(img,
						    font_index,
						    font_size,
						    base_font_size,
						    x,
						    y,
						    color,
						    glyph_index,
						    ret_w,
						    ret_h,
						    is_dim);
	} else {
		ok = own_draw_glyph_with_outline(img,
						 font_index,
						 font_size,
						 base_font_size,
						 outline_size,
						 x,
						 y,
						 color,
						 outline_color,
						 glyph_index,
						 ret_w,
						 ret_h,
						 is_dim);
	}

	/* Reports whether glyph rendering succeeded. */
	return ok;
}

/* Draws an outlined glyph by compositing the stroke and then the body. */
static bool
own_draw_glyph_with_outline(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	unsigned glyph_index,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	struct truetype_glyph stroke_box;
	struct truetype_glyph body_box;
	unsigned char *stroke_bitmap;
	unsigned char *body_bitmap;
	size_t stroke_size;
	size_t body_size;
	int descent;
	int error;

	/* Queries the stroked bounding box and advance without rasterizing yet. */
	error = strato_font_stroke(face[font_index],
				   glyph_index,
				   font_size,
				   (float)outline_size,
				   &stroke_box,
				   NULL,
				   0U,
				   0U);
	if (error != 0) {
		hal_log_error("strato_font_stroke() failed.");
		*ret_w = 0;
		*ret_h = 0;
		return false;
	}

	/* Synthesizes a missing-glyph mark when glyph 0 has no outline. */
	if (glyph_index == 0U &&
	    (stroke_box.width == 0U || stroke_box.height == 0U)) {
		draw_missing_glyph_box(img,
				       font_size,
				       base_font_size,
				       outline_size,
				       x,
				       y,
				       color,
				       outline_color,
				       ret_w,
				       ret_h,
				       is_dim);
		return true;
	}

	/* Draws the outline silhouette and the body when a target image is given. */
	if (img != NULL && stroke_box.width > 0U && stroke_box.height > 0U) {
		stroke_size = (size_t)stroke_box.width * (size_t)stroke_box.height;
		stroke_bitmap = malloc(stroke_size);
		if (stroke_bitmap == NULL) {
			hal_log_out_of_memory();
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		error = strato_font_stroke(face[font_index],
					   glyph_index,
					   font_size,
					   (float)outline_size,
					   &stroke_box,
					   stroke_bitmap,
					   (size_t)stroke_box.width,
					   stroke_size);
		if (error != 0) {
			free(stroke_bitmap);
			hal_log_error("strato_font_stroke() failed.");
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		if (!is_dim) {
			draw_glyph_func(stroke_bitmap,
					(int)stroke_box.width,
					(int)stroke_box.height,
					stroke_box.left,
					font_size - stroke_box.top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					outline_color);
		} else {
			draw_glyph_dim_func(stroke_bitmap,
					    (int)stroke_box.width,
					    (int)stroke_box.height,
					    stroke_box.left,
					    font_size - stroke_box.top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    outline_color);
		}
		free(stroke_bitmap);

		error = truetype_glyph_metrics(face[font_index], glyph_index, &body_box);
		if (error != 0) {
			hal_log_error("truetype_glyph_metrics() failed.");
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		if (body_box.width > 0U && body_box.height > 0U) {
			body_size = (size_t)body_box.width * (size_t)body_box.height;
			body_bitmap = malloc(body_size);
			if (body_bitmap == NULL) {
				hal_log_out_of_memory();
				*ret_w = 0;
				*ret_h = 0;
				return false;
			}

			error = truetype_render_glyph(face[font_index],
						      glyph_index,
						      &body_box,
						      body_bitmap,
						      (size_t)body_box.width,
						      body_size);
			if (error != 0) {
				free(body_bitmap);
				hal_log_error("truetype_render_glyph() failed.");
				*ret_w = 0;
				*ret_h = 0;
				return false;
			}

			if (!is_dim) {
				draw_glyph_func(body_bitmap,
						(int)body_box.width,
						(int)body_box.height,
						body_box.left,
						font_size - body_box.top,
						img->pixels,
						img->width,
						img->height,
						x,
						y - (font_size - base_font_size),
						color);
			} else {
				draw_glyph_dim_func(body_bitmap,
						    (int)body_box.width,
						    (int)body_box.height,
						    body_box.left,
						    font_size - body_box.top,
						    img->pixels,
						    img->width,
						    img->height,
						    x,
						    y - (font_size - base_font_size),
						    color);
			}
			free(body_bitmap);
		}

		hal_notify_image_update(img);
	}

	/* Reports advance width and total height including descent below baseline. */
	descent = (int)stroke_box.height - stroke_box.top;
	*ret_w = stroke_box.advance;
	*ret_h = font_size + descent;

	return true;
}

/* Draws an unstroked glyph into img and reports its advance and height. */
static bool
own_draw_glyph_without_outline(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int x,
	int y,
	hal_pixel_t color,
	unsigned glyph_index,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	struct truetype_glyph metrics;
	unsigned char *bitmap;
	size_t bitmap_size;
	int descent;
	int error;

	/* Measures the glyph's box and advance at the current face size. */
	error = truetype_glyph_metrics(face[font_index], glyph_index, &metrics);
	if (error != 0) {
		hal_log_error("truetype_glyph_metrics() failed.");
		*ret_w = 0;
		*ret_h = 0;
		return false;
	}

	/* Synthesizes a missing-glyph mark when glyph 0 has no outline. */
	if (glyph_index == 0U &&
	    (metrics.width == 0U || metrics.height == 0U)) {
		draw_missing_glyph_box(img,
				       font_size,
				       base_font_size,
				       0,
				       x,
				       y,
				       color,
				       0U,
				       ret_w,
				       ret_h,
				       is_dim);
		return true;
	}

	/* Rasterizes and composites the glyph when a target image is supplied. */
	if (img != NULL && metrics.width > 0U && metrics.height > 0U) {
		if (metrics.width > STRATO_FONT_STROKE_MAX_DIM ||
		    metrics.height > STRATO_FONT_STROKE_MAX_DIM) {
			hal_log_error("Glyph dimensions exceed maximum.");
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		bitmap_size = (size_t)metrics.width * (size_t)metrics.height;
		bitmap = malloc(bitmap_size);
		if (bitmap == NULL) {
			hal_log_out_of_memory();
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		error = truetype_render_glyph(face[font_index],
					      glyph_index,
					      &metrics,
					      bitmap,
					      (size_t)metrics.width,
					      bitmap_size);
		if (error != 0) {
			free(bitmap);
			hal_log_error("truetype_render_glyph() failed.");
			*ret_w = 0;
			*ret_h = 0;
			return false;
		}

		if (!is_dim) {
			draw_glyph_func(bitmap,
					(int)metrics.width,
					(int)metrics.height,
					metrics.left,
					font_size - metrics.top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					color);
		} else {
			draw_glyph_dim_func(bitmap,
					    (int)metrics.width,
					    (int)metrics.height,
					    metrics.left,
					    font_size - metrics.top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    color);
		}
		free(bitmap);

		hal_notify_image_update(img);
	}

	/* Reports advance width and total height including descent below baseline. */
	descent = (int)metrics.height - metrics.top;
	*ret_w = metrics.advance;
	*ret_h = font_size + descent;

	return true;
}

/* Draws a fallback hollow rectangle when glyph 0 lacks an outline in the font. */
static void
draw_missing_glyph_box(
	struct hal_image *img,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	unsigned char *bitmap;
	int box_w;
	int box_h;
	int row;
	int col;
	int advance;
	hal_pixel_t draw_color;

	UNUSED_PARAMETER(outline_size);
	UNUSED_PARAMETER(outline_color);

	/* Chooses a compact box size scaled to font_size. */
	box_w = font_size / 2;
	if (box_w < 4)
		box_w = 4;
	box_h = (font_size * 3) / 4;
	if (box_h < 4)
		box_h = 4;
	advance = box_w + 2;

	/* Draws the hollow rectangle into img when requested. */
	if (img != NULL && box_w <= (int)STRATO_FONT_STROKE_MAX_DIM &&
	    box_h <= (int)STRATO_FONT_STROKE_MAX_DIM) {
		bitmap = calloc((size_t)box_w * (size_t)box_h, 1U);
		if (bitmap != NULL) {
			for (row = 0; row < box_h; row++) {
				for (col = 0; col < box_w; col++) {
					if (row == 0 || row == box_h - 1 ||
					    col == 0 || col == box_w - 1)
						bitmap[(size_t)row * (size_t)box_w + (size_t)col] = 255U;
				}
			}

			draw_color = color;
			if (!is_dim) {
				draw_glyph_func(bitmap,
						box_w,
						box_h,
						1,
						font_size - box_h,
						img->pixels,
						img->width,
						img->height,
						x,
						y - (font_size - base_font_size),
						draw_color);
			} else {
				draw_glyph_dim_func(bitmap,
						    box_w,
						    box_h,
						    1,
						    font_size - box_h,
						    img->pixels,
						    img->width,
						    img->height,
						    x,
						    y - (font_size - base_font_size),
						    draw_color);
			}
			free(bitmap);
			hal_notify_image_update(img);
		}
	}

	*ret_w = advance;
	*ret_h = font_size;
}

#endif /* !defined(HAL_USE_OWN_FONT) */

/*
 * Get a top character of a utf-8 string as a utf-32.
 */
int
hal_utf8_to_utf32(
	const char *mbs,
	uint32_t *wc)
{
	size_t mbslen, octets, i;
	uint32_t ret;

	assert(mbs != NULL);

	/* If mbs is empty. */
	mbslen = strlen(mbs);
	if(mbslen == 0)
		return 0;

	/* Check the first byte, get an octet count. */
	if (mbs[0] == '\0')
		octets = 0;
	else if ((mbs[0] & 0x80) == 0)
		octets = 1;
	else if ((mbs[0] & 0xe0) == 0xc0)
		octets = 2;
	else if ((mbs[0] & 0xf0) == 0xe0)
		octets = 3;
	else if ((mbs[0] & 0xf8) == 0xf0)
		octets = 4;
	else
		return -1;	/* Not suppoerted. */

	/* Check the mbs length. */
	if (mbslen < octets)
		return -1;	/* mbs is too short. */

	/* Check for 2-4 bytes. */
	for (i = 1; i < octets; i++) {
		if((mbs[i] & 0xc0) != 0x80)
			return -1;	/* Non-understandable */
	}

	/* Compose a utf-32 character. */
	switch (octets) {
	case 0:
		ret = 0;
		break;
	case 1:
		ret = (uint32_t)mbs[0];
		break;
	case 2:
		ret = (uint32_t)(((mbs[0] & 0x1f) << 6) |
				 (mbs[1] & 0x3f));
		break;
	case 3:
		ret = (uint32_t)(((mbs[0] & 0x0f) << 12) |
				 ((mbs[1] & 0x3f) << 6) |
				 (mbs[2] & 0x3f));
		break;
	case 4:
		ret = (uint32_t)(((mbs[0] & 0x07) << 18) |
				 ((mbs[1] & 0x3f) << 12) |
				 ((mbs[2] & 0x3f) << 6) |
				 (mbs[3] & 0x3f));
		break;
	default:
		/* never come here */
		assert(0);
		return -1;
	}

	/* Store the result. */
	if(wc != NULL)
		*wc = ret;

	/* Return the octet count. */
	return (int)octets;
}

/*
 * Get a characters of a utf-8 string.
 */
int
hal_count_utf8_chars(
	const char *mbs)
{
	int count;
	int mblen;

	count = 0;
	while (*mbs != '\0') {
		mblen = hal_utf8_to_utf32(mbs, NULL);
		if (mblen == -1)
			return -1;
		count++;
		mbs += mblen;
	}
	return count;
}

/*
 * Get a width for a character.
 */
int
hal_get_glyph_width(
	int slot,
	int size,
	uint32_t codepoint)
{
	int w, h;

	w = h = 0;

	hal_draw_glyph(NULL,
		       slot,
		       size,
		       size,
		       0,
		       0,
		       0,
		       0,
		       0,
		       codepoint, &w, &h, false);

	return w;
}

/*
 * Get a height for a character.
 */
int
hal_get_glyph_height(
	int slot,
	int size,
	uint32_t codepoint)
{
	int w, h;

	w = h = 0;

	hal_draw_glyph(NULL,
		       slot,
		       size,
		       size,
		       0,
		       0,
		       0,
		       0,
		       0,
		       codepoint,
		       &w,
		       &h,
		       false);

	return h;
}

/*
 * Get a width for a character.
 */
void
hal_get_glyph_width_and_height(
	int slot,
	int size,
	uint32_t codepoint,
	int *width,
	int *height)
{
	int w, h;

	w = h = 0;

	hal_draw_glyph(NULL,
		       slot,
		       size,
		       size,
		       0,
		       0,
		       0,
		       0,
		       0,
		       codepoint, &w, &h, false);

	*width = w;
	*height = h;
}

/*
 * Get a width for a string.
 */
int
hal_get_string_width(
	int font_index,
	int font_size,
	const char *mbs)
{
	uint32_t c;
	int mblen, w;

	/* Calc for each character. */
	w = 0;
	c = 0; /* warning avoidance on gcc 5.3.1 */
	while (*mbs != '\0') {
		/* Get a character. */
		mblen = hal_utf8_to_utf32(mbs, &c);
		if (mblen == -1)
			return -1;

		/* Get a character width. */
		w += hal_get_glyph_width(font_index, font_size, c);

		/* Move to a next character. */
		mbs += mblen;
	}
	return w;
}

/*
 * Get a height for a string.
 */
int
hal_get_string_height(
	int font_type,
	int font_size,
	const char *mbs)
{
	uint32_t c;
	int mblen, w;

	/* Calc for each character.s */
	w = 0;
	c = 0; /* warning avoidance on gcc 5.3.1 */
	while (*mbs != '\0') {
		/* Get a character. */
		mblen = hal_utf8_to_utf32(mbs, &c);
		if (mblen == -1)
			return -1;

		/* Get a character height. */
		w += hal_get_glyph_height(font_type, font_size, c);

		/* Move to a next character. */
		mbs += mblen;
	}
	return w;
}

/*
 * Get a width and a height for a string.
 */
void
hal_get_string_width_and_height(
	int slot,
	int size,
	const char *mbs,
	int *width,
	int *height)
{
	uint32_t c;
	int mblen, w, h;

	/* Calc for each character. */
	w = 0;
	h = 0;
	c = 0; /* warning avoidance on gcc 5.3.1 */
	while (*mbs != '\0') {
		int cw, ch;

		/* Get a character. */
		mblen = hal_utf8_to_utf32(mbs, &c);
		if (mblen == -1) {
			*width = 0;
			*height = 1;
			return;
		}

		/* Get a character width. */
		hal_get_glyph_width_and_height(slot, size, c, &cw, &ch);
		w += cw;
		if (ch > h)
			h = ch;

		/* Move to a next character. */
		mbs += mblen;
	}

	*width = w;
	*height = h;
}

/*
 * Drawing
 */

#if !defined(HAL_USE_OWN_FONT)

/*
 * Draw a glyph.
 */
bool
hal_draw_glyph(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	if (outline_size == 0) {
		if (!draw_glyph_without_outline(img, font_index, font_size,
						base_font_size, x, y, color,
						codepoint, ret_w, ret_h, is_dim))
			return false;
	} else {
		if (!draw_glyph_with_outline(img, font_index, font_size,
					     base_font_size, outline_size,
					     x, y, color, outline_color,
					     codepoint, ret_w, ret_h, is_dim))
			return false;
	}

	return true;
}

/* Draw a glyph with outline. */
static bool
draw_glyph_with_outline(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	FT_Stroker stroker;
	FT_UInt glyphIndex;
	FT_Glyph glyph;
	FT_BitmapGlyph bitmapGlyph;
	int descent;

	/* Draw inner outline. */
	FT_Stroker_New(library, &stroker);
	FT_Stroker_Set(stroker, outline_size * 64, FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
	glyphIndex = FT_Get_Char_Index(face[font_index], codepoint);
	FT_Set_Pixel_Sizes(face[font_index], 0, (FT_UInt)font_size);
	FT_Load_Glyph(face[font_index], glyphIndex, FT_LOAD_DEFAULT);
	FT_Get_Glyph(face[font_index]->glyph, &glyph);
	FT_Glyph_StrokeBorder(&glyph, stroker, true, true);
	FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, NULL, true);
	bitmapGlyph = (FT_BitmapGlyph)glyph;
	if (img != NULL) {
		if (!is_dim) {
			draw_glyph_func(bitmapGlyph->bitmap.buffer,
					(int)bitmapGlyph->bitmap.width,
					(int)bitmapGlyph->bitmap.rows,
					bitmapGlyph->left,
					font_size - bitmapGlyph->top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					outline_color);
		} else {
			draw_glyph_dim_func(bitmapGlyph->bitmap.buffer,
					    (int)bitmapGlyph->bitmap.width,
					    (int)bitmapGlyph->bitmap.rows,
					    bitmapGlyph->left,
					    font_size - bitmapGlyph->top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    outline_color);
		}
	}
	descent = (int)bitmapGlyph->bitmap.rows - bitmapGlyph->top;
	*ret_h = font_size + descent;
	FT_Done_Glyph(glyph);
	FT_Stroker_Done(stroker);

	/* Draw outer outline. */
	FT_Stroker_New(library, &stroker);
	FT_Stroker_Set(stroker, outline_size * 64, FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
	glyphIndex = FT_Get_Char_Index(face[font_index], codepoint);
	FT_Set_Pixel_Sizes(face[font_index], 0, (FT_UInt)font_size);
	FT_Load_Glyph(face[font_index], glyphIndex, FT_LOAD_DEFAULT);
	FT_Get_Glyph(face[font_index]->glyph, &glyph);
	FT_Glyph_StrokeBorder(&glyph, stroker, false, true);
	FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, NULL, true);
	bitmapGlyph = (FT_BitmapGlyph)glyph;
	if (img != NULL) {
		if (!is_dim) {
			draw_glyph_func(bitmapGlyph->bitmap.buffer,
					(int)bitmapGlyph->bitmap.width,
					(int)bitmapGlyph->bitmap.rows,
					bitmapGlyph->left,
					font_size - bitmapGlyph->top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					outline_color);
		} else {
			draw_glyph_dim_func(bitmapGlyph->bitmap.buffer,
					    (int)bitmapGlyph->bitmap.width,
					    (int)bitmapGlyph->bitmap.rows,
					    bitmapGlyph->left,
					    font_size - bitmapGlyph->top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    outline_color);
		}
	}
	*ret_w = (int)face[font_index]->glyph->advance.x / SCALE;
	descent = (int)bitmapGlyph->bitmap.rows - bitmapGlyph->top + outline_size;
	if (font_size + descent > *ret_h)
		*ret_h = font_size + descent;
	FT_Done_Glyph(glyph);
	FT_Stroker_Done(stroker);

	/* Draw body. */
	glyphIndex = FT_Get_Char_Index(face[font_index], codepoint);
	FT_Set_Pixel_Sizes(face[font_index], 0, (FT_UInt)font_size);
	FT_Load_Glyph(face[font_index], glyphIndex, FT_LOAD_DEFAULT);
	FT_Get_Glyph(face[font_index]->glyph, &glyph);
	FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, NULL, true);
	bitmapGlyph = (FT_BitmapGlyph)glyph;
	if (img != NULL) {
		if (!is_dim) {
			draw_glyph_func(bitmapGlyph->bitmap.buffer,
					(int)bitmapGlyph->bitmap.width,
					(int)bitmapGlyph->bitmap.rows,
					bitmapGlyph->left,
					font_size - bitmapGlyph->top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					color);
		} else {
			draw_glyph_dim_func(bitmapGlyph->bitmap.buffer,
					    (int)bitmapGlyph->bitmap.width,
					    (int)bitmapGlyph->bitmap.rows,
					    bitmapGlyph->left,
					    font_size - bitmapGlyph->top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    color);
		}
	}
	descent = (int)bitmapGlyph->bitmap.rows - bitmapGlyph->top;
	if (font_size + descent > *ret_h)
		*ret_h = font_size + descent;

	FT_Done_Glyph(glyph);

	/* Update a GPU texture. */
	if (img != NULL)
		hal_notify_image_update(img);

	return true;
}

/* Draw glyph without outline. */
static bool
draw_glyph_without_outline(
	struct hal_image *img,
	int font_index,
	int font_size,
	int base_font_size,
	int x,
	int y,
	hal_pixel_t color,
	uint32_t codepoint,
	int *ret_w,
	int *ret_h,
	bool is_dim)
{
	FT_Error err;
	int descent;

	/* Set a font size. */
	err = FT_Set_Pixel_Sizes(face[font_index], 0, (FT_UInt)font_size);
	if (err != 0) {
		hal_log_error("FT_Set_Pixel_Sizes() failed.");
		return false;
	}

	/* Get a character as a grayscaled image. */
	err = FT_Load_Char(face[font_index], codepoint, FT_LOAD_RENDER);
	if (err != 0) {
		hal_log_error("FT_Load_Char() failed.");
		return false;
	}

	/* Draw. */
	if (img != NULL) {
		if (!is_dim) {
			draw_glyph_func(face[font_index]->glyph->bitmap.buffer,
					(int)face[font_index]->glyph->bitmap.width,
					(int)face[font_index]->glyph->bitmap.rows,
					face[font_index]->glyph->bitmap_left,
					font_size - face[font_index]->glyph->bitmap_top,
					img->pixels,
					img->width,
					img->height,
					x,
					y - (font_size - base_font_size),
					color);
		} else {
			draw_glyph_dim_func(face[font_index]->glyph->bitmap.buffer,
					    (int)face[font_index]->glyph->bitmap.width,
					    (int)face[font_index]->glyph->bitmap.rows,
					    face[font_index]->glyph->bitmap_left,
					    font_size - face[font_index]->glyph->bitmap_top,
					    img->pixels,
					    img->width,
					    img->height,
					    x,
					    y - (font_size - base_font_size),
					    color);
		}
	}

	/* Get a descent. */
	descent = (int)(face[font_index]->glyph->metrics.height / SCALE) -
		  (int)(face[font_index]->glyph->metrics.horiBearingY / SCALE);

	/* Get a width and a height. */
	*ret_w = (int)face[font_index]->glyph->advance.x / SCALE;
	*ret_h = font_size + descent;

	/* Update a GPU texture. */
	if (img != NULL)
		hal_notify_image_update(img);

	return true;
}

#endif /* !defined(HAL_USE_OWN_FONT) */

/* Check if a supported alphabet. */
bool
hal_isgraph_extended(
	const char **mbs,
	uint32_t *wc)
{
	int len;

	/* If a character is a ASCII character. */
	if (isgraph((unsigned char)**mbs)) {
		*wc = (unsigned char)**mbs;
		(*mbs)++;
		return true;
	}

	/* Get a utf-32 character. */
	len = hal_utf8_to_utf32(*mbs, wc);
	if (len < 1)
		return false;
	*mbs += len;

	/* If a Latin alphabet with an accent. */
	if (*wc >= 0x00c0 && *wc <= 0x017f)
		return true;

	/* If a Greek alphabet. */
	if (*wc >= 0x0370 && *wc <= 0x3ff)
		return true;

	/* If a Cyrillic alphabet. */
	if (*wc >= 0x410 && *wc <= 0x44f)
		return true;

	/* Other language. */
	return false;
}

/* Draw a glyph to an image. */
static void
draw_glyph_func(
	unsigned char *font,
	int font_width,
	int font_height,
	int margin_left,
	int margin_top,
	hal_pixel_t * RESTRICT image,
	int image_width,
	int image_height,
	int image_x,
	int image_y,
	hal_pixel_t color)
{
	unsigned char *src_ptr, src_pix;
	hal_pixel_t *dst_ptr, src_r, src_g, src_b, src_a;
	uint32_t dst_pix, dst_r, dst_g, dst_b, dst_a;
	uint32_t pix_r, pix_g, pix_b, pix_a;
	uint32_t color_r, color_g, color_b;
	int image_real_x, image_real_y;
	int font_real_x, font_real_y;
	int font_real_width, font_real_height;
	int px, py;

	/* Do clipping. */
	if (image_x + margin_left + font_width < 0)
		return;
	if (image_x + margin_left >= image_width)
		return;
	if (image_y + margin_top + font_height < 0)
		return;
	if (image_y + margin_top > image_height)
		return;

	/* Do clipping. */
	image_real_x = image_x + margin_left;
	image_real_y = image_y + margin_top;
	font_real_x = 0;
	font_real_y = 0;
	font_real_width = font_width;
	font_real_height = font_height;
	if (image_real_x < 0) {
		font_real_x -= image_real_x;
		font_real_width += image_real_x;
		image_real_x = 0;
	}
	if (image_real_x + font_real_width > image_width)
		font_real_width -= (image_real_x + font_real_width) - image_width;
	if (image_real_y < 0) {
		font_real_y -= image_real_y;
		font_real_height += image_real_y;
		image_real_y = 0;
	}
	if (image_real_y + font_real_height > image_height)
		font_real_height -= (image_real_y + font_real_height) - image_height;

	/* Draw. */
	color_r = (color >> 16) & 0xff;
	color_g = (color >> 8) & 0xff;
	color_b = color & 0xff;
	dst_ptr = image + image_real_y * image_width + image_real_x;
	src_ptr = font + font_real_y * font_width + font_real_x;
	for (py = font_real_y; py < font_real_y + font_real_height; py++) {
		for (px = font_real_x; px < font_real_x + font_real_width; px++) {
			src_pix = *src_ptr++;
			dst_pix = *dst_ptr;

			src_a = src_pix;
			src_r = color_r;
			src_g = color_g;
			src_b = color_b;

			dst_a = dst_pix >> 24;
			dst_r = (dst_pix >> 16) & 0xff;
			dst_g = (dst_pix >> 8) & 0xff;
			dst_b = dst_pix & 0xff;

			if (src_a == 0) {
				pix_a = dst_a;
				pix_r = dst_r;
				pix_g = dst_g;
				pix_b = dst_b;
			} else if (dst_a == 0) {
				pix_a = src_a;
				pix_r = src_r;
				pix_g = src_g;
				pix_b = src_b;
			} else {
				pix_a = src_a > dst_a ? src_a : dst_a;
				pix_r = (uint32_t)(
					    (
						(((float)src_r / 255.0f) * ((float)src_a / 255.0f)) +
						(((float)dst_r / 255.0f) * (1.0f - (float)src_a / 255.0f))
					    ) * 255.0f
					);
				pix_g = (uint32_t)(
					    (
						(((float)src_g / 255.0f) * ((float)src_a / 255.0f)) +
						(((float)dst_g / 255.0f) * (1.0f - (float)src_a / 255.0f))
					    ) * 255.0f
					);
				pix_b = (uint32_t)(
					    (
						(((float)src_b / 255.0f) * ((float)src_a / 255.0f)) +
						(((float)dst_b / 255.0f) * (1.0f - (float)src_a / 255.0f))
					    ) * 255.0f
					);
			}

			*dst_ptr++ =
				((pix_a & 0xff) << 24) |
				((pix_r & 0xff) << 16) |
				((pix_g & 0xff) << 8) |
				(pix_b & 0xff);
		}
		dst_ptr += image_width - font_real_width;
		src_ptr += font_width - font_real_width;
	}
}

/* Draw a glyph to an image. */
static void
draw_glyph_dim_func(
	unsigned char *font,
	int font_width,
	int font_height,
	int margin_left,
	int margin_top,
	hal_pixel_t * RESTRICT image,
	int image_width,
	int image_height,
	int image_x,
	int image_y,
	hal_pixel_t color)
{
	unsigned char *src_ptr;
	hal_pixel_t *dst_ptr;
	int image_real_x, image_real_y;
	int font_real_x, font_real_y;
	int font_real_width, font_real_height;
	int px, py;

	/* Do clipping. */
	if (image_x + margin_left + font_width < 0)
		return;
	if (image_x + margin_left >= image_width)
		return;
	if (image_y + margin_top + font_height < 0)
		return;
	if (image_y + margin_top > image_height)
		return;

	/* Do clipping. */
	image_real_x = image_x + margin_left;
	image_real_y = image_y + margin_top;
	font_real_x = 0;
	font_real_y = 0;
	font_real_width = font_width;
	font_real_height = font_height;
	if (image_real_x < 0) {
		font_real_x -= image_real_x;
		font_real_width += image_real_x;
		image_real_x = 0;
	}
	if (image_real_x + font_real_width > image_width)
		font_real_width -= (image_real_x + font_real_width) -
				   image_width;
	if (image_real_y < 0) {
		font_real_y -= image_real_y;
		font_real_height += image_real_y;
		image_real_y = 0;
	}
	if (image_real_y + font_real_height > image_height)
		font_real_height -= (image_real_y + font_real_height) - image_height;

	/* Draw. */
	dst_ptr = image + image_real_y * image_width + image_real_x;
	src_ptr = font + font_real_y * font_width + font_real_x;
	for (py = font_real_y; py < font_real_y + font_real_height; py++) {
		for (px = font_real_x; px < font_real_x + font_real_width; px++) {
			/* Draw if non-zero. */
			if (*src_ptr++ == 0)
				dst_ptr++;
			else
				*dst_ptr++ = color;
		}
		dst_ptr += image_width - font_real_width;
		src_ptr += font_width - font_real_width;
	}
}
