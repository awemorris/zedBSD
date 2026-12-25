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

/*
 * The blending loops below take the three colour slots of a pixel value
 * straight from bits 16-23, 8-15 and 0-7, and put them back the same way.
 * Which slot holds red depends on the pixel order of the backend, but every
 * slot is blended alike, so the loops never have to ask and stay free of
 * branches on it.
 *
 * The includer includes <limits.h> and provides check_draw_image(), SC_LINES
 * and:
 *  - alphatable, where alphatable[a][b] is a * b / 255 truncated.  The integer
 *    branch draws from it, so it has to be filled before the first drawing.
 *  - scbuf1 and scbuf2, arrays of SC_LINES elements with the members sc_min_x
 *    and sc_max_x (int), sc_min_tx, sc_max_tx, sc_min_ty and sc_max_ty
 *    (float).  They are static in image.c, so another file that includes this
 *    one has to provide its own.
 *  - scanline_conversion() and scanline_conversion_2(), which fill scbuf1 and
 *    scbuf2.  Their last argument, lines (at most SC_LINES), says how many
 *    lines from the top to fill: each call first resets the lines 0 to
 *    lines - 1 to sc_min_x = INT_MAX and sc_max_x = INT_MIN, then enters the
 *    edges into them.  The lines from "lines" on are neither read nor to be
 *    written.  A definition that ignores the argument and resets every line
 *    works as well.
 *
 * The inner loops were tuned by comparing the compiler's vectorizer output.
 * Before changing how temporaries and expressions are split, compare that
 * output before and after.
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
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        int x, y, sw, dw;

        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, 255))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++)
                        *(dst_ptr + x) = *(src_ptr + x);
                src_ptr += sw;
                dst_ptr += dw;
        }

        hal_notify_image_update(dst_image);
}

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
#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        const uint8_t *fade;
        uint8_t src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;
        uint32_t src_pix, dst_pix;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;

        /* How much each source alpha covers when faded by the alpha argument. */
        fade = alphatable[alpha];

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source pixel value and its faded alpha. */
                        src_pix = *src_ptr++;
                        src_a = fade[hal_get_pixel_a(src_pix)];

                        /*
                         * Only a partly covered pixel needs blending.  A clear
                         * one leaves the destination alone, and an opaque one is
                         * already the result, its alpha being 255.
                         */
                        switch (src_a) {
                        case 0:
                                dst_ptr++;
                                continue;
                        case 255:
                                *dst_ptr++ = src_pix;
                                continue;
                        default:
                                break;
                        }

                        /* Only a blended pixel reads what is there already. */
                        dst_pix = *dst_ptr;

                        /* The destination keeps what the source leaves uncovered. */
                        dst_a = 255 - src_a;

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = alphatable[src_a][(src_pix >> 16) & 0xff];
                        src_g = alphatable[src_a][(src_pix >> 8) & 0xff];
                        src_b = alphatable[src_a][src_pix & 0xff];

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = alphatable[dst_a][(dst_pix >> 16) & 0xff];
                        dst_g = alphatable[dst_a][(dst_pix >> 8) & 0xff];
                        dst_b = alphatable[dst_a][dst_pix & 0xff];

                        /* Store to the destination. */
                        *dst_ptr++ = 0xff000000 |
                                     ((uint32_t)(src_r + dst_r) << 16) |
                                     ((uint32_t)(src_g + dst_g) << 8) |
                                     (uint32_t)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
#else
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;
        uint32_t src_pix, dst_pix;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source and destination pixel values. */
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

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
                        *dst_ptr++ = 0xff000000 |
                                     ((uint32_t)(src_r + dst_r) << 16) |
                                     ((uint32_t)(src_g + dst_g) << 8) |
                                     (uint32_t)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
#endif
}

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
#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        const uint8_t *fade;
        uint8_t src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a, rest;
        uint32_t src_pix, dst_pix, alpha_i;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;

        /* How much each source alpha covers when faded by the alpha argument. */
        fade = alphatable[alpha];

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source pixel value and its faded alpha. */
                        src_pix = *src_ptr++;
                        src_a = fade[hal_get_pixel_a(src_pix)];

                        /*
                         * Only a partly covered pixel needs blending.  A clear
                         * one leaves the destination alone, and an opaque one is
                         * already the result, its alpha being 255.
                         */
                        switch (src_a) {
                        case 0:
                                dst_ptr++;
                                continue;
                        case 255:
                                *dst_ptr++ = src_pix;
                                continue;
                        default:
                                break;
                        }

                        /* Only a blended pixel reads what is there already. */
                        dst_pix = *dst_ptr;
                        dst_a = hal_get_pixel_a(dst_pix);

                        /* Over a clear pixel there is no colour to blend with. */
                        if (dst_a == 0) {
                                *dst_ptr++ = ((uint32_t)src_a << 24) | (src_pix & 0xffffff);
                                continue;
                        }

                        /* The destination keeps what the source leaves uncovered. */
                        rest = 255 - src_a;

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = alphatable[src_a][(src_pix >> 16) & 0xff];
                        src_g = alphatable[src_a][(src_pix >> 8) & 0xff];
                        src_b = alphatable[src_a][src_pix & 0xff];

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = alphatable[rest][(dst_pix >> 16) & 0xff];
                        dst_g = alphatable[rest][(dst_pix >> 8) & 0xff];
                        dst_b = alphatable[rest][dst_pix & 0xff];

                        /* The result is as opaque as the more opaque of the two. */
                        alpha_i = src_a > dst_a ? src_a : dst_a;

                        /* Store to the destination. */
                        *dst_ptr++ = (alpha_i << 24) |
                                     ((uint32_t)(src_r + dst_r) << 16) |
                                     ((uint32_t)(src_g + dst_g) << 8) |
                                     (uint32_t)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
#else
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;
        uint32_t src_pix, dst_pix;
        int dst_a_i, alpha_i, cover;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        /*
         * Every value is converted through int, which takes far fewer vector
         * instructions than an unsigned conversion and is the same in 0 to 255.
         */
        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source and destination pixel values. */
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* The result is as opaque as the more opaque of the two. */
                        cover = (int)(src_a * 255.0f);
                        dst_a_i = (int)hal_get_pixel_a(dst_pix);
                        alpha_i = cover > dst_a_i ? cover : dst_a_i;

                        /*
                         * Over a clear pixel there is no colour to blend with:
                         * take the source's.  A source that covers nothing
                         * leaves the destination alone.
                         */
                        src_a = cover == 0 ? 0.0f : dst_a_i == 0 ? 1.0f : src_a;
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
                        *dst_ptr++ = ((uint32_t)alpha_i << 24) |
                                     ((uint32_t)(int)(src_r + dst_r) << 16) |
                                     ((uint32_t)(int)(src_g + dst_g) << 8) |
                                     (uint32_t)(int)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
#endif
}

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
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;
        uint32_t src_pix, dst_pix;
        int dst_a_i, alpha_i, cover;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        /*
         * Every value is converted through int, which takes far fewer vector
         * instructions than an unsigned conversion and is the same in 0 to 255.
         */
        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* The result is as opaque as the more opaque of the two. */
                        cover = (int)(src_a * 255.0f);
                        dst_a_i = (int)hal_get_pixel_a(dst_pix);
                        alpha_i = cover > dst_a_i ? cover : dst_a_i;

                        /*
                         * Over a clear pixel there is no colour to blend with:
                         * take the source's.  A source that covers nothing
                         * leaves the destination alone.
                         */
                        src_a = cover == 0 ? 0.0f : dst_a_i == 0 ? 1.0f : src_a;
                        dst_a = 1.0f - src_a;

                        src_r = src_a * (float)((src_pix >> 16) & 0xff);
                        src_g = src_a * (float)((src_pix >> 8) & 0xff);
                        src_b = src_a * (float)(src_pix & 0xff);

                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        *dst_ptr++ = ((uint32_t)alpha_i << 24) |
                                     ((uint32_t)(int)(src_r + dst_r) << 16) |
                                     ((uint32_t)(int)(src_g + dst_g) << 8) |
                                     (uint32_t)(int)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
}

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
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        float a, src_a;
        uint32_t src_pix, src_r, src_g, src_b;
        uint32_t dst_pix, dst_r, dst_g, dst_b;
        uint32_t add_r, add_g, add_b;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source and destination pixel values. */
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = (uint32_t)(src_a * (float)((src_pix >> 16) & 0xff));
                        src_g = (uint32_t)(src_a * (float)((src_pix >> 8) & 0xff));
                        src_b = (uint32_t)(src_a * (float)(src_pix & 0xff));

                        /* Multiply the alpha value and the destination pixel value. */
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
                        *dst_ptr++ = 0xff000000 |
                                     (add_r << 16) |
                                     (add_g << 8) |
                                     add_b;
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
}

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
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        float a, src_a;
        uint32_t src_pix, src_r, src_g, src_b;
        uint32_t dst_pix, dst_r, dst_g, dst_b;
        uint32_t add_r, add_g, add_b;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source and destination pixel values. */
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

                        /* Calc alpha values. */
                        src_a = a * ((float)hal_get_pixel_a(src_pix) / 255.0f);

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = (uint32_t)(src_a * (float)((src_pix >> 16) & 0xff));
                        src_g = (uint32_t)(src_a * (float)((src_pix >> 8) & 0xff));
                        src_b = (uint32_t)(src_a * (float)(src_pix & 0xff));

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = (dst_pix >> 16) & 0xff;
                        dst_g = (dst_pix >> 8) & 0xff;
                        dst_b = dst_pix & 0xff;

                        /* Add with saturation. */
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
                        *dst_ptr++ = 0xff000000 |
                                     (add_r << 16) |
                                     (add_g << 8) |
                                     add_b;
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
}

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
        hal_pixel_t * RESTRICT src_ptr, * RESTRICT dst_ptr;
        float a, src_r, src_g, src_b, src_a, dst_r, dst_g, dst_b, dst_a;
        uint32_t src_pix, dst_pix;
        int src_line_inc, dst_line_inc, x, y, sw, dw;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (!check_draw_image(dst_image, &dst_left, &dst_top, src_image, &width, &height, &src_left, &src_top, alpha))
                return;

        sw = src_image->width;
        dw = dst_image->width;
        src_ptr = src_image->pixels + sw * src_top + src_left;
        dst_ptr = dst_image->pixels + dw * dst_top + dst_left;
        src_line_inc = sw - width;
        dst_line_inc = dw - width;
        a = (float)alpha / 255.0f;

        for(y = 0; y < height; y++) {
                for(x = 0; x < width; x++) {
                        /* Get the source and destination pixel values. */
                        src_pix = *src_ptr++;
                        dst_pix = *dst_ptr;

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
                        *dst_ptr++ = 0xff000000 |
                                     ((uint32_t)(src_r + dst_r) << 16) |
                                     ((uint32_t)(src_g + dst_g) << 8) |
                                     (uint32_t)(src_b + dst_b);
                }
                src_ptr += src_line_inc;
                dst_ptr += dst_line_inc;
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_RULE(
        struct hal_image *dst_image,
        struct hal_image *src_image,
        struct hal_image *rule_image,
        int threshold)
{
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        hal_pixel_t * RESTRICT rule_ptr;
        int x, y, dw, sw, rw, w, dh, sh, rh, h;

        assert(dst_image != NULL);
        assert(src_image != NULL);
        assert(rule_image != NULL);

        /* Calc the width. */
        dw = dst_image->width;
        sw = src_image->width;
        rw = rule_image->width;
        w = dw;
        if (sw < w)
                w = sw;
        if (rw < w)
                w = rw;
        
        /* Calc the height. */
        dh = dst_image->height;
        sh = src_image->height;
        rh = rule_image->height;
        h = dh;
        if (sh < h)
                h = sh;
        if (rh < h)
                h = rh;

        if (threshold < 0)
                threshold = 0;
        if (threshold > 255)
                threshold = 255;

        /* Draw. */
        dst_ptr = dst_image->pixels;
        src_ptr = src_image->pixels;
        rule_ptr = rule_image->pixels;
        for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++)
                        if (hal_get_pixel_b(*(rule_ptr + x)) <= (unsigned char)threshold)
                                *(dst_ptr + x) = *(src_ptr + x);
                dst_ptr += dw;
                src_ptr += sw;
                rule_ptr += rw;
        }

        hal_notify_image_update(dst_image);
}

void
DRAW_IMAGE_MELT(
        struct hal_image *dst_image,
        struct hal_image *src_image,
        struct hal_image *rule_image,
        int threshold)
{
        hal_pixel_t * RESTRICT src_ptr;
        hal_pixel_t * RESTRICT dst_ptr;
        hal_pixel_t * RESTRICT rule_ptr;
        hal_pixel_t src_pix, dst_pix, rule_pix;
        float src_a, src_r, src_g, src_b, dst_a, dst_r, dst_g, dst_b, rule_a;
        int x, y, dw, sw, rw, w, dh, sh, rh, h;

        assert(dst_image != NULL);
        assert(src_image != NULL);
        assert(rule_image != NULL);

        /* Calc the width. */
        dw = dst_image->width;
        sw = src_image->width;
        rw = rule_image->width;
        w = dw;
        if (sw < w)
                w = sw;
        if (rw < w)
                w = rw;
        
        /* Calc the height. */
        dh = dst_image->height;
        sh = src_image->height;
        rh = rule_image->height;
        h = dh;
        if (sh < h)
                h = sh;
        if (rh < h)
                h = rh;

        if (threshold < 0)
                threshold = 0;
        if (threshold > 255)
                threshold = 255;

        /* Draw. */
        dst_ptr = dst_image->pixels;
        src_ptr = src_image->pixels;
        rule_ptr = rule_image->pixels;
        for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++) {
                        /* Get a source pixel. */
                        src_pix = src_ptr[x];

                        /* Get a destination pixel. */
                        dst_pix = dst_ptr[x];

                        /* Get a rule pixel. */
                        rule_pix = rule_ptr[x];

                        /* Calc alpha. */
                        rule_a = (float)hal_get_pixel_b(rule_pix) / 255.0f;
                        src_a = 2.0f * ((float)threshold / 255.0f) - rule_a;
                        src_a = src_a < 0 ? 0 : src_a;
                        src_a = src_a > 1.0f ? 1.0f : src_a;
                        dst_a = 1.0f - src_a;

                        /* Multiply alpha. */
                        src_r = src_a * (float)((src_pix >> 16) & 0xff);
                        src_g = src_a * (float)((src_pix >> 8) & 0xff);
                        src_b = src_a * (float)(src_pix & 0xff);

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        /* Store to the destination. */
                        dst_ptr[x] = 0xff000000 |
                                     ((uint32_t)(src_r + dst_r) << 16) |
                                     ((uint32_t)(src_g + dst_g) << 8) |
                                     (uint32_t)(src_b + dst_b);
                }
                dst_ptr += dw;
                src_ptr += sw;
                rule_ptr += rw;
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

        /* Draw nothing for coordinates that cannot be rasterized; a NaN fails every comparison. */
        if (!(x1 >= -100000.0f && x1 <= 100000.0f && y1 >= -100000.0f && y1 <= 100000.0f &&
              x2 >= -100000.0f && x2 <= 100000.0f && y2 >= -100000.0f && y2 <= 100000.0f &&
              x3 >= -100000.0f && x3 <= 100000.0f && y3 >= -100000.0f && y3 <= 100000.0f &&
              x4 >= -100000.0f && x4 <= 100000.0f && y4 >= -100000.0f && y4 <= 100000.0f))
                return;
        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /*
         * Sample only the part of the source rectangle inside the image.  The
         * far edges are added up as floats, which cannot overflow.
         */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)src_left + (float)src_width;
        bottom = (float)src_top + (float)src_height;
        right = (right < (float)sw ? right : (float)sw) - 1.0f;
        bottom = (bottom < (float)sh ? bottom : (float)sh) - 1.0f;
        if (right < left || bottom < top)
                return;

        scanline_conversion((float)x1,
                            (float)y1,
                            (float)src_left,
                            (float)src_top,
                            (float)x2,
                            (float)y2,
                            (float)src_left + (float)src_width,
                            (float)src_top,
                            (float)x3,
                            (float)y3,
                            (float)src_left,
                            (float)src_top + (float)src_height,
                            (float)x4,
                            (float)y4,
                            (float)src_left + (float)src_width,
                            (float)src_top + (float)src_height,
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
                if (max_x < 0 || min_x >= dw)
                        continue;	/* Wholly off the screen. */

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

        /* Draw nothing for coordinates that cannot be rasterized; a NaN fails every comparison. */
        if (!(x1 >= -100000.0f && x1 <= 100000.0f && y1 >= -100000.0f && y1 <= 100000.0f &&
              x2 >= -100000.0f && x2 <= 100000.0f && y2 >= -100000.0f && y2 <= 100000.0f &&
              x3 >= -100000.0f && x3 <= 100000.0f && y3 >= -100000.0f && y3 <= 100000.0f &&
              x4 >= -100000.0f && x4 <= 100000.0f && y4 >= -100000.0f && y4 <= 100000.0f))
                return;
        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /*
         * Sample only the part of the source rectangle inside the image.  The
         * far edges are added up as floats, which cannot overflow.
         */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)src_left + (float)src_width;
        bottom = (float)src_top + (float)src_height;
        right = (right < (float)sw ? right : (float)sw) - 1.0f;
        bottom = (bottom < (float)sh ? bottom : (float)sh) - 1.0f;
        if (right < left || bottom < top)
                return;

        scanline_conversion((float)x1,
                            (float)y1,
                            (float)src_left,
                            (float)src_top,
                            (float)x2,
                            (float)y2,
                            (float)src_left + (float)src_width,
                            (float)src_top,
                            (float)x3,
                            (float)y3,
                            (float)src_left,
                            (float)src_top + (float)src_height,
                            (float)x4,
                            (float)y4,
                            (float)src_left + (float)src_width,
                            (float)src_top + (float)src_height,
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
                if (max_x < 0 || min_x >= dw)
                        continue;	/* Wholly off the screen. */
                if (max_x >= dw)
                        max_x = dw - 1;

                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)scbuf1[y].sc_max_x - (float)scbuf1[y].sc_min_x;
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

        /* Draw nothing for coordinates that cannot be rasterized; a NaN fails every comparison. */
        if (!(x1 >= -100000.0f && x1 <= 100000.0f && y1 >= -100000.0f && y1 <= 100000.0f &&
              x2 >= -100000.0f && x2 <= 100000.0f && y2 >= -100000.0f && y2 <= 100000.0f &&
              x3 >= -100000.0f && x3 <= 100000.0f && y3 >= -100000.0f && y3 <= 100000.0f &&
              x4 >= -100000.0f && x4 <= 100000.0f && y4 >= -100000.0f && y4 <= 100000.0f))
                return;
        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /*
         * Sample only the part of the source rectangle inside the image.  The
         * far edges are added up as floats, which cannot overflow.
         */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)src_left + (float)src_width;
        bottom = (float)src_top + (float)src_height;
        right = (right < (float)sw ? right : (float)sw) - 1.0f;
        bottom = (bottom < (float)sh ? bottom : (float)sh) - 1.0f;
        if (right < left || bottom < top)
                return;

        scanline_conversion((float)x1,
                            (float)y1,
                            (float)src_left,
                            (float)src_top,
                            (float)x2,
                            (float)y2,
                            (float)src_left + (float)src_width,
                            (float)src_top,
                            (float)x3,
                            (float)y3,
                            (float)src_left,
                            (float)src_top + (float)src_height,
                            (float)x4,
                            (float)y4,
                            (float)src_left + (float)src_width,
                            (float)src_top + (float)src_height,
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
                if (max_x < 0 || min_x >= dw)
                        continue;	/* Wholly off the screen. */
                if (max_x >= dw)
                        max_x = dw - 1;

                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)scbuf1[y].sc_max_x - (float)scbuf1[y].sc_min_x;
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

        /* Draw nothing for coordinates that cannot be rasterized; a NaN fails every comparison. */
        if (!(x1 >= -100000.0f && x1 <= 100000.0f && y1 >= -100000.0f && y1 <= 100000.0f &&
              x2 >= -100000.0f && x2 <= 100000.0f && y2 >= -100000.0f && y2 <= 100000.0f &&
              x3 >= -100000.0f && x3 <= 100000.0f && y3 >= -100000.0f && y3 <= 100000.0f &&
              x4 >= -100000.0f && x4 <= 100000.0f && y4 >= -100000.0f && y4 <= 100000.0f))
                return;
        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        if (alpha == 0)
                return;
        a = (float)alpha / 255.0f;

        /*
         * Sample only the part of the source rectangle inside the image.  The
         * far edges are added up as floats, which cannot overflow.
         */
        left = (float)(src_left > 0 ? src_left : 0);
        top = (float)(src_top > 0 ? src_top : 0);
        right = (float)src_left + (float)src_width;
        bottom = (float)src_top + (float)src_height;
        right = (right < (float)sw ? right : (float)sw) - 1.0f;
        bottom = (bottom < (float)sh ? bottom : (float)sh) - 1.0f;
        if (right < left || bottom < top)
                return;

        scanline_conversion((float)x1,
                            (float)y1,
                            (float)src_left,
                            (float)src_top,
                            (float)x2,
                            (float)y2,
                            (float)src_left + (float)src_width,
                            (float)src_top,
                            (float)x3,
                            (float)y3,
                            (float)src_left,
                            (float)src_top + (float)src_height,
                            (float)x4,
                            (float)y4,
                            (float)src_left + (float)src_width,
                            (float)src_top + (float)src_height,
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
                if (max_x < 0 || min_x >= dw)
                        continue;	/* Wholly off the screen. */
                if (max_x >= dw)
                        max_x = dw - 1;

                tx = scbuf1[y].sc_min_tx;
                ty = scbuf1[y].sc_min_ty;
                div = (float)scbuf1[y].sc_max_x - (float)scbuf1[y].sc_min_x;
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
        int x, y;
        float alpha_f;

        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        alpha_f = (float)alpha / 255.0f;

        for(y = 0; y < dst_image->height; y++) {
                int src1_y, src2_y;

                src1_y = y - src1_top;
                src2_y = y - src2_top;

                for(x = 0; x < dst_image->width; x++) {
                        hal_pixel_t src1_pix, src2_pix, dst_pix;
                        float src_r, src_g, src_b;
                        float dst_r, dst_g, dst_b;
                        float src1_a, src2_a, dst_a;
                        int src1_x, src2_x;

                        src1_x = x - src1_left;
                        src2_x = x - src2_left;

                        /* Get the source and destination pixel values. */
                        if (src1_x >= 0 && src1_x < src1_image->width &&
                            src1_y >= 0 && src1_y < src1_image->height)
                                src1_pix = src1_image->pixels[src1_y * src1_image->width + src1_x];
                        else
                                src1_pix = 0;
                        if (src2_x >= 0 && src2_x < src2_image->width &&
                            src2_y >= 0 && src2_y < src2_image->height)
                                src2_pix = src2_image->pixels[src2_y * src2_image->width + src2_x];
                        else
                                src2_pix = 0;
                        dst_pix = dst_image->pixels[y * dst_image->width + x];

                        /* Calc alpha values. */
                        src1_a = alpha_f * ((float)hal_get_pixel_a(src1_pix) / 255.0f);
                        src2_a = (1.0f - alpha_f) * ((float)hal_get_pixel_a(src2_pix) / 255.0f);
                        dst_a = 1.0f - (src1_a + src2_a);

                        /* Multiply the alpha value and the source pixel value. */
                        src_r = src1_a * (float)((src1_pix >> 16) & 0xff) +
                                src2_a * (float)((src2_pix >> 16) & 0xff);
                        src_g = src1_a * (float)((src1_pix >> 8) & 0xff) +
                                src2_a * (float)((src2_pix >> 8) & 0xff);
                        src_b = src1_a * (float)(src1_pix & 0xff) +
                                src2_a * (float)(src2_pix & 0xff);

                        /* Multiply the alpha value and the destination pixel value. */
                        dst_r = dst_a * (float)((dst_pix >> 16) & 0xff);
                        dst_g = dst_a * (float)((dst_pix >> 8) & 0xff);
                        dst_b = dst_a * (float)(dst_pix & 0xff);

                        /* Store to the destination. */
                        dst_image->pixels[y * dst_image->width + x] =
                                0xff000000 |
                                ((uint32_t)(src_r + dst_r) << 16) |
                                ((uint32_t)(src_g + dst_g) << 8) |
                                (uint32_t)(src_b + dst_b);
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

        /* Draw nothing for coordinates that cannot be rasterized; a NaN fails every comparison. */
        if (!(src1_x1 >= -100000.0f && src1_x1 <= 100000.0f && src1_y1 >= -100000.0f && src1_y1 <= 100000.0f &&
              src1_x2 >= -100000.0f && src1_x2 <= 100000.0f && src1_y2 >= -100000.0f && src1_y2 <= 100000.0f &&
              src1_x3 >= -100000.0f && src1_x3 <= 100000.0f && src1_y3 >= -100000.0f && src1_y3 <= 100000.0f &&
              src1_x4 >= -100000.0f && src1_x4 <= 100000.0f && src1_y4 >= -100000.0f && src1_y4 <= 100000.0f &&
              src2_x1 >= -100000.0f && src2_x1 <= 100000.0f && src2_y1 >= -100000.0f && src2_y1 <= 100000.0f &&
              src2_x2 >= -100000.0f && src2_x2 <= 100000.0f && src2_y2 >= -100000.0f && src2_y2 <= 100000.0f &&
              src2_x3 >= -100000.0f && src2_x3 <= 100000.0f && src2_y3 >= -100000.0f && src2_y3 <= 100000.0f &&
              src2_x4 >= -100000.0f && src2_x4 <= 100000.0f && src2_y4 >= -100000.0f && src2_y4 <= 100000.0f))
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
        
        if (alpha < 0)
                alpha = 0;
        if (alpha > 255)
                alpha = 255;
        alpha_f = (float)alpha / 255.0f;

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
