/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Moving pictures: the frames of an animated GIF, PNG or WebP file, and the
 * picture shown at each.  A frame's own pixels are decoded by making a still
 * file of it and giving that to img_decode; this module lays them over the
 * frames before, as each frame's disposal and blending say.
 *
 * An img_anim reads the bytes it was opened with for as long as it lives, and
 * does not own them.  It is used by one thread at a time (two opened with the
 * same bytes are apart).
 */
#ifndef KEILAND_BROWSER_IMAGE_ANIM_H
#define KEILAND_BROWSER_IMAGE_ANIM_H

#include "image/image.h"

/* The most frames read of a file. */
#define IMG_ANIM_FRAMES_MAX	16384

/* What becomes of a frame's rectangle before the next frame: it stays, it is cleared, or what was there before comes back. */
enum img_anim_dispose {
	IMG_ANIM_KEEP,
	IMG_ANIM_CLEAR,
	IMG_ANIM_RESTORE
};

/* A frame as the file has it: where its data is (offset up to end, as its format's reader left it), its rectangle on the canvas, its time in milliseconds, its disposal, whether it is blended over the canvas or replaces it, and a GIF's transparent index (-1: none). */
struct img_anim_frame {
	size_t offset;
	size_t end;
	int x;
	int y;
	int width;
	int height;
	int delay;
	int dispose;
	int blend;
	int transparent;
};

/* The frames of a file, the canvas they are laid on and how many times they are played (0: for ever). */
struct img_anim_table {
	struct img_anim_frame *frames;
	int count;
	int room;
	int width;
	int height;
	int plays;
};

struct img_anim;

int img_anim_open(const unsigned char *bytes, size_t length, struct img_anim **anim);
void img_anim_close(struct img_anim *anim);
int img_anim_frames(const struct img_anim *anim);
int img_anim_plays(const struct img_anim *anim);
int img_anim_delay(const struct img_anim *anim, int index);
int img_anim_compose(struct img_anim *anim, int index, struct img_bitmap *out, int changed[4]);
void img_anim_rest(struct img_anim *anim);
size_t img_anim_held(const struct img_anim *anim);

/* For the readers of the formats (anim-gif.c, anim-png.c, webp.c). */
int img_anim_table_add(struct img_anim_table *table, const struct img_anim_frame *frame);
int img_anim_scan_gif(const unsigned char *bytes, size_t length, struct img_anim_table *table);
int img_anim_still_gif(const unsigned char *bytes, size_t length, const struct img_anim_frame *frame, unsigned char **still, size_t *still_length);
int img_anim_scan_png(const unsigned char *bytes, size_t length, struct img_anim_table *table);
int img_anim_still_png(const unsigned char *bytes, size_t length, const struct img_anim_frame *frame, unsigned char **still, size_t *still_length);
int img_anim_scan_webp(const unsigned char *bytes, size_t length, struct img_anim_table *table);
int img_anim_still_webp(const unsigned char *bytes, size_t length, const struct img_anim_frame *frame, unsigned char **still, size_t *still_length);

#endif
