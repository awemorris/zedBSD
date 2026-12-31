/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The answers about a media type: whether the browser can play it (an
 * HTMLMediaElement's canPlayType) and whether Media Source Extensions
 * take it (MediaSource.isTypeSupported, addSourceBuffer).  A type is a
 * MIME type with parameters (RFC 9110 8.3.1); only its "codecs"
 * parameter (RFC 6381) is read, every other parameter is passed over.
 * The playable codecs are those the decoders have: H.264 (Baseline,
 * Main, High; level 5.1 at most), AAC-LC, and Opus (in Ogg, WebM, Matroska
 * and MP4; in Media Source Extensions in WebM only); and, once the hardware
 * has been found to decode it (wb_media_type_vp9_set), VP9 in video/webm
 * (profile 0, 8 bits, level 5.1 at most).
 */

#ifndef KEILAND_BROWSER_BASE_MEDIA_TYPE_H
#define KEILAND_BROWSER_BASE_MEDIA_TYPE_H

#include <stddef.h>
#include <stdint.h>

#define MEDIA_TYPE_NO		0U	/* "" */
#define MEDIA_TYPE_MAYBE	1U	/* "maybe" */
#define MEDIA_TYPE_PROBABLY	2U	/* "probably" */

#define MEDIA_TYPE_PLAY		0U	/* the question of canPlayType */
#define MEDIA_TYPE_MSE		1U	/* the question of Media Source Extensions: only PROBABLY or NO */

#define MEDIA_TYPE_VIDEO	1U	/* a kind the type says (*kinds) */
#define MEDIA_TYPE_AUDIO	2U
#define MEDIA_TYPE_WEBM		4U	/* the type's container is WebM (with the kinds) */

#define MEDIA_TYPE_TEXT_MAX	1024U	/* the longest type read; a longer one is NO */
#define MEDIA_TYPE_CODECS_MAX	8U	/* the most codecs in the list; more is NO */

/*
 * Answers a type (length bytes of text, not NUL-terminated, any bytes)
 * for a use (MEDIA_TYPE_PLAY or MEDIA_TYPE_MSE): writes *answer
 * (MEDIA_TYPE_*) and *kinds (the MEDIA_TYPE_VIDEO and _AUDIO bits of
 * its codecs, or of its major type when it names none; 0 for NO; with
 * MEDIA_TYPE_WEBM for a WebM container).
 * Returns 0, or EINVAL when answer or kinds is NULL, text is NULL with
 * length above 0, or use is neither.  The rules are the design's (the
 * containers, the codec items, the answers).
 * Untrusted input: reads only the length bytes; every call returns.
 */
int wb_media_type_check(const char *text, size_t length, unsigned use, unsigned *answer, unsigned *kinds);

/*
 * Says whether the hardware decodes VP9 and the largest picture it takes,
 * for the answers from now on; a width or a height of 0 says it does not,
 * which is where the process starts.  Sizes above 65535 are kept as 65535.
 * Any thread.
 */
void wb_media_type_vp9_set(uint32_t width, uint32_t height);

/* Returns 1 with the largest VP9 picture, or 0 (and both 0) while VP9 is not taken.  Any thread. */
int wb_media_type_vp9(uint32_t *width, uint32_t *height);

/*
 * Keeps the largest H.264 picture the hardware decodes, for decodingInfo; a
 * width or a height of 0 says it decodes none, which is where the process
 * starts.  No type's answer reads it: H.264 is taken without hardware, by
 * the software decoder.  Sizes above 65535 are kept as 65535.  Any thread.
 */
void wb_media_type_h264_hardware_set(uint32_t width, uint32_t height);

/* Returns 1 with the largest H.264 picture the hardware decodes, or 0 (and both 0) while there is none.  Any thread. */
int wb_media_type_h264_hardware(uint32_t *width, uint32_t *height);

#endif
