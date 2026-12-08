/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display core's NV12 checks (../gpu-image-check.h) on the host: an
 * exported NV12 picture in linear rows is checked as before (its layout
 * parameter, its shape, its rows inside the storage); one in Intel's Y
 * tiles is handed to the device's own bound, whatever the linear sum
 * says; a committed plane in linear rows is bounded as before; one whose
 * descriptor is a device layout must name the descriptor's stride and
 * offset and no more than its picture.  The descriptors' way from the
 * exports of one allocation through the imports to a commit's planes.
 *
 * cc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc -DKERN_UAPI_NATIVE \
 *    src/drivers/gpu/tests/host-image-check-test.c -o <out> && <out>
 */

#include "../gpu-image-check.h"

#include <stdio.h>
#include <string.h>

/* The checks run and those that failed. */
static unsigned checks;
static unsigned failures;

static void check(int passed, const char *what);
static void picture(struct gpu_image_descriptor *image, uint32_t width, uint32_t height, uint32_t stride, uint32_t tiling, uint32_t uv_units);
static void plane(struct gpu_display_plane_state *state, uint32_t width, uint32_t height, uint32_t stride, uint64_t offset);

int
main(void)
{
	struct gpu_image_descriptor image;
	struct gpu_display_plane_state state;
	uint64_t ytile_bytes;
	struct gpu_image_descriptor other;
	struct gpu_image_descriptor first_export;
	struct gpu_image_descriptor second_export;
	struct gpu_image_held first_import;
	struct gpu_image_held second_import;
	struct gpu_image_held not_imported;
	const struct gpu_image_descriptor *commit_images[3];
	int device_layout;
	int error;

	/* The decoder's 1920x1080 picture: pitch 1920, 1088 rows of Y tiles, CbCr at 1920 * 1088 (34 tile rows), 544 rows. */
	ytile_bytes = 1920U * 1088U + 1920U * 544U;

	/* Linear rows, as before. */
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_LINEAR, 0U);
	error = gpu_image_nv12_check(&image, 1920U * 1080U * 3U / 2U, &device_layout);
	check(error == 0 && !device_layout, "I1: a tight linear 1920x1080 picture fits its rows");
	error = gpu_image_nv12_check(&image, 1920U * 1080U * 3U / 2U - 1U, &device_layout);
	check(error == EINVAL, "I2: one byte short of its CbCr rows is refused");
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_LINEAR, (1920U * 1080U - 64U) / 64U);
	error = gpu_image_nv12_check(&image, 1U << 22, &device_layout);
	check(error == EINVAL, "I3: a CbCr offset inside the Y rows is refused");
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_LINEAR, 0U);
	image.layout_parameter |= 0x20000000U;
	error = gpu_image_nv12_check(&image, 1U << 22, &device_layout);
	check(error == EINVAL, "I4: an unknown layout bit is refused");
	image.layout_parameter = 3U << GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	error = gpu_image_nv12_check(&image, 1U << 22, &device_layout);
	check(error == EINVAL, "I5: an unknown colour space is refused");
	picture(&image, 1919U, 1080U, 1920U, GPU_IMAGE_LINEAR, 0U);
	error = gpu_image_nv12_check(&image, 1U << 22, &device_layout);
	check(error == EINVAL, "I6: an odd width is refused");
	picture(&image, 1920U, 1080U, 1916U, GPU_IMAGE_LINEAR, 0U);
	error = gpu_image_nv12_check(&image, 1U << 22, &device_layout);
	check(error == EINVAL, "I7: a stride shorter than a row is refused");

	/* Y tiles: the device's bound, not the rows' sum. */
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_INTEL_TILE_Y, 1920U * 1088U / 64U);
	error = gpu_image_nv12_check(&image, ytile_bytes, &device_layout);
	check(error == 0 && device_layout, "I8: the decoder's Y-tiled picture goes to the device's bound");
	image.layout_parameter |= GPU_IMAGE_NV12_FULL_RANGE | (GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT);
	error = gpu_image_nv12_check(&image, ytile_bytes, &device_layout);
	check(error == 0 && device_layout, "I9: with BT.709 and full range too");
	image.layout_parameter |= 0x20000000U;
	error = gpu_image_nv12_check(&image, ytile_bytes, &device_layout);
	check(error == EINVAL && !device_layout, "I10: an unknown bit is refused before the device is asked");
	picture(&image, 1920U, 1081U, 1920U, GPU_IMAGE_INTEL_TILE_Y, 0U);
	error = gpu_image_nv12_check(&image, ytile_bytes, &device_layout);
	check(error == EINVAL, "I11: an odd height is refused in any layout");

	/* Committed planes in linear rows, as before. */
	plane(&state, 1920U, 1080U, 1920U, 0U);
	error = gpu_commit_nv12_check(&state, 1920U * 1080U * 3U / 2U, 0, 0U, NULL);
	check(error == 0, "C1: a linear plane without a descriptor fits its rows");
	error = gpu_commit_nv12_check(&state, 1920U * 1080U * 3U / 2U - 1U, 0, 0U, NULL);
	check(error == EINVAL, "C2: one byte short is refused");
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_LINEAR, (1U << 21) / 64U);
	error = gpu_commit_nv12_check(&state, (1U << 21) + 1920U * 540U, 1, image.layout_parameter, &image);
	check(error == 0, "C3: a linear picture's CbCr at its descriptor's offset");
	error = gpu_commit_nv12_check(&state, (1U << 21) + 1920U * 540U - 1U, 1, image.layout_parameter, &image);
	check(error == EINVAL, "C4: and one byte short of it is refused");

	/* Committed planes in Y tiles: the descriptor's stride and offset, inside its picture. */
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_INTEL_TILE_Y, 1920U * 1088U / 64U);
	plane(&state, 1920U, 1080U, 1920U, 0U);
	error = gpu_commit_nv12_check(&state, ytile_bytes, 1, image.layout_parameter, &image);
	check(error == 0, "C5: a Y-tiled plane naming its descriptor's stride and offset is taken");
	plane(&state, 1920U, 1080U, 2048U, 0U);
	error = gpu_commit_nv12_check(&state, 1U << 24, 1, image.layout_parameter, &image);
	check(error == EINVAL, "C6: another stride is refused");
	plane(&state, 1920U, 1080U, 1920U, 4096U);
	error = gpu_commit_nv12_check(&state, 1U << 24, 1, image.layout_parameter, &image);
	check(error == EINVAL, "C7: another offset is refused");
	plane(&state, 1920U, 1088U, 1920U, 0U);
	error = gpu_commit_nv12_check(&state, 1U << 24, 1, image.layout_parameter, &image);
	check(error == EINVAL, "C8: more rows than the picture is refused");
	plane(&state, 1280U, 720U, 1920U, 0U);
	error = gpu_commit_nv12_check(&state, ytile_bytes, 1, image.layout_parameter, &image);
	check(error == 0, "C9: a smaller picture in the same tiles is taken");

	/*
	 * One allocation exported twice, as libmedia exports a decoded picture
	 * (once for the renderer, once with the display's descriptor): each
	 * export keeps its own stamped descriptor, each import its export's,
	 * and a commit hands each plane its resource's descriptor.
	 */
	picture(&image, 1920U, 1080U, 1920U, GPU_IMAGE_LINEAR, 0U);
	picture(&other, 1920U, 1080U, 2048U, GPU_IMAGE_INTEL_TILE_Y, 2048U * 1088U / 64U);
	gpu_image_export_keep(&first_export, &image, 0x5330U);
	gpu_image_export_keep(&second_export, &other, 0x5330U);
	check(first_export.device_id == 0x5330U && image.device_id == 0x5330U && first_export.tiling == GPU_IMAGE_LINEAR &&
	      second_export.tiling == GPU_IMAGE_INTEL_TILE_Y && second_export.stride == 2048U,
	      "H1: each export keeps its own descriptor, stamped with the device, and the exporter sees the stamp");
	memset(&first_import, 0, sizeof(first_import));
	memset(&second_import, 0, sizeof(second_import));
	memset(&not_imported, 0, sizeof(not_imported));
	gpu_image_held_import(&first_import, &first_export);
	gpu_image_held_import(&second_import, &second_export);
	memset(&second_export, 0, sizeof(second_export));
	commit_images[0] = gpu_image_held_for_commit(&first_import);
	commit_images[1] = gpu_image_held_for_commit(&second_import);
	commit_images[2] = gpu_image_held_for_commit(&not_imported);
	check(commit_images[0] != NULL && commit_images[0]->tiling == GPU_IMAGE_LINEAR && commit_images[0]->stride == 1920U &&
	      commit_images[1] != NULL && commit_images[1]->tiling == GPU_IMAGE_INTEL_TILE_Y && commit_images[1]->stride == 2048U &&
	      commit_images[1]->layout_parameter == 2048U * 1088U / 64U && commit_images[2] == NULL,
	      "H2: the commit hands each plane its import's own descriptor (the linear one, the Y-tiled one), none without an import");
	check(commit_images[1] != &second_export && commit_images[1] == &second_import.image,
	      "H3: the import's copy stays when the export goes");

	/* Reports the tally. */
	printf("host-image-check-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check and says a failed one. */
static void
check(
	int passed,
	const char *what)
{
	checks++;
	if (passed)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* An NV12 descriptor. */
static void
picture(
	struct gpu_image_descriptor *image,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	uint32_t tiling,
	uint32_t uv_units)
{
	memset(image, 0, sizeof(*image));
	image->version = GPU_ABI_VERSION;
	image->size = sizeof(*image);
	image->width = width;
	image->height = height;
	image->format = GPU_PIXEL_NV12;
	image->stride = stride;
	image->tiling = tiling;
	image->layout_parameter = uv_units;
}

/* An NV12 plane state. */
static void
plane(
	struct gpu_display_plane_state *state,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	uint64_t offset)
{
	memset(state, 0, sizeof(*state));
	state->format = GPU_PIXEL_NV12;
	state->width = width;
	state->height = height;
	state->stride = stride;
	state->offset = offset;
}
