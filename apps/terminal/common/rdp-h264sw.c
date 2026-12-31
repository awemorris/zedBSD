/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Software H.264 decoder backend for mikuterm's RDP client using libmedia's
 * h264sw decoder directly without Vulkan dependencies.
 */

#include "rdp-decoder.h"

#include "userland/desktop/libmedia/h264/h264sw-decoder.h"
#include "userland/desktop/libmedia/video/vcodec-nal.h"
#include "userland/desktop/librdp/rdp.h"

#include <errno.h>
#include <stdlib.h>

/*
 * Per-stream h264sw decoder wrapper.
 */
struct rdp_h264sw_ctx {
	struct h264sw_decoder *dec;
};

static int h264sw_create(void **ctx);
static void h264sw_destroy(void *ctx);
static int h264sw_decode(void *ctx, const uint8_t *data, size_t len, uint32_t *out_pixels, uint32_t out_w, uint32_t out_h, uint32_t *decoded_w, uint32_t *decoded_h);
static uint8_t clamp_u8(int32_t v);
static void yuv420_to_argb(const struct h264sw_frame *f, uint32_t *out_pixels, uint32_t out_w, uint32_t out_h);

/* Software H.264 decoder operations table. */
const struct rdp_decoder_ops rdp_h264sw_decoder_ops = {
	h264sw_create,
	h264sw_destroy,
	h264sw_decode
};

/*
 * Chooses the factors that turn one stream's samples into RGB.  matrix is the
 * H.273 number: 5 and 6 are BT.601, anything else is BT.709.  full_range is
 * nonzero for samples that use all 256 values, zero for limited range.
 */
void
rdp_colour_choose(
	unsigned matrix,
	int full_range,
	struct rdp_colour *colour)
{
	/* BT.709 in full range. */
	colour->luma_offset = 0;
	colour->luma = 65536;
	colour->red_cr = 103206;
	colour->green_cb = -12276;
	colour->green_cr = -30679;
	colour->blue_cb = 121609;

	/* BT.709 with the limited ranges stretched out. */
	if (!full_range) {
		colour->luma_offset = 16;
		colour->luma = 76309;
		colour->red_cr = 117489;
		colour->green_cb = -13975;
		colour->green_cr = -34925;
		colour->blue_cb = 138438;
	}

	/* The other matrices keep BT.709's factors. */
	if (matrix != 5U && matrix != 6U)
		return;

	/* BT.601 in full range. */
	colour->red_cr = 91881;
	colour->green_cb = -22553;
	colour->green_cr = -46802;
	colour->blue_cb = 116130;

	/* BT.601 with the limited ranges stretched out. */
	if (!full_range) {
		colour->red_cr = 104597;
		colour->green_cb = -25675;
		colour->green_cr = -53279;
		colour->blue_cb = 132201;
	}

	/* Succeeded: the factors are the matrix's. */
	return;
}

/*
 * Converts one pixel's samples to 0xFFRRGGBB.
 */
uint32_t
rdp_colour_pixel(
	const struct rdp_colour *colour,
	uint8_t luma,
	uint8_t cb,
	uint8_t cr)
{
	int32_t scaled;
	int32_t blue_difference;
	int32_t red_difference;
	uint8_t red;
	uint8_t green;
	uint8_t blue;

	/* The samples without their offsets. */
	scaled = colour->luma * ((int32_t)luma - colour->luma_offset);
	blue_difference = (int32_t)cb - 128;
	red_difference = (int32_t)cr - 128;

	/* Each channel, rounded and kept in a byte. */
	red = clamp_u8((scaled + colour->red_cr * red_difference + 32768) >> 16);
	green = clamp_u8((scaled + colour->green_cb * blue_difference + colour->green_cr * red_difference + 32768) >> 16);
	blue = clamp_u8((scaled + colour->blue_cb * blue_difference + 32768) >> 16);

	/* Succeeded: the pixel is opaque. */
	return 0xFF000000U | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
}

/* Creates an h264sw decoder context. */
static int
h264sw_create(
	void **ctx)
{
	struct rdp_h264sw_ctx *h;
	int error;
	if (ctx == NULL)
		return EINVAL;
	h = (struct rdp_h264sw_ctx *)calloc(1U, sizeof(*h));
	if (h == NULL)
		return ENOMEM;
	error = h264sw_decoder_create(&h->dec, 1U, NULL);
	if (error != 0) {
		free(h);
		return error;
	}
	h264sw_decoder_deblock(h->dec, H264SW_DEBLOCK_FAST);
	*ctx = h;
	return 0;
}

/* Destroys an h264sw decoder context. */
static void
h264sw_destroy(
	void *ctx)
{
	struct rdp_h264sw_ctx *h;
	if (ctx == NULL)
		return;
	h = (struct rdp_h264sw_ctx *)ctx;
	if (h->dec != NULL)
		h264sw_decoder_destroy(h->dec);
	free(h);
}

/* Decodes one Annex-B access unit and converts the resulting frame to ARGB. */
static int
h264sw_decode(
	void *ctx,
	const uint8_t *data,
	size_t len,
	uint32_t *out_pixels,
	uint32_t out_w,
	uint32_t out_h,
	uint32_t *decoded_w,
	uint32_t *decoded_h)
{
	struct rdp_h264sw_ctx *h;
	size_t cursor;
	const uint8_t *nal;
	size_t nal_len;
	struct h264sw_frame *frame;
	struct h264sw_frame *last;
	int error;
	if (ctx == NULL || data == NULL || len == 0U)
		return EINVAL;
	if (out_pixels != NULL &&
	    (out_w > RDP_MAX_DIMENSION || out_h > RDP_MAX_DIMENSION))
		return EINVAL;
	h = (struct rdp_h264sw_ctx *)ctx;
	cursor = 0U;
	last = NULL;

	/* Feeds each Annex-B NAL unit and drains any output frames. */
	while (vcodec_nal_find(data, len, &cursor, &nal, &nal_len) != 0) {
		error = h264sw_decoder_nal(h->dec, nal, nal_len, 0);
		if (error != 0 && error != EINVAL)
			return error;
		while ((frame = h264sw_decoder_output(h->dec)) != NULL) {
			if (last != NULL)
				h264sw_frame_unref(last);
			last = frame;
		}
	}

	/* Flushes the current picture so low-latency RDP frames appear at once. */
	error = h264sw_decoder_flush(h->dec);
	if (error != 0 && error != EINVAL) {
		if (last != NULL)
			h264sw_frame_unref(last);
		return error;
	}
	while ((frame = h264sw_decoder_output(h->dec)) != NULL) {
		if (last != NULL)
			h264sw_frame_unref(last);
		last = frame;
	}
	if (last == NULL)
		return EAGAIN;
	if (decoded_w != NULL)
		*decoded_w = last->crop_width > 0U ? last->crop_width : last->width;
	if (decoded_h != NULL)
		*decoded_h = last->crop_height > 0U ? last->crop_height : last->height;
	if (out_pixels != NULL && out_w > 0U && out_h > 0U)
		yuv420_to_argb(last, out_pixels, out_w, out_h);
	h264sw_frame_unref(last);
	return 0;
}

/* Clamps an integer sample to [0, 255]. */
static uint8_t
clamp_u8(
	int32_t v)
{
	if (v < 0)
		return 0U;
	if (v > 255)
		return 255U;
	return (uint8_t)v;
}

/* Converts a 4:2:0 YCbCr h264sw_frame into 0xAARRGGBB pixels. */
static void
yuv420_to_argb(
	const struct h264sw_frame *f,
	uint32_t *out_pixels,
	uint32_t out_w,
	uint32_t out_h)
{
	uint32_t src_w;
	uint32_t src_h;
	uint32_t ox;
	uint32_t oy;
	uint32_t sx;
	uint32_t sy;
	uint8_t y_val;
	uint8_t u_val;
	uint8_t v_val;
	unsigned matrix;
	int full_range;
	struct rdp_colour colour;
	src_w = f->crop_width > 0U ? f->crop_width : f->width;
	src_h = f->crop_height > 0U ? f->crop_height : f->height;
	if (src_w == 0U || src_h == 0U ||
	    src_w > RDP_MAX_DIMENSION || src_h > RDP_MAX_DIMENSION ||
	    out_w == 0U || out_h == 0U ||
	    out_w > RDP_MAX_DIMENSION || out_h > RDP_MAX_DIMENSION)
		return;
	if (f->plane[0] == NULL || f->plane[1] == NULL || f->plane[2] == NULL)
		return;
	if (f->crop_x > f->width || src_w > f->width - f->crop_x ||
	    f->crop_y > f->height || src_h > f->height - f->crop_y)
		return;

	/*
	 * The stream's marks choose the factors.  The servers this client can sign
	 * in to are zedBSD's, and those that mark nothing send BT.601 in limited
	 * range.
	 */
	matrix = 6U;
	full_range = 0;
	if (f->signal_present)
		full_range = f->full_range;
	if (f->colour_present)
		matrix = f->matrix_coefficients;
	rdp_colour_choose(matrix, full_range, &colour);

	for (oy = 0U; oy < out_h; oy++) {
		sy = f->crop_y + (uint32_t)(((uint64_t)oy * (uint64_t)src_h) / (uint64_t)out_h);
		for (ox = 0U; ox < out_w; ox++) {
			sx = f->crop_x + (uint32_t)(((uint64_t)ox * (uint64_t)src_w) / (uint64_t)out_w);
			y_val = f->plane[0][(size_t)sy * (size_t)f->stride[0] + (size_t)sx];
			u_val = f->plane[1][(size_t)(sy / 2U) * (size_t)f->stride[1] + (size_t)(sx / 2U)];
			v_val = f->plane[2][(size_t)(sy / 2U) * (size_t)f->stride[2] + (size_t)(sx / 2U)];
			out_pixels[(size_t)oy * (size_t)out_w + (size_t)ox] = rdp_colour_pixel(&colour, y_val, u_val, v_val);
		}
	}
}
