/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * H.264 decoder backend for mikuterm's RDP client backed by libmedia
 * (Vulkan Video hardware acceleration with automatic h264sw fallback).
 */

#include "rdp-decoder.h"
#include "mikuterm.h"

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/librdp/rdp.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Per-stream libmedia decoder and scaler wrapper.
 */
struct rdp_media_ctx {
	struct media_decoder *dec;
	struct media_scaler *scaler;
};

static int media_create(void **ctx);
static void media_destroy(void *ctx);
static int media_decode(void *ctx, const uint8_t *data, size_t len, uint32_t *out_pixels, uint32_t out_w, uint32_t out_h, uint32_t *decoded_w, uint32_t *decoded_h);

/* libmedia H.264 decoder operations table. */
const struct rdp_decoder_ops rdp_media_decoder_ops = {
	media_create,
	media_destroy,
	media_decode
};

/* Creates a libmedia H.264 decoder context. */
static int
media_create(
	void **ctx)
{
	struct rdp_media_ctx *m;
	struct media_track track;
	int error;

	/* Opens an H.264 decoder via libmedia (Vulkan Video with h264sw fallback). */
	if (ctx == NULL)
		return EINVAL;
	*ctx = NULL;
	m = (struct rdp_media_ctx *)calloc(1U, sizeof(*m));
	if (m == NULL)
		return ENOMEM;
	memset(&track, 0, sizeof(track));
	track.kind = MEDIA_TRACK_VIDEO;
	track.codec = MEDIA_CODEC_H264;

	/* A stream that does not mark its colour is BT.601 in limited range. */
	track.colour_present = 1;
	track.colour_matrix = 6U;
	track.full_range = 0;
	error = media_decoder_open(&track, &m->dec);
	if (error != 0) {
		mikuterm_log("rdp-media: media_decoder_open failed error=%d", error);
		free(m);
		return error;
	}
	mikuterm_log("rdp-media: opened decoder=%s backend=%s",
		     media_decoder_name(m->dec), media_decoder_backend(m->dec));

	/* Requests fast deblocking when a software backend is active. */
	(void)media_decoder_deblock(m->dec, MEDIA_DEBLOCK_FAST);
	*ctx = m;
	return 0;
}

/* Destroys a libmedia H.264 decoder context and its scaler. */
static void
media_destroy(
	void *ctx)
{
	struct rdp_media_ctx *m;

	/* Releases the scaler and closes the underlying libmedia decoder. */
	if (ctx == NULL)
		return;
	m = (struct rdp_media_ctx *)ctx;
	if (m->scaler != NULL)
		media_scaler_free(m->scaler);
	if (m->dec != NULL)
		media_decoder_close(m->dec);
	free(m);
}

/* Decodes one Annex-B access unit and scales the resulting frame to 0xAARRGGBB. */
static int
media_decode(
	void *ctx,
	const uint8_t *data,
	size_t len,
	uint32_t *out_pixels,
	uint32_t out_w,
	uint32_t out_h,
	uint32_t *decoded_w,
	uint32_t *decoded_h)
{
	struct rdp_media_ctx *m;
	struct media_packet pkt;
	struct media_frame *frame;
	struct media_frame *last;
	int64_t pts;
	int fw;
	int fh;
	int rc;

	/* Sends the Annex-B access unit into libmedia. */
	if (ctx == NULL || data == NULL || len == 0U)
		return EINVAL;
	if (out_pixels != NULL &&
	    (out_w > RDP_MAX_DIMENSION || out_h > RDP_MAX_DIMENSION))
		return EINVAL;
	m = (struct rdp_media_ctx *)ctx;
	memset(&pkt, 0, sizeof(pkt));
	pkt.data = data;
	pkt.size = len;
	pkt.pts_us = 0;
	pkt.keyframe = 1;
	rc = media_decoder_send(m->dec, &pkt);
	if (rc != 0) {
		mikuterm_log("rdp-media: media_decoder_send failed rc=%d len=%zu", rc, len);
		return rc;
	}
	/* Drains any ready picture; if none yet, send an AUD to close the AU. */
	last = NULL;
	for (;;) {
		rc = media_decoder_receive(m->dec, &pts);
		if (rc < 0) {
			if (last != NULL)
				media_frame_free(&last);
			return -rc;
		}
		if (rc == 0)
			break;
		frame = media_decoder_picture(m->dec);
		if (frame != NULL) {
			if (last != NULL)
				media_frame_free(&last);
			last = frame;
		}
	}
	if (last == NULL) {
		static const uint8_t aud_nal[6] = {
			0x00U, 0x00U, 0x00U, 0x01U, 0x09U, 0xf0U
		};
		struct media_packet aud_pkt;
		memset(&aud_pkt, 0, sizeof(aud_pkt));
		aud_pkt.data = aud_nal;
		aud_pkt.size = sizeof(aud_nal);
		aud_pkt.pts_us = 0;
		aud_pkt.keyframe = 0;
		if (media_decoder_send(m->dec, &aud_pkt) == 0) {
			for (;;) {
				rc = media_decoder_receive(m->dec, &pts);
				if (rc <= 0)
					break;
				frame = media_decoder_picture(m->dec);
				if (frame != NULL) {
					if (last != NULL)
						media_frame_free(&last);
					last = frame;
				}
			}
		}
	}

	/* Scales the latest decoded picture to 0xAARRGGBB if one arrived. */
	if (last == NULL)
		return EAGAIN;
	fw = 0;
	fh = 0;
	media_frame_size(last, &fw, &fh);
	if (decoded_w != NULL && fw > 0)
		*decoded_w = (uint32_t)fw;
	if (decoded_h != NULL && fh > 0)
		*decoded_h = (uint32_t)fh;
	if (out_pixels != NULL && out_w > 0U && out_h > 0U) {
		rc = media_frame_scale(last, &m->scaler, out_pixels,
				       (size_t)out_w * sizeof(uint32_t),
				       (int)out_w, (int)out_h);
		if (rc != 0) {
			mikuterm_log("rdp-media: media_frame_scale failed rc=%d fw=%d fh=%d out=%ux%u",
				     rc, fw, fh, out_w, out_h);
			media_frame_free(&last);
			return rc;
		}
	}

	/* Releases the retained frame after scaling. */
	media_frame_free(&last);
	return 0;
}
