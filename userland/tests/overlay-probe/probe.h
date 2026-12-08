/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay probe's shared parts: its report lines, its NV12 pictures
 * (one of the program's own in linear rows, and pictures the video decoder
 * wrote in the layout the GPU gave them), and its two runs (the direct
 * display without a compositor, and a Wayland client of the compositor).
 */

#ifndef OVERLAY_PROBE_H
#define OVERLAY_PROBE_H

#include <stdint.h>
#include <uapi/gpu.h>

#include "userland/desktop/libmedia/media.h"

/* The pictures a run holds at most: decoded frames are kept while shown. */
#define PROBE_DECODED_MAX	2U

/*
 * One NV12 picture with its scanout capability: the fd of its memory and
 * the description the kernel recorded at its export.  frame is the decoded
 * frame that owns the fd (NULL for the program's own picture, whose fd is
 * the program's).
 */
struct probe_picture {
	int fd;
	struct gpu_image_descriptor image;
	struct media_frame *frame;
};

/*
 * A video decoder's pictures: the file, its video track's decoder, and the
 * frames decoded and kept.
 */
struct probe_video {
	struct media_file *file;
	struct media_decoder *decoder;
	unsigned track;
	struct probe_picture pictures[PROBE_DECODED_MAX];
	unsigned count;
};

void probe_check(int passed, const char *what, long long first, long long second);
int probe_failures(void);
void probe_sleep_ms(unsigned milliseconds);
int probe_linear_picture(uint32_t width, uint32_t height, struct probe_picture *picture);
void probe_linear_free(struct probe_picture *picture);
int probe_video_open(const char *path, unsigned wanted, struct probe_video *video);
void probe_video_close(struct probe_video *video);
int probe_backlight(unsigned percent, unsigned *previous);
int probe_direct_run(const char *video_path, unsigned hold_ms);
int probe_client_run(const char *video_path, unsigned lost_wait_ms);

#endif
