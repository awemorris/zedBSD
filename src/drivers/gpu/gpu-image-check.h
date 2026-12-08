/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display core's checks of a shared NV12 picture: its descriptor at
 * the export, and a committed plane against the storage and the
 * descriptor the import carried.
 *
 * An NV12 picture in linear rows is bounded here by its stride (the Y
 * half, then the CbCr half at its offset); one in a layout of the
 * exporting device (GPU_IMAGE_INTEL_TILE_Y) is bounded by the bytes the
 * device says it takes (gpu_image_layout_bytes() in gpu.c), which count
 * the last rows of tiles the linear sum would miss.  A committed plane of
 * a device layout must name the stride and offset its descriptor names:
 * the core cannot recount the tiles, and the backend reads the layout from
 * the descriptor the commit hands it.
 */

#ifndef DRIVERS_GPU_IMAGE_CHECK_H
#define DRIVERS_GPU_IMAGE_CHECK_H

#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Checks an exported NV12 picture's descriptor against the resource's
 * bytes: its layout parameter's known bits and colour space, an even size,
 * a stride of at least a row, an offset inside the storage; a linear one
 * then by its rows (the CbCr half at its offset, after the Y half).  Sets
 * *device_layout when the layout is the device's own: the caller then
 * bounds it by the device's answer.  Returns 0 or EINVAL.
 */
static inline int
gpu_image_nv12_check(
	const struct gpu_image_descriptor *image,
	uint64_t resource_bytes,
	int *device_layout)
{
	uint64_t uv_offset;
	uint64_t chroma_bytes;
	uint32_t colorspace;

	/* The layout parameter's known bits and colour space, in every layout. */
	*device_layout = 0;
	if ((image->layout_parameter & ~GPU_IMAGE_NV12_KNOWN_MASK) != 0U)
		return EINVAL;
	colorspace = (image->layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	if (colorspace > GPU_IMAGE_NV12_BT2020)
		return EINVAL;

	/* An even picture, a row's stride, an offset inside the storage. */
	if (image->width < 2U ||
	    image->height < 2U ||
	    (image->width & 1U) != 0U ||
	    (image->height & 1U) != 0U ||
	    image->height > UINT32_MAX / 2U)
		return EINVAL;
	if (image->stride < image->width || (image->stride & 3U) != 0U)
		return EINVAL;
	if (image->offset > UINT32_MAX || image->offset > resource_bytes)
		return EINVAL;

	/* A layout of the device's own: the device bounds it. */
	if (image->tiling != GPU_IMAGE_LINEAR) {
		*device_layout = 1;
		return 0;
	}

	/* Linear rows: the Y half, then the CbCr half at its offset. */
	uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (uv_offset == 0U)
		uv_offset = (uint64_t)image->stride * image->height;
	chroma_bytes = (uint64_t)image->stride * (image->height / 2U);
	if (uv_offset < (uint64_t)image->stride * image->height ||
	    uv_offset > resource_bytes - image->offset ||
	    chroma_bytes > resource_bytes - image->offset - uv_offset)
		return EINVAL;

	/* Succeeded: every row lies inside the storage. */
	return 0;
}

/*
 * Checks a committed NV12 plane against its storage: a plane whose
 * imported descriptor (image, NULL for none) is a device layout must name
 * that descriptor's stride and offset and no more rows or columns than it;
 * any other is bounded by its rows as linear NV12, the CbCr half at the
 * descriptor's offset when the resource is an NV12 picture
 * (layout_parameter), else right after the Y half.  Returns 0 or EINVAL.
 */
static inline int
gpu_commit_nv12_check(
	const struct gpu_display_plane_state *state,
	uint64_t resource_bytes,
	int resource_nv12,
	uint32_t layout_parameter,
	const struct gpu_image_descriptor *image)
{
	uint64_t uv_offset;
	uint64_t param_uv;
	uint64_t chroma_bytes;

	/* A device layout: the descriptor's stride and offset, inside its picture. */
	if (image != NULL && image->format == GPU_PIXEL_NV12 && image->tiling != GPU_IMAGE_LINEAR) {
		if (state->stride != image->stride ||
		    state->offset != image->offset ||
		    state->width > image->width ||
		    state->height > image->height)
			return EINVAL;
		return 0;
	}

	/* Linear rows. */
	uv_offset = (uint64_t)state->stride * state->height;
	if (resource_nv12) {
		param_uv = (uint64_t)(layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
		if (param_uv != 0U)
			uv_offset = param_uv;
	}
	chroma_bytes = (uint64_t)state->stride * (state->height / 2U);
	if (state->offset > resource_bytes ||
	    uv_offset < (uint64_t)state->stride * state->height ||
	    uv_offset > resource_bytes - state->offset ||
	    chroma_bytes > resource_bytes - state->offset - uv_offset)
		return EINVAL;

	/* Succeeded: every row lies inside the storage. */
	return 0;
}

/*
 * The descriptor an imported resource keeps: the one the export it was
 * imported from carried (has_image nonzero), which a commit hands the
 * display backend with the plane that names the resource.  Each export
 * keeps its own descriptor, so two exports of one allocation (one for the
 * renderer, one for a display) give their imports their own.
 */
struct gpu_image_held {
	struct gpu_image_descriptor image;
	int has_image;
};

/*
 * Keeps an export's descriptor, checked by the caller: the exporting
 * device's identity is stamped into the request's copy (which goes back to
 * the exporter) and the export keeps the stamped descriptor for its
 * imports.
 */
static inline void
gpu_image_export_keep(
	struct gpu_image_descriptor *kept,
	struct gpu_image_descriptor *request,
	uint64_t identity)
{
	/* The device the allocation belongs to names it. */
	request->device_id = identity;

	/* Succeeded: the export keeps the descriptor as the exporter sees it. */
	*kept = *request;
}

/* Gives an imported resource the descriptor its export kept. */
static inline void
gpu_image_held_import(
	struct gpu_image_held *held,
	const struct gpu_image_descriptor *exported)
{
	/* Succeeded: the resource keeps a copy, whatever happens to the export. */
	held->image = *exported;
	held->has_image = 1;
}

/* Reports the descriptor a commit hands the backend with a plane naming the resource, or NULL without one. */
static inline const struct gpu_image_descriptor *
gpu_image_held_for_commit(
	const struct gpu_image_held *held)
{
	/* Storage that was not imported with a descriptor has none. */
	if (!held->has_image)
		return NULL;

	/* Succeeded: the resource's own copy. */
	return &held->image;
}

#endif /* DRIVERS_GPU_IMAGE_CHECK_H */
