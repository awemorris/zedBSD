/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The image layouts the V3D and the display of the BCM2711 and BCM2712
 * share between them: RGB32 in either byte order and two-plane NV12, both
 * in linear rows, in one contiguous run of RAM below one GiB (what the Pi
 * 4's HVS and both V3Ds reach).  A pure check of a description against the
 * allocation's bytes and physical run, so that a host test can run it.
 */

#ifndef KERN_DRIVERS_GPU_BCM2711_SHARE_IMAGE_H
#define KERN_DRIVERS_GPU_BCM2711_SHARE_IMAGE_H

#include <stdint.h>

#include <uapi/errno.h>
#include <uapi/gpu.h>

/* The last physical address both devices reach. */
#define BCM2711_SHARE_ADDRESS_LAST	0x3fffffffULL

static inline int bcm2711_share_image_check(uint64_t bytes, uint64_t physical, uint64_t run, const struct gpu_image_descriptor *image);
static inline int bcm2711_share_picture_check(uint64_t bytes, const struct gpu_image_descriptor *image);

/*
 * Checks an image description against an allocation of bytes whose
 * physical run (run bytes from physical) is contiguous: the whole image
 * lies inside it, and the run below one GiB.  Returns 0, EINVAL for a
 * description that does not fit, or ENOTSUP for one no device here reads.
 */
static inline int
bcm2711_share_image_check(
	uint64_t bytes,
	uint64_t physical,
	uint64_t run,
	const struct gpu_image_descriptor *image)
{
	uint64_t rows;
	int error;

	/* Linear rows of a format both devices read, describing this whole allocation. */
	if (image->width == 0 || image->width > UINT32_MAX / 4U || image->height == 0)
		return EINVAL;
	if (image->format != GPU_PIXEL_BGRA8888 &&
	    image->format != GPU_PIXEL_RGBA8888 &&
	    image->format != GPU_PIXEL_NV12)
		return ENOTSUP;
	if (image->tiling != GPU_IMAGE_LINEAR || image->allocation_bytes != bytes)
		return ENOTSUP;
	if ((image->offset & 3U) != 0 || image->offset > bytes)
		return EINVAL;

	/* An NV12 picture: its two halves; RGB32: four-byte pixels in rows of the stride. */
	if (image->format == GPU_PIXEL_NV12) {
		/* The Y and the CbCr rows. */
		error = bcm2711_share_picture_check(bytes, image);
		if (error != 0)
			return error;
	} else {
		/* The rows, every one inside the allocation. */
		if (image->stride < image->width * 4U || (image->stride & 3U) != 0)
			return EINVAL;
		rows = (uint64_t)image->stride * image->height;
		if (rows > bytes - image->offset)
			return EINVAL;
	}

	/* The physical run below one GiB. */
	if (run == 0 || physical > BCM2711_SHARE_ADDRESS_LAST || run - 1U > BCM2711_SHARE_ADDRESS_LAST - physical)
		return ENOTSUP;

	/* Succeeded: no row of the image and no DMA address leaves the allocation. */
	return 0;
}

/*
 * Checks an NV12 picture in linear rows: an even size, a stride of at
 * least a row on four bytes, the description's known bits and colour
 * space, and the CbCr rows where the description puts them (in 64-byte
 * units, right after the Y rows when it names none), after the Y rows and
 * inside the allocation with them.  Returns 0 or EINVAL.
 */
static inline int
bcm2711_share_picture_check(
	uint64_t bytes,
	const struct gpu_image_descriptor *image)
{
	uint64_t luma;
	uint64_t chroma;
	uint32_t colour;

	/* An even size, and rows of at least the width on four bytes. */
	if ((image->width & 1U) != 0 || (image->height & 1U) != 0)
		return EINVAL;
	if (image->stride < image->width || (image->stride & 3U) != 0)
		return EINVAL;

	/* Only the parameter's defined bits and spaces. */
	if ((image->layout_parameter & ~GPU_IMAGE_NV12_KNOWN_MASK) != 0)
		return EINVAL;
	colour = (image->layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	if (colour > GPU_IMAGE_NV12_BT2020)
		return EINVAL;

	/* The CbCr rows: where the parameter says, else right after the Y rows, never inside them. */
	luma = (uint64_t)image->stride * image->height;
	chroma = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (chroma == 0)
		chroma = luma;
	if (chroma < luma)
		return EINVAL;

	/* Every CbCr row inside the allocation, after the picture's offset. */
	if (chroma > bytes - image->offset)
		return EINVAL;
	if ((uint64_t)image->stride * (image->height / 2U) > bytes - image->offset - chroma)
		return EINVAL;

	/* Succeeded: both halves lie inside the allocation. */
	return 0;
}

#endif
