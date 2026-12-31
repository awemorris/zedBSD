/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared images (gpu/share.h) as the pages hold them and as the GPU renderer
 * (vulkan.c) draws them.
 *
 * A shared image is made by the thread that draws into it, and counted: the
 * maker holds one, each bitmap made of it one more (kept by the commit that
 * shows it) and each frame that reads it one until that frame has finished.
 * When the count falls back to the maker's alone, free tells the maker that
 * the image may be drawn into again.
 *
 * The renderer imports each image once into its device and keeps it in the
 * textures' table (texture.h) under the image's number; a picture it has not
 * read yet (a new serial of the bitmap) it takes from the external queue
 * family before the frame that reads it.  An image the renderer cannot read
 * draws as nothing.
 */

#ifndef KEILAND_BROWSER_PAINT_SHARED_IMAGE_H
#define KEILAND_BROWSER_PAINT_SHARED_IMAGE_H

#include "gpu/share.h"
#include "image/image.h"
#include "paint/gpu.h"

/*
 * One shared image: its layout, a descriptor of its memory, a number of its
 * own that no other image has, and how many hold it.  free tells the maker,
 * on the thread that dropped the last hold but its own, that the image may be
 * drawn into again; it is called with the image's lock taken, so it must only
 * let the maker know, and neither release the image nor wait for the thread
 * that releases it.  After paint_shared_image_release returns, free is not
 * called.
 */
struct paint_shared_image {
	struct gpu_share_layout layout;
	int descriptor;
	uint64_t number;
	unsigned holds;
	void (*free)(void *context, struct paint_shared_image *image);
	void *context;

	/* The lock of the drops and the maker's release, and whether the maker released. */
	unsigned lock;
	int released;

	/* A picture of the image's size that shows nothing, for the CPU, which cannot read the image; NULL until asked for. */
	uint32_t *blank;
};

/*
 * Makes a shared image of a layout and its descriptor, held by the maker.
 * The image takes the descriptor when it is made (0); on failure (EINVAL,
 * ENOMEM) the descriptor stays the caller's.
 */
int paint_shared_image_make(const struct gpu_share_layout *layout, int descriptor, void (*free)(void *context, struct paint_shared_image *image), void *context, struct paint_shared_image **image);

/* The maker lets its image go; it goes when nothing else holds it. */
void paint_shared_image_release(struct paint_shared_image *image);

/* Takes one more hold, and lets one go. */
void paint_shared_image_retain(struct paint_shared_image *image);
void paint_shared_image_drop(struct paint_shared_image *image);

/*
 * Makes a bitmap of a picture of the image, of a new serial and the lineage
 * given: no pixels, and a hold that keeps the image until the bitmap and the
 * commits that show it let go.  0, or ENOMEM.
 */
int paint_shared_image_bitmap(struct paint_shared_image *image, uint64_t lineage, struct img_bitmap *bitmap);

/* The pixels, all transparent, that stand for the image where the CPU draws; NULL without memory. */
uint32_t *paint_shared_image_blank(struct paint_shared_image *image);

/*
 * The renderer's part.  shared_image_open and shared_image_close make and
 * release what the renderer keeps for shared images; shared_image_take gives
 * the place of the texture of a bitmap's image for the frame being staged (0
 * when it cannot be read); shared_image_hold keeps an image for the frame
 * until shared_image_frame_done.  shared_image_pending tells whether a
 * picture waits to be taken from its drawer, shared_image_record records the
 * barriers that take them, and shared_image_settled notes that they ran.
 */
void shared_image_open(struct paint_gpu *gpu);
void shared_image_close(struct paint_gpu *gpu);
int shared_image_take(struct paint_gpu *gpu, const struct img_bitmap *bitmap, size_t *index);
int shared_image_hold(struct paint_gpu *gpu, struct paint_shared_image *image);
void shared_image_frame_done(struct paint_gpu *gpu);
int shared_image_pending(const struct paint_gpu *gpu);
void shared_image_record(struct paint_gpu *gpu, VkCommandBuffer commands);
void shared_image_settled(struct paint_gpu *gpu);

#endif
