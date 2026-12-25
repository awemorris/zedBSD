/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Image drawing functions
 *  - Included by image.c and SSE source files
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
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include <strato/strato.h>
#include <assert.h>

#include "pixelslot.h"

/*
 * The code has three layers: one pixel (blend_*), one line (*_row) and the
 * drawing functions, which check the arguments and call a line function for
 * each line.  The colour slots are named by position (pixelslot.h).
 *
 * The source and destination of a call must be different images (the pointers
 * are RESTRICT, and only an assert looks).
 *
 * Alpha and threshold arguments are clamped into 0 to 255.  The 3D functions
 * draw nothing for a coordinate that is not a number or lies beyond 100000.
 *
 * Kept as they are:
 *  - Blends truncate, so blending a colour over itself may darken it by one.
 *  - The integer ALPHA keeps the destination alpha where the source alpha is
 *    zero (the float one writes 255 there).
 *  - COPY and RULE copy the source pixel with its alpha.
 *  - 3D spans include both ends, since callers pass corners as
 *    left + width - 1.
 */

extern bool is_avx2_available;
extern bool is_avx_available;
extern bool is_sse42_available;
extern bool is_sse4_available;
extern bool is_sse3_available;
extern bool is_sse2_available;
extern bool is_sse_available;
extern uint8_t alphatable[256][256];

bool check_draw_image(struct hal_image *dst_image, int *dst_left, int *dst_top,
                      struct hal_image *src_image, int *width, int *height,
                      int *src_left, int *src_top, int alpha);
void scanline_conversion(float x1, float y1, float tx1, float ty1,
                         float x2, float y2, float tx2, float ty2,
                         float x3, float y3, float tx3, float ty3,
                         float x4, float y4, float tx4, float ty4,
                         int lines);
void scanline_conversion_2(float x1, float y1, float tx1, float ty1,
                           float x2, float y2, float tx2, float ty2,
                           float x3, float y3, float tx3, float ty3,
                           float x4, float y4, float tx4, float ty4,
                           int lines);

/* How many pixels of a line are gathered in a buffer on the stack. */
#define DRAW_SPAN_PIXELS        256

/* Put an alpha or a threshold into a byte. */
static INLINE int
clamp_byte(
        int value)
{
        if (value < 0)
                return 0;
        if (value > 255)
                return 255;
        return value;
}

/* The 3D functions draw nothing for coordinates they cannot rasterize. */
static INLINE bool
is_usable_quad(
        float x1,
        float y1,
        float x2,
        float y2,
        float x3,
        float y3,
        float x4,
        float y4)
{
        return is_usable_coordinate(x1) && is_usable_coordinate(y1) &&
               is_usable_coordinate(x2) && is_usable_coordinate(y2) &&
               is_usable_coordinate(x3) && is_usable_coordinate(y3) &&
               is_usable_coordinate(x4) && is_usable_coordinate(y4);
}

/*
 * One pixel.  All the colour arithmetic is here, and the product of the source,
 * the product of the destination and their sum are kept apart so that the
 * rounding stays the same with any compiler.
 */

/* Source over destination; cover is the weight of the source. */
static INLINE hal_pixel_t
blend_over(
        hal_pixel_t dst,
        hal_pixel_t src,
        float cover,
        uint32_t alpha)
{
        float rest, src_top, src_middle, src_bottom, dst_top, dst_middle, dst_bottom;

        rest = 1.0f - cover;
        src_top = cover * (float)pixel_slot_top(src);
        src_middle = cover * (float)pixel_slot_middle(src);
        src_bottom = cover * (float)pixel_slot_bottom(src);
        dst_top = rest * (float)pixel_slot_top(dst);
        dst_middle = rest * (float)pixel_slot_middle(dst);
        dst_bottom = rest * (float)pixel_slot_bottom(dst);

        return pixel_from_slots(alpha,
                                (uint32_t)(src_top + dst_top),
                                (uint32_t)(src_middle + dst_middle),
                                (uint32_t)(src_bottom + dst_bottom));
}

#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
/* The same with cover in 0 to 255, through the table. */
static INLINE hal_pixel_t
blend_over_table(
        hal_pixel_t dst,
        hal_pixel_t src,
        uint32_t cover,
        uint32_t alpha)
{
        uint32_t rest, src_top, src_middle, src_bottom, dst_top, dst_middle, dst_bottom;

        rest = 255 - cover;
        src_top = alphatable[cover][pixel_slot_top(src)];
        src_middle = alphatable[cover][pixel_slot_middle(src)];
        src_bottom = alphatable[cover][pixel_slot_bottom(src)];
        dst_top = alphatable[rest][pixel_slot_top(dst)];
        dst_middle = alphatable[rest][pixel_slot_middle(dst)];
        dst_bottom = alphatable[rest][pixel_slot_bottom(dst)];

        return pixel_from_slots(alpha,
                                src_top + dst_top,
                                src_middle + dst_middle,
                                src_bottom + dst_bottom);
}
#endif

/* Half of the source over the destination, with the alpha made opaque. */
static INLINE hal_pixel_t
blend_dim(
        hal_pixel_t dst,
        hal_pixel_t src,
        float cover)
{
        float rest, src_top, src_middle, src_bottom, dst_top, dst_middle, dst_bottom;

        rest = 1.0f - cover;
        src_top = cover * 0.5f * (float)pixel_slot_top(src);
        src_middle = cover * 0.5f * (float)pixel_slot_middle(src);
        src_bottom = cover * 0.5f * (float)pixel_slot_bottom(src);
        dst_top = rest * (float)pixel_slot_top(dst);
        dst_middle = rest * (float)pixel_slot_middle(dst);
        dst_bottom = rest * (float)pixel_slot_bottom(dst);

        return pixel_from_slots(0xff,
                                (uint32_t)(src_top + dst_top),
                                (uint32_t)(src_middle + dst_middle),
                                (uint32_t)(src_bottom + dst_bottom));
}

/* Add the covered part of the source, saturating. */
static INLINE hal_pixel_t
blend_add(
        hal_pixel_t dst,
        hal_pixel_t src,
        float cover)
{
        uint32_t top, middle, bottom;

        top = (uint32_t)(cover * (float)pixel_slot_top(src)) + pixel_slot_top(dst);
        middle = (uint32_t)(cover * (float)pixel_slot_middle(src)) + pixel_slot_middle(dst);
        bottom = (uint32_t)(cover * (float)pixel_slot_bottom(src)) + pixel_slot_bottom(dst);
        if (top > 255)
                top = 255;
        if (middle > 255)
                middle = 255;
        if (bottom > 255)
                bottom = 255;

        return pixel_from_slots(0xff, top, middle, bottom);
}

/* Subtract the covered part of the source, saturating. */
static INLINE hal_pixel_t
blend_sub(
        hal_pixel_t dst,
        hal_pixel_t src,
        float cover)
{
        uint32_t top, middle, bottom;

        /* A result below zero wraps far above 255. */
        top = pixel_slot_top(dst) - (uint32_t)(cover * (float)pixel_slot_top(src));
        middle = pixel_slot_middle(dst) - (uint32_t)(cover * (float)pixel_slot_middle(src));
        bottom = pixel_slot_bottom(dst) - (uint32_t)(cover * (float)pixel_slot_bottom(src));
        if (top > 255)
                top = 0;
        if (middle > 255)
                middle = 0;
        if (bottom > 255)
                bottom = 0;

        return pixel_from_slots(0xff, top, middle, bottom);
}

/* Two sources, weighted weight and 1 - weight, over the destination. */
static INLINE hal_pixel_t
blend_cross(
        hal_pixel_t dst,
        hal_pixel_t a,
        hal_pixel_t b,
        float weight)
{
        float a_cover, b_cover, rest;
        float src_top, src_middle, src_bottom, dst_top, dst_middle, dst_bottom;

        a_cover = weight * ((float)hal_get_pixel_a(a) / 255.0f);
        b_cover = (1.0f - weight) * ((float)hal_get_pixel_a(b) / 255.0f);
        rest = 1.0f - (a_cover + b_cover);

        src_top = a_cover * (float)pixel_slot_top(a) + b_cover * (float)pixel_slot_top(b);
        src_middle = a_cover * (float)pixel_slot_middle(a) + b_cover * (float)pixel_slot_middle(b);
        src_bottom = a_cover * (float)pixel_slot_bottom(a) + b_cover * (float)pixel_slot_bottom(b);
        dst_top = rest * (float)pixel_slot_top(dst);
        dst_middle = rest * (float)pixel_slot_middle(dst);
        dst_bottom = rest * (float)pixel_slot_bottom(dst);

        return pixel_from_slots(0xff,
                                (uint32_t)(src_top + dst_top),
                                (uint32_t)(src_middle + dst_middle),
                                (uint32_t)(src_bottom + dst_bottom));
}

/*
 * One line.  The count and the alpha come by value and the pointers are
 * RESTRICT, so that the compiler can vectorize the loops.
 */

static void
copy_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count)
{
        int x;

        for (x = 0; x < count; x++)
                dst[x] = src[x];
}

static void
over_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
        uint32_t cover;
        int x;

        /* The integer blend does not apply the alpha argument. */
        (void)alpha;

        for (x = 0; x < count; x++) {
                cover = hal_get_pixel_a(src[x]);

                /*
                 * Only a partly covered pixel needs blending.  A clear one
                 * leaves the destination alone, and an opaque one is already
                 * the result, its alpha being 255.
                 */
                if (cover == 0)
                        continue;
                if (cover == 255) {
                        dst[x] = src[x];
                        continue;
                }

                dst[x] = blend_over_table(dst[x], src[x], cover, 0xff);
        }
#else
        float a, cover;
        int x;

        a = (float)alpha / 255.0f;
        for (x = 0; x < count; x++) {
                cover = a * ((float)hal_get_pixel_a(src[x]) / 255.0f);
                dst[x] = blend_over(dst[x], src[x], cover, 0xff);
        }
#endif
}

/* Color emoji, and glyph images outside the integer targets. */
static void
emoji_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
        float a, cover;
        uint32_t out_alpha;
        int x;

        a = (float)alpha / 255.0f;
        for (x = 0; x < count; x++) {
                cover = a * ((float)hal_get_pixel_a(src[x]) / 255.0f);
                out_alpha = cover > 1.0f - cover ? (uint32_t)(cover * 255.0f) : hal_get_pixel_a(dst[x]);
                dst[x] = blend_over(dst[x], src[x], cover, out_alpha);
        }
}

static void
glyph_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
        uint32_t cover, dst_alpha;
        int x;

        /* The integer blend does not apply the alpha argument. */
        (void)alpha;

        for (x = 0; x < count; x++) {
                cover = hal_get_pixel_a(src[x]);
                if (cover == 0)
                        continue;
                if (cover == 255) {
                        dst[x] = src[x];
                        continue;
                }

                /* The result is as opaque as the more opaque of the two. */
                dst_alpha = hal_get_pixel_a(dst[x]);
                dst[x] = blend_over_table(dst[x], src[x], cover, cover > dst_alpha ? cover : dst_alpha);
        }
#else
        emoji_row(dst, src, count, alpha);
#endif
}

static void
dim_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
        float a;
        int x;

        a = (float)alpha / 255.0f;
        for (x = 0; x < count; x++)
                dst[x] = blend_dim(dst[x], src[x], a * ((float)hal_get_pixel_a(src[x]) / 255.0f));
}

static void
add_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
        float a;
        int x;

        a = (float)alpha / 255.0f;
        for (x = 0; x < count; x++)
                dst[x] = blend_add(dst[x], src[x], a * ((float)hal_get_pixel_a(src[x]) / 255.0f));
}

static void
sub_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        int count,
        int alpha)
{
        float a;
        int x;

        a = (float)alpha / 255.0f;
        for (x = 0; x < count; x++)
                dst[x] = blend_sub(dst[x], src[x], a * ((float)hal_get_pixel_a(src[x]) / 255.0f));
}

/* Copy the source where the rule image is at or below the threshold. */
static void
rule_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        const hal_pixel_t * RESTRICT rule,
        int count,
        int threshold)
{
        int x;

        for (x = 0; x < count; x++)
                if (hal_get_pixel_b(rule[x]) <= (unsigned char)threshold)
                        dst[x] = src[x];
}

/* Fade the source in, earlier where the rule image is darker. */
static void
melt_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT src,
        const hal_pixel_t * RESTRICT rule,
        int count,
        int threshold)
{
        float cover, rule_a;
        int x;

        for (x = 0; x < count; x++) {
                rule_a = (float)hal_get_pixel_b(rule[x]) / 255.0f;
                cover = 2.0f * ((float)threshold / 255.0f) - rule_a;
                cover = cover < 0 ? 0 : cover;
                cover = cover > 1.0f ? 1.0f : cover;
                dst[x] = blend_over(dst[x], src[x], cover, 0xff);
        }
}

static void
cross_row(
        hal_pixel_t * RESTRICT dst,
        const hal_pixel_t * RESTRICT a,
        const hal_pixel_t * RESTRICT b,
        int count,
        int alpha)
{
        float weight;
        int x;

        weight = (float)alpha / 255.0f;
        for (x = 0; x < count; x++)
                dst[x] = blend_cross(dst[x], a[x], b[x], weight);
}

/*
 * Rectangles.
 */

/* The part of a 2D drawing left after clipping. */
struct draw_rect {
        hal_pixel_t *dst;       /* First pixel of the first line. */
        const hal_pixel_t *src;
        int dst_stride;
        int src_stride;
        int width;
        int height;
};

/* Clip a rectangle.  Returns false when nothing is to be drawn. */
static bool
open_rect(
        struct draw_rect *rect,
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return false;

        rect->dst_stride = dst_image->width;
        rect->src_stride = src_image->width;
        rect->dst = dst_image->pixels + rect->dst_stride * dst_top + dst_left;
        rect->src = src_image->pixels + rect->src_stride * src_top + src_left;
        rect->width = width;
        rect->height = height;

        return true;
}

/* The area that the rule drawings cover: the smallest of the three images. */
static void
rule_extent(
        const struct hal_image *dst_image,
        const struct hal_image *src_image,
        const struct hal_image *rule_image,
        int *width,
        int *height)
{
        int w, h;

        assert(dst_image != NULL);
        assert(src_image != NULL);
        assert(rule_image != NULL);

        w = dst_image->width;
        if (src_image->width < w)
                w = src_image->width;
        if (rule_image->width < w)
                w = rule_image->width;

        h = dst_image->height;
        if (src_image->height < h)
                h = src_image->height;
        if (rule_image->height < h)
                h = rule_image->height;

        *width = w;
        *height = h;
}

/* Fill out with the pixels of line y from x on, and 0 outside the image. */
static void
fetch_line(
        hal_pixel_t * RESTRICT out,
        const struct hal_image *image,
        int x,
        int y,
        int count)
{
        const hal_pixel_t *line;
        int i, first, last;

        for (i = 0; i < count; i++)
                out[i] = 0;
        if (y < 0 || y >= image->height)
                return;

        first = x < 0 ? -x : 0;
        last = image->width - x;
        if (last > count)
                last = count;
        line = image->pixels + image->width * y;
        for (i = first; i < last; i++)
                out[i] = line[x + i];
}

/*
 * The drawing functions.
 */

/* Copy a rectangle, alpha included. */
void
DRAW_IMAGE_COPY(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top)
{
        struct draw_rect rect;
        int y;

        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, 255))
                return;

        for (y = 0; y < rect.height; y++) {
                copy_row(rect.dst, rect.src, rect.width);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Blend a rectangle over the destination; the result is opaque. */
void
DRAW_IMAGE_ALPHA(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                over_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Blend a glyph image, keeping the more opaque alpha. */
void
DRAW_IMAGE_GLYPH(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                glyph_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Blend a color emoji image. */
void
DRAW_IMAGE_EMOJI(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                emoji_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Add a rectangle to the destination. */
void
DRAW_IMAGE_ADD(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                add_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Subtract a rectangle from the destination. */
void
DRAW_IMAGE_SUB(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                sub_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Blend a darkened rectangle over the destination. */
void
DRAW_IMAGE_DIM(
        struct hal_image *dst_image,
        int dst_left,
        int dst_top,
        struct hal_image *src_image,
        int width,
        int height,
        int src_left,
        int src_top,
        int alpha)
{
        struct draw_rect rect;
        int y;

        alpha = clamp_byte(alpha);
        if (!open_rect(&rect, dst_image, dst_left, dst_top, src_image, width, height, src_left, src_top, alpha))
                return;

        for (y = 0; y < rect.height; y++) {
                dim_row(rect.dst, rect.src, rect.width, alpha);
                rect.dst += rect.dst_stride;
                rect.src += rect.src_stride;
        }

        hal_notify_image_update(dst_image);
}

/* Show the source where the rule image is at or below the threshold. */
void
DRAW_IMAGE_RULE(
        struct hal_image *dst_image,
        struct hal_image *src_image,
        struct hal_image *rule_image,
        int threshold)
{
        hal_pixel_t *dst_ptr, *src_ptr, *rule_ptr;
        int y, w, h;

        rule_extent(dst_image, src_image, rule_image, &w, &h);
        threshold = clamp_byte(threshold);

        dst_ptr = dst_image->pixels;
        src_ptr = src_image->pixels;
        rule_ptr = rule_image->pixels;
        for (y = 0; y < h; y++) {
                rule_row(dst_ptr, src_ptr, rule_ptr, w, threshold);
                dst_ptr += dst_image->width;
                src_ptr += src_image->width;
                rule_ptr += rule_image->width;
        }

        hal_notify_image_update(dst_image);
}

/* Fade to the source in the order of the rule image. */
void
DRAW_IMAGE_MELT(
        struct hal_image *dst_image,
        struct hal_image *src_image,
        struct hal_image *rule_image,
        int threshold)
{
        hal_pixel_t *dst_ptr, *src_ptr, *rule_ptr;
        int y, w, h;

        rule_extent(dst_image, src_image, rule_image, &w, &h);
        threshold = clamp_byte(threshold);

        dst_ptr = dst_image->pixels;
        src_ptr = src_image->pixels;
        rule_ptr = rule_image->pixels;
        for (y = 0; y < h; y++) {
                melt_row(dst_ptr, src_ptr, rule_ptr, w, threshold);
                dst_ptr += dst_image->width;
                src_ptr += src_image->width;
                rule_ptr += rule_image->width;
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_3D_ALPHA(
        struct hal_image *dst_image,
        float x1,
        float y1,
        float x2,
        float y2,
        float x3,
        float y3,
        float x4,
        float y4,
        struct hal_image *src_image,
        int src_left,
        int src_top,
        int src_width,
        int src_height,
        int alpha)
{
        int x, y;
        int sw, sh, dw, dst_y_max;
        float left, top, right, bottom;
        uint32_t *dst_pixel, *src_pixel;
        uint32_t src_pix, dst_pix;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;

        dw = dst_image->width;
        sw = src_image->width;
        sh = src_image->height;
        dst_pixel = dst_image->pixels;
        src_pixel = src_image->pixels;
        dst_y_max = (dst_image->height > SC_LINES) ? SC_LINES : dst_image->height;

        if (!is_usable_quad(x1, y1, x2, y2, x3, y3, x4, y4))
                return;
        alpha = clamp_byte(alpha);
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /* Sample only the part of the source rectangle inside the image. */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)((src_left + src_width < sw ? src_left + src_width : sw) - 1);
        bottom = (float)((src_top + src_height < sh ? src_top + src_height : sh) - 1);
        if (right < left || bottom < top)
                return;

        scanline_conversion(x1, y1, (float)src_left, (float)src_top,
                            x2, y2, (float)(src_left + src_width), (float)src_top,
                            x3, y3, (float)src_left, (float)(src_top + src_height),
                            x4, y4, (float)(src_left + src_width), (float)(src_top + src_height),
                            dst_y_max);

        for (y = 0; y < dst_y_max; y++) {
                int min_x, max_x;
                float div, tx, ty, tx_inc, ty_inc, cx, cy;

                min_x = scbuf1[y].sc_min_x;
                max_x = scbuf1[y].sc_max_x;
                if (min_x == INT_MAX)
                        continue;
                if (max_x == INT_MIN)
                        continue;

                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)max_x - (float)min_x;
                if (div != 0) {
                        tx_inc = (scbuf1[y].sc_max_tx - scbuf1[y].sc_min_tx) / div;
                        ty_inc = (scbuf1[y].sc_max_ty - scbuf1[y].sc_min_ty) / div;
                } else {
                        tx_inc = 0;
                        ty_inc = 0;
                }

                for (x = min_x; x <= max_x; x++) {
                        /* Clip by destination, keeping the texture in step. */
                        if (x < 0) {
                                tx += tx_inc;
                                ty += ty_inc;
                                continue;
                        }
                        if (x >= dw)
                                break;

                        /* Clamp a copy, so that the stepping is not disturbed. */
                        cx = tx;
                        cy = ty;
                        if (cx < left)
                                cx = left;
                        if (cx > right)
                                cx = right;
                        if (cy < top)
                                cy = top;
                        if (cy > bottom)
                                cy = bottom;

                        /* Sample the texture. */
                        src_pix = src_pixel[(int)cy * sw + (int)cx];

                        /* Get the destination pixel value for blending. */
                        dst_pix = dst_pixel[y * dw + x];

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);
                        dst_a = 1.0f - src_a;

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = src_a * (float)((src_pix >> 16) & 0xff);
                        src_g = src_a * (float)((src_pix >> 8) & 0xff);
                        src_b = src_a * (float)(src_pix & 0xff);

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        /* Store to the destination. */
                        dst_pixel[y * dw + x] = 0xff000000 |
                                                ((uint32_t)(src_r + dst_r) << 16) |
                                                ((uint32_t)(src_g + dst_g) << 8) |
                                                (uint32_t)(src_b + dst_b);

                        tx += tx_inc;
                        ty += ty_inc;
                }
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_3D_ADD(
        struct hal_image *dst_image,
        float x1,
        float y1,
        float x2,
        float y2,
        float x3,
        float y3,
        float x4,
        float y4,
        struct hal_image *src_image,
        int src_left,
        int src_top,
        int src_width,
        int src_height,
        int alpha)
{
        int x, y;
        int sw, sh, dw, dst_y_max;
        float left, top, right, bottom;
        uint32_t *dst_pixel, *src_pixel;
        uint32_t src_pix, dst_pix;
        uint32_t add_r, add_g, add_b;
        uint32_t src_r, src_g, src_b,  dst_r, dst_g, dst_b;
        float a, src_a;

        dw = dst_image->width;
        sw = src_image->width;
        sh = src_image->height;
        dst_pixel = dst_image->pixels;
        src_pixel = src_image->pixels;
        dst_y_max = (dst_image->height > SC_LINES) ? SC_LINES : dst_image->height;

        if (!is_usable_quad(x1, y1, x2, y2, x3, y3, x4, y4))
                return;
        alpha = clamp_byte(alpha);
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /* Sample only the part of the source rectangle inside the image. */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)((src_left + src_width < sw ? src_left + src_width : sw) - 1);
        bottom = (float)((src_top + src_height < sh ? src_top + src_height : sh) - 1);
        if (right < left || bottom < top)
                return;

        scanline_conversion(x1, y1, (float)src_left, (float)src_top,
                            x2, y2, (float)(src_left + src_width), (float)src_top,
                            x3, y3, (float)src_left, (float)(src_top + src_height),
                            x4, y4, (float)(src_left + src_width), (float)(src_top + src_height),
                            dst_y_max);

        for (y = 0; y < dst_y_max; y++) {
                int min_x, max_x;
                float div, tx, ty, tx_inc, ty_inc, cx, cy;

                min_x = scbuf1[y].sc_min_x;
                max_x = scbuf1[y].sc_max_x;
                if (min_x == INT_MAX)
                        continue;
                if (max_x == INT_MIN)
                        continue;
                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)max_x - (float)min_x;
                if (div != 0) {
                        tx_inc = (scbuf1[y].sc_max_tx - scbuf1[y].sc_min_tx) / div;
                        ty_inc = (scbuf1[y].sc_max_ty - scbuf1[y].sc_min_ty) / div;
                } else {
                        tx_inc = 0;
                        ty_inc = 0;
                }

                if (max_x >= dw)
                        max_x = dw - 1;

                for (x = min_x; x <= max_x; x++) {
                        /* Clip by destination, keeping the texture in step. */
                        if (x < 0) {
                                tx += tx_inc;
                                ty += ty_inc;
                                continue;
                        }
                        if (x >= dw)
                                break;

                        /* Clamp a copy, so that the stepping is not disturbed. */
                        cx = tx;
                        cy = ty;
                        if (cx < left)
                                cx = left;
                        if (cx > right)
                                cx = right;
                        if (cy < top)
                                cy = top;
                        if (cy > bottom)
                                cy = bottom;

                        /* Sample the texture. */
                        src_pix = src_pixel[(int)cy * sw + (int)cx];

                        /* Get the destination pixel value for blending. */
                        dst_pix = dst_pixel[y * dw + x];

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = (uint32_t)(src_a * (float)((src_pix >> 16) & 0xff));
                        src_g = (uint32_t)(src_a * (float)((src_pix >> 8) & 0xff));
                        src_b = (uint32_t)(src_a * (float)(src_pix & 0xff));

                        /* Use the destination pixel value. */
                        dst_r = (dst_pix >> 16) & 0xff;
                        dst_g = (dst_pix >> 8) & 0xff;
                        dst_b = dst_pix & 0xff;

                        /* Add with saturation. */
                        add_r = src_r + dst_r;
                        if (add_r > 255)
                                add_r = 255;
                        add_g = src_g + dst_g;
                        if (add_g > 255)
                                add_g = 255;
                        add_b = src_b + dst_b;
                        if (add_b > 255)
                                add_b = 255;

                        /* Store to the destination. */
                        dst_pixel[y * dw + x] = 0xff000000 |
                                                (add_r << 16) |
                                                (add_g << 8) |
                                                add_b;

                        tx += tx_inc;
                        ty += ty_inc;
                }
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_3D_SUB(
        struct hal_image *dst_image,
        float x1,
        float y1,
        float x2,
        float y2,
        float x3,
        float y3,
        float x4,
        float y4,
        struct hal_image *src_image,
        int src_left,
        int src_top,
        int src_width,
        int src_height,
        int alpha)
{
        int x, y;
        int sw, sh, dw, dst_y_max;
        float left, top, right, bottom;
        uint32_t *dst_pixel, *src_pixel;
        uint32_t src_pix, dst_pix;
        uint32_t add_r, add_g, add_b;
        uint32_t src_r, src_g, src_b,  dst_r, dst_g, dst_b;
        float a, src_a;

        dw = dst_image->width;
        sw = src_image->width;
        sh = src_image->height;
        dst_pixel = dst_image->pixels;
        src_pixel = src_image->pixels;
        dst_y_max = (dst_image->height > SC_LINES) ? SC_LINES : dst_image->height;

        if (!is_usable_quad(x1, y1, x2, y2, x3, y3, x4, y4))
                return;
        alpha = clamp_byte(alpha);
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /* Sample only the part of the source rectangle inside the image. */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)((src_left + src_width < sw ? src_left + src_width : sw) - 1);
        bottom = (float)((src_top + src_height < sh ? src_top + src_height : sh) - 1);
        if (right < left || bottom < top)
                return;

        scanline_conversion(x1, y1, (float)src_left, (float)src_top,
                            x2, y2, (float)(src_left + src_width), (float)src_top,
                            x3, y3, (float)src_left, (float)(src_top + src_height),
                            x4, y4, (float)(src_left + src_width), (float)(src_top + src_height),
                            dst_y_max);

        for (y = 0; y < dst_y_max; y++) {
                int min_x, max_x;
                float div, tx, ty, tx_inc, ty_inc, cx, cy;

                min_x = scbuf1[y].sc_min_x;
                max_x = scbuf1[y].sc_max_x;
                if (min_x == INT_MAX)
                        continue;
                if (max_x == INT_MIN)
                        continue;
                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)max_x - (float)min_x;
                if (div != 0) {
                        tx_inc = (scbuf1[y].sc_max_tx - scbuf1[y].sc_min_tx) / div;
                        ty_inc = (scbuf1[y].sc_max_ty - scbuf1[y].sc_min_ty) / div;
                } else {
                        tx_inc = 0;
                        ty_inc = 0;
                }

                if (max_x >= dw)
                        max_x = dw - 1;

                for (x = min_x; x <= max_x; x++) {
                        /* Clip by destination, keeping the texture in step. */
                        if (x < 0) {
                                tx += tx_inc;
                                ty += ty_inc;
                                continue;
                        }
                        if (x >= dw)
                                break;

                        /* Clamp a copy, so that the stepping is not disturbed. */
                        cx = tx;
                        cy = ty;
                        if (cx < left)
                                cx = left;
                        if (cx > right)
                                cx = right;
                        if (cy < top)
                                cy = top;
                        if (cy > bottom)
                                cy = bottom;

                        /* Sample the texture. */
                        src_pix = src_pixel[(int)cy * sw + (int)cx];

                        /* Get the destination pixel value for blending. */
                        dst_pix = dst_pixel[y * dw + x];

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = (uint32_t)(src_a * (float)((src_pix >> 16) & 0xff));
                        src_g = (uint32_t)(src_a * (float)((src_pix >> 8) & 0xff));
                        src_b = (uint32_t)(src_a * (float)(src_pix & 0xff));

                        /* Use the destination pixel value. */
                        dst_r = (dst_pix >> 16) & 0xff;
                        dst_g = (dst_pix >> 8) & 0xff;
                        dst_b = dst_pix & 0xff;

                        /* Subtract with saturation. */
                        add_r = dst_r - src_r;
                        if (add_r > 255)
                                add_r = 0;
                        add_g = dst_g - src_g;
                        if (add_g > 255)
                                add_g = 0;
                        add_b = dst_b - src_b;
                        if (add_b > 255)
                                add_b = 0;

                        /* Store to the destination. */
                        dst_pixel[y * dw + x] = 0xff000000 |
                                                (add_r << 16) |
                                                (add_g << 8) |
                                                add_b;

                        tx += tx_inc;
                        ty += ty_inc;
                }
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_3D_DIM(
        struct hal_image *dst_image,
        float x1,
        float y1,
        float x2,
        float y2,
        float x3,
        float y3,
        float x4,
        float y4,
        struct hal_image *src_image,
        int src_left,
        int src_top,
        int src_width,
        int src_height,
        int alpha)
{
        int x, y;
        int sw, sh, dw, dst_y_max;
        float left, top, right, bottom;
        uint32_t *dst_pixel, *src_pixel;
        uint32_t src_pix, dst_pix;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;

        dw = dst_image->width;
        sw = src_image->width;
        sh = src_image->height;
        dst_pixel = dst_image->pixels;
        src_pixel = src_image->pixels;
        dst_y_max = (dst_image->height > SC_LINES) ? SC_LINES : dst_image->height;

        if (!is_usable_quad(x1, y1, x2, y2, x3, y3, x4, y4))
                return;
        alpha = clamp_byte(alpha);
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /* Sample only the part of the source rectangle inside the image. */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)((src_left + src_width < sw ? src_left + src_width : sw) - 1);
        bottom = (float)((src_top + src_height < sh ? src_top + src_height : sh) - 1);
        if (right < left || bottom < top)
                return;

        scanline_conversion(x1, y1, (float)src_left, (float)src_top,
                            x2, y2, (float)(src_left + src_width), (float)src_top,
                            x3, y3, (float)src_left, (float)(src_top + src_height),
                            x4, y4, (float)(src_left + src_width), (float)(src_top + src_height),
                            dst_y_max);

        for (y = 0; y < dst_y_max; y++) {
                int min_x, max_x;
                float div, tx, ty, tx_inc, ty_inc, cx, cy;

                min_x = scbuf1[y].sc_min_x;
                max_x = scbuf1[y].sc_max_x;
                if (min_x == INT_MAX)
                        continue;
                if (max_x == INT_MIN)
                        continue;
                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)max_x - (float)min_x;
                if (div != 0) {
                        tx_inc = (scbuf1[y].sc_max_tx - scbuf1[y].sc_min_tx) / div;
                        ty_inc = (scbuf1[y].sc_max_ty - scbuf1[y].sc_min_ty) / div;
                } else {
                        tx_inc = 0;
                        ty_inc = 0;
                }

                if (max_x >= dw)
                        max_x = dw - 1;

                for (x = min_x; x <= max_x; x++) {
                        /* Clip by destination, keeping the texture in step. */
                        if (x < 0) {
                                tx += tx_inc;
                                ty += ty_inc;
                                continue;
                        }
                        if (x >= dw)
                                break;

                        /* Clamp a copy, so that the stepping is not disturbed. */
                        cx = tx;
                        cy = ty;
                        if (cx < left)
                                cx = left;
                        if (cx > right)
                                cx = right;
                        if (cy < top)
                                cy = top;
                        if (cy > bottom)
                                cy = bottom;

                        /* Sample the texture. */
                        src_pix = src_pixel[(int)cy * sw + (int)cx];

                        /* Get the destination pixel value for blending. */
                        dst_pix = dst_pixel[y * dw + x];

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);
                        dst_a = 1.0f - src_a;

                        /* Multiply 0.5 x alpha value and the source pixel value. */
                        src_r = src_a * 0.5f * (float)((src_pix >> 16) & 0xff);
                        src_g = src_a * 0.5f * (float)((src_pix >> 8) & 0xff);
                        src_b = src_a * 0.5f * (float)(src_pix & 0xff);

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        /* Store to the destination. */
                        dst_pixel[y * dw + x] = 0xff000000 |
                                                ((uint32_t)(src_r + dst_r) << 16) |
                                                ((uint32_t)(src_g + dst_g) << 8) |
                                                (uint32_t)(src_b + dst_b);

                        tx += tx_inc;
                        ty += ty_inc;
                }
        }

        hal_notify_image_update(dst_image);
}

/* Blend two sources, weighted alpha and 255 - alpha, over the whole destination. */
void
DRAW_IMAGE_CROSS(
        struct hal_image *dst_image,
        struct hal_image *src1_image,
        struct hal_image *src2_image,
        int src1_left,
        int src1_top,
        int src2_left,
        int src2_top,
        int alpha)
{
        hal_pixel_t line1[DRAW_SPAN_PIXELS];
        hal_pixel_t line2[DRAW_SPAN_PIXELS];
        int x, y, count;

        alpha = clamp_byte(alpha);

        for (y = 0; y < dst_image->height; y++) {
                for (x = 0; x < dst_image->width; x += DRAW_SPAN_PIXELS) {
                        count = dst_image->width - x;
                        if (count > DRAW_SPAN_PIXELS)
                                count = DRAW_SPAN_PIXELS;
                        fetch_line(line1, src1_image, x - src1_left, y - src1_top, count);
                        fetch_line(line2, src2_image, x - src2_left, y - src2_top, count);
                        cross_row(dst_image->pixels + dst_image->width * y + x, line1, line2, count, alpha);
                }
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_3D_CROSS(
        struct hal_image *dst_image,
        struct hal_image *src1_image,
        struct hal_image *src2_image,
        float src1_x1,
        float src1_y1,
        float src1_x2,
        float src1_y2,
        float src1_x3,
        float src1_y3,
        float src1_x4,
        float src1_y4,
        float src2_x1,
        float src2_y1,
        float src2_x2,
        float src2_y2,
        float src2_x3,
        float src2_y3,
        float src2_x4,
        float src2_y4,
        int alpha)
{
        int x, y;
        int dw, sw1, sh1, sw2, sh2, dst_y_max;
        uint32_t *dst_pixel, *src1_pixel, *src2_pixel;
        float alpha_f;

        if (!is_usable_quad(src1_x1, src1_y1, src1_x2, src1_y2, src1_x3, src1_y3, src1_x4, src1_y4) ||
            !is_usable_quad(src2_x1, src2_y1, src2_x2, src2_y2, src2_x3, src2_y3, src2_x4, src2_y4))
                return;
        dst_y_max = (dst_image->height > SC_LINES) ? SC_LINES : dst_image->height;

        scanline_conversion(src1_x1,
                            src1_y1,
                            0.0f,
                            0.0f,
                            src1_x2,
                            src1_y2,
                            (float)src1_image->width,
                            0.0f,
                            src1_x3,
                            src1_y3,
                            0.0f,
                            (float)src1_image->height,
                            src1_x4,
                            src1_y4,
                            (float)src1_image->width,
                            (float)src1_image->height,
                            dst_y_max);

        scanline_conversion_2(src2_x1,
                              src2_y1,
                              0.0f,
                              0.0f,
                              src2_x2,
                              src2_y2,
                              (float)src2_image->width,
                              0.0f,
                              src2_x3,
                              src2_y3,
                              0.0f,
                              (float)src2_image->height,
                              src2_x4,
                              src2_y4,
                              (float)src2_image->width,
                              (float)src2_image->height,
                              dst_y_max);

        dw = dst_image->width;
        sw1 = src1_image->width;  sh1 = src1_image->height;
        sw2 = src2_image->width;  sh2 = src2_image->height;
        dst_pixel = dst_image->pixels;
        src1_pixel = src1_image->pixels;
        src2_pixel = src2_image->pixels;
        
        alpha_f = (float)clamp_byte(alpha) / 255.0f;

        for (y = 0; y < dst_y_max; y++) {
                int min_x1 = scbuf1[y].sc_min_x,  max_x1 = scbuf1[y].sc_max_x;
                int min_x2 = scbuf2[y].sc_min_x, max_x2 = scbuf2[y].sc_max_x;
                int start_x, end_x;
                float tx1 = scbuf1[y].sc_min_tx,  ty1 = scbuf1[y].sc_min_ty;
                float tx2 = scbuf2[y].sc_min_tx, ty2 = scbuf2[y].sc_min_ty;
                float tx1_inc = 0, ty1_inc = 0, tx2_inc = 0, ty2_inc = 0;

                if (min_x1 != INT_MAX && max_x1 != INT_MIN) {
                        float div1 = (float)max_x1 - (float)min_x1;
                        if (div1 != 0) {
                                tx1_inc = (scbuf1[y].sc_max_tx - scbuf1[y].sc_min_tx) / div1;
                                ty1_inc = (scbuf1[y].sc_max_ty - scbuf1[y].sc_min_ty) / div1;
                        }
                }

                if (min_x2 != INT_MAX && max_x2 != INT_MIN) {
                        float div2 = (float)max_x2 - (float)min_x2;
                        if (div2 != 0) {
                                tx2_inc = (scbuf2[y].sc_max_tx - scbuf2[y].sc_min_tx) / div2;
                                ty2_inc = (scbuf2[y].sc_max_ty - scbuf2[y].sc_min_ty) / div2;
                        }
                }

                start_x = INT_MAX;
                end_x = INT_MIN;
                if (min_x1 != INT_MAX)
                        start_x = (min_x1 < start_x) ? min_x1 : start_x;
                if (min_x2 != INT_MAX)
                        start_x = (min_x2 < start_x) ? min_x2 : start_x;
                if (max_x1 != INT_MIN)
                        end_x = (max_x1 > end_x) ? max_x1 : end_x;
                if (max_x2 != INT_MIN)
                        end_x = (max_x2 > end_x) ? max_x2 : end_x;
                if (start_x == INT_MAX || end_x == INT_MIN)
                        continue;

                for (x = start_x; x <= end_x; x++) {
                        uint32_t src1_pix = 0, src2_pix = 0;
                        uint32_t dst_pix;
                        float src1_a, src2_a, src_r, src_g, src_b;
                        float dst_a, dst_r, dst_g, dst_b;

                        if (min_x1 != INT_MAX && x >= min_x1 && x <= max_x1) {
                                if (x >= 0 && x < dw) {
                                        float stx = tx1, sty = ty1;
                                        if (stx < 0)
                                                stx = 0;
                                        if (stx >= sw1)
                                                stx = (float)sw1 - 1;
                                        if (sty < 0)
                                                sty = 0;
                                        if (sty >= sh1)
                                                sty = (float)sh1 - 1;
                                        src1_pix = src1_pixel[(int)sty * sw1 + (int)stx];
                                }
                                tx1 += tx1_inc;
                                ty1 += ty1_inc;
                        }

                        if (min_x2 != INT_MAX && x >= min_x2 && x <= max_x2) {
                                if (x >= 0 && x < dw) {
                                        float stx = tx2, sty = ty2;
                                        if (stx < 0)
                                                stx = 0;
                                        if (stx >= sw2)
                                                stx = (float)sw2 - 1;
                                        if (sty < 0)
                                                sty = 0;
                                        if (sty >= sh2)
                                                sty = (float)sh2 - 1;
                                        src2_pix = src2_pixel[(int)sty * sw2 + (int)stx];
                                }
                                tx2 += tx2_inc;
                                ty2 += ty2_inc;
                        }

                        if (x < 0 || x >= dw)
                                continue; /* Out of range. */

			/* It's faster to skip a pixel with zero-alpha when we can't vectorize ;-) */
                        if (hal_get_pixel_a(src1_pix) == 0 && hal_get_pixel_a(src2_pix) == 0)
				continue;

			dst_pix = dst_pixel[y * dw + x];

                        src1_a = alpha_f * ((float)hal_get_pixel_a(src1_pix) / 255.0f);
                        src2_a = (1.0f - alpha_f) * ((float)hal_get_pixel_a(src2_pix) / 255.0f);
                        dst_a = 1.0f - (src1_a + src2_a);

                        src_r = src1_a * (float)((src1_pix >> 16) & 0xff) +
				src2_a * (float)((src2_pix >> 16) & 0xff);
                        src_g = src1_a * (float)((src1_pix >> 8) & 0xff) +
				src2_a * (float)((src2_pix >> 8) & 0xff);
                        src_b = src1_a * (float)(src1_pix & 0xff) +
				src2_a * (float)(src2_pix & 0xff);

                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        dst_pixel[y * dw + x] = 0xff000000 |
                                                ((uint32_t)(src_r + dst_r) << 16) |
                                                ((uint32_t)(src_g + dst_g) << 8) |
                                                (uint32_t)(src_b + dst_b);
                }
        }

	hal_notify_image_update(dst_image);
}
