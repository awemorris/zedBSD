/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i915 node's image layouts (../i915/image-layout.h) on the host: its
 * GPU_IMAGE_LAYOUTS answer for RGB is the core's for a device without
 * layouts (gpu_layouts_linear) for every use and display asked about, so a
 * swapchain's layout does not change; NV12 is offered in Y tiles (with the
 * video decoder's CbCr offset) then linear rows; the bytes of a Y-tiled
 * picture count the last tile row of its CbCr half and refuse a CbCr half
 * off a tile row; an export's NV12 description that names no layout gets
 * the bound picture's (Y tiles for an optimal picture, linear rows for a
 * linear one, the colour bits kept) and the core's check of the answer;
 * and such a picture goes through the core's export and commit checks.
 *
 * cc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc -DKERN_UAPI_NATIVE \
 *    src/drivers/gpu/tests/host-i915-image-layout-test.c -o <out> && <out>
 */

#include "../i915/image-layout.h"

#include <stdio.h>
#include <string.h>

/* The checks run and those that failed. */
static unsigned checks;
static unsigned failures;

static void check(int passed, const char *what);
static void question(struct gpu_image_layouts *request, uint32_t format, uint32_t uses, uint32_t display_id);
static void decoder_picture(struct i915_nv12_layout *layout, uint32_t width, uint32_t height, uint32_t linear);
static void asked(struct gpu_image_descriptor *image, uint32_t width, uint32_t height, uint64_t bytes);
static void case_rgb_is_the_core_answer(void);
static void case_nv12_offers(void);
static void case_tile_bytes(void);
static void case_describe(void);
static void case_core_checks(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases. */
	case_rgb_is_the_core_answer();
	case_nv12_offers();
	case_tile_bytes();
	case_describe();
	case_core_checks();

	/* Reports the tally. */
	printf("host-i915-image-layout-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* RGB: the node's answer is the core's default, entry for entry, for every use, display and capability set. */
static void
case_rgb_is_the_core_answer(
	void)
{
	static const uint32_t capability_sets[3] = {
		GPU_CAP_COMMAND | GPU_CAP_SHARE,
		GPU_CAP_COMMAND | GPU_CAP_SHARE | GPU_CAP_DISPLAY,
		GPU_CAP_SHARE
	};
	static const uint32_t formats[2] = { GPU_PIXEL_BGRA8888, GPU_PIXEL_RGBA8888 };
	struct gpu_image_layouts node;
	struct gpu_image_layouts core;
	uint32_t set;
	uint32_t format;
	uint32_t uses;
	uint32_t display;
	int scanout;
	int same;
	int differ;

	/* Every capability set, format, use set, display and overlay offer. */
	same = 1;
	for (set = 0U; set < 3U; set++) {
		for (format = 0U; format < 2U; format++) {
			for (uses = 0U; uses < 16U; uses++) {
				for (display = 0U; display < 2U; display++) {
					for (scanout = 0; scanout < 2; scanout++) {
						question(&node, formats[format], uses, display);
						question(&core, formats[format], uses, display);
						i915_image_layouts_answer(capability_sets[set], scanout, &node);
						gpu_layouts_linear(capability_sets[set], &core);
						differ = memcmp(&node, &core, sizeof(node));
						if (differ != 0)
							same = 0;
					}
				}
			}
		}
	}
	check(same, "RGB: the node's answer is the core's default for every question (384 questions)");

	/* The swapchain's question (render, sample, share) gets linear rows alone, first. */
	question(&node, GPU_PIXEL_BGRA8888, GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE | GPU_LAYOUT_SHARE, 0U);
	i915_image_layouts_answer(GPU_CAP_COMMAND | GPU_CAP_SHARE | GPU_CAP_DISPLAY, 1, &node);
	check(node.count == 1U && node.entry[0].tiling == GPU_IMAGE_LINEAR && node.entry[0].parameter == 0U, "RGB: the swapchain's question is answered linear rows alone");
}

/* NV12: Y tiles with the decoder's CbCr offset, then linear rows, each with the uses it has. */
static void
case_nv12_offers(
	void)
{
	struct gpu_image_layouts request;
	const uint32_t caps = GPU_CAP_COMMAND | GPU_CAP_SHARE | GPU_CAP_DISPLAY;

	/* Sampled and shared, shown by the overlay. */
	question(&request, GPU_PIXEL_NV12, GPU_LAYOUT_SAMPLE | GPU_LAYOUT_SHARE | GPU_LAYOUT_SCANOUT, 1U);
	i915_image_layouts_answer(caps, 1, &request);
	check(request.count == 2U, "NV12: two layouts");
	check(request.entry[0].tiling == GPU_IMAGE_INTEL_TILE_Y && request.entry[0].parameter == 1920U * 1088U / 64U, "NV12: Y tiles first, the decoder's CbCr offset (1920 x 1088 rows)");
	check(request.entry[1].tiling == GPU_IMAGE_LINEAR && request.entry[1].parameter == 0U, "NV12: then linear rows");
	check(request.entry[0].flags == (GPU_LAYOUT_SAMPLE | GPU_LAYOUT_SHARE | GPU_LAYOUT_SCANOUT), "NV12: sampled, shared, shown");

	/* Not shown without the overlay; nothing drawn to. */
	question(&request, GPU_PIXEL_NV12, GPU_LAYOUT_SCANOUT, 1U);
	i915_image_layouts_answer(caps, 0, &request);
	check(request.count == 0U, "NV12: no overlay, no scanout layout");
	question(&request, GPU_PIXEL_NV12, GPU_LAYOUT_RENDER, 0U);
	i915_image_layouts_answer(caps, 1, &request);
	check(request.count == 0U, "NV12: not a colour attachment");

	/* A 640 x 360 picture: pitch 640, rows 368 (360 to 16, then to 32). */
	question(&request, GPU_PIXEL_NV12, GPU_LAYOUT_SHARE, 0U);
	request.width = 640U;
	request.height = 360U;
	i915_image_layouts_answer(caps, 1, &request);
	check(request.count == 2U && request.entry[0].parameter == 640U * 384U / 64U, "NV12: 640 x 360 CbCr after 384 rows");
}

/* The bytes of a Y-tiled picture: the last CbCr tile row counted; off-tile CbCr and other layouts refused. */
static void
case_tile_bytes(
	void)
{
	struct gpu_image_descriptor image;
	uint64_t bytes;
	int error;

	/* The decoder's 1080p picture (S00's dump: pitch 1920, CbCr at 2088960). */
	asked(&image, 1920U, 1088U, 4U << 20);
	image.tiling = GPU_IMAGE_INTEL_TILE_Y;
	image.stride = 1920U;
	image.layout_parameter = 2088960U >> 6;
	bytes = 0U;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == 0 && bytes == 2088960U + 1920U * 544U, "bytes: Y rows and 544 CbCr rows (544 > 1088 / 2)");

	/* A 1080-row picture: the CbCr half's last tile row is counted. */
	image.height = 1080U;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == 0 && bytes == 2088960U + 1920U * 544U, "bytes: 540 CbCr rows take 544");

	/* The CbCr half off a tile row, inside the Y rows, or at 0. */
	image.layout_parameter = (2088960U + 64U) >> 6;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EINVAL, "bytes: CbCr off a tile row refused");
	image.layout_parameter = (1920U * 32U * 16U) >> 6;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EINVAL, "bytes: CbCr inside the Y rows refused");
	image.layout_parameter = 0U;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EINVAL, "bytes: no CbCr offset refused");

	/* A stride off the tile, a picture off a tile. */
	image.layout_parameter = 2088960U >> 6;
	image.stride = 1984U + 32U;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EINVAL, "bytes: stride not a multiple of 128 refused");
	image.stride = 1920U;
	image.offset = 2048U;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EINVAL, "bytes: a picture off a tile refused");

	/* RGB in Y tiles and linear rows are not the node's own layouts. */
	image.offset = 0U;
	image.format = GPU_PIXEL_BGRA8888;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EOPNOTSUPP, "bytes: RGB in Y tiles is not shared");
	image.format = GPU_PIXEL_NV12;
	image.tiling = GPU_IMAGE_LINEAR;
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == EOPNOTSUPP, "bytes: linear rows are the core's");
}

/* An export that names no layout gets the bound picture's; the core checks the answer. */
static void
case_describe(
	void)
{
	struct i915_nv12_layout layout;
	struct gpu_image_descriptor image;
	struct gpu_image_descriptor before;
	int error;

	/* An optimal picture: Y tiles, its pitch, offset 0, its CbCr offset; the colour bits kept. */
	decoder_picture(&layout, 1920U, 1088U, 0U);
	asked(&image, 1920U, 1088U, 4U << 20);
	image.stride = 1920U;
	image.layout_parameter = (GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT) | GPU_IMAGE_NV12_FULL_RANGE | 5U;
	before = image;
	error = i915_nv12_describe(&layout, &image);
	check(error == 0 && image.tiling == GPU_IMAGE_INTEL_TILE_Y, "describe: optimal is Y tiles");
	check(image.stride == 1920U && image.offset == 0U, "describe: the pitch and offset");
	check((image.layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) == 2088960U / 64U, "describe: the CbCr offset (pitch x 1088)");
	check((image.layout_parameter & ~GPU_IMAGE_NV12_UV_OFFSET_MASK) == ((GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT) | GPU_IMAGE_NV12_FULL_RANGE), "describe: colour space and range kept");
	error = gpu_image_described_check(&before, &image);
	check(error == 0, "describe: the core takes the answer");

	/* A linear picture: linear rows, pitch 64-aligned, CbCr right after the rows. */
	decoder_picture(&layout, 1920U, 1080U, 1U);
	asked(&image, 1920U, 1080U, 4U << 20);
	error = i915_nv12_describe(&layout, &image);
	check(error == 0 && image.tiling == GPU_IMAGE_LINEAR && image.stride == 1920U, "describe: linear is linear rows");
	check((image.layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) == 1920U * 1088U / 64U, "describe: linear CbCr after the macroblock rows");

	/* Another picture than the one bound, or a Y-tiled one off a tile. */
	decoder_picture(&layout, 1920U, 1088U, 0U);
	asked(&image, 1280U, 720U, 4U << 20);
	error = i915_nv12_describe(&layout, &image);
	check(error == EINVAL, "describe: another extent refused");
	layout.offset = 512U;
	asked(&image, 1920U, 1088U, 4U << 20);
	error = i915_nv12_describe(&layout, &image);
	check(error == EINVAL, "describe: Y tiles off a tile refused");

	/* The core refuses an answer that changes more than the layout and the place. */
	asked(&before, 1920U, 1088U, 4U << 20);
	image = before;
	image.tiling = GPU_IMAGE_INTEL_TILE_Y;
	image.width = 1280U;
	error = gpu_image_described_check(&before, &image);
	check(error == EIO, "describe: a changed extent is the backend's fault");
	image = before;
	image.tiling = GPU_IMAGE_INTEL_TILE_Y;
	image.layout_parameter |= GPU_IMAGE_NV12_FULL_RANGE;
	error = gpu_image_described_check(&before, &image);
	check(error == EIO, "describe: changed colour bits are the backend's fault");
	image = before;
	error = gpu_image_described_check(&before, &image);
	check(error == EIO, "describe: no layout named is the backend's fault");
}

/* A described Y-tiled picture goes through the core's export and commit checks. */
static void
case_core_checks(
	void)
{
	struct i915_nv12_layout layout;
	struct gpu_image_descriptor image;
	struct gpu_display_plane_state state;
	uint64_t bytes;
	int device_layout;
	int error;

	/* The decoder's 1080p picture in a 3 MiB allocation, described. */
	decoder_picture(&layout, 1920U, 1088U, 0U);
	asked(&image, 1920U, 1088U, 3133440U);
	error = i915_nv12_describe(&layout, &image);
	check(error == 0, "core: described");

	/* The export's check hands the tiles to the device, which bounds them by the allocation. */
	device_layout = 0;
	error = gpu_image_nv12_check(&image, 3133440U, &device_layout);
	check(error == 0 && device_layout == 1, "core: the export's NV12 check defers to the device");
	error = i915_image_layout_bytes(&image, &bytes);
	check(error == 0 && bytes == 3133440U, "core: the bytes are the executor's image bytes (3133440)");

	/* A commit of the whole picture names the descriptor's stride and offset; another stride is refused. */
	memset(&state, 0, sizeof(state));
	state.width = 1920U;
	state.height = 1080U;
	state.stride = 1920U;
	state.offset = 0U;
	error = gpu_commit_nv12_check(&state, 3133440U, 1, image.layout_parameter, &image);
	check(error == 0, "core: the commit of the Y-tiled plane is taken");
	state.stride = 2048U;
	error = gpu_commit_nv12_check(&state, 3133440U, 1, image.layout_parameter, &image);
	check(error == EINVAL, "core: another stride refused");
}

/* Counts one check and prints a failed one. */
static void
check(
	int passed,
	const char *what)
{
	/* Every check counts toward the summary. */
	checks++;

	/* A failure is printed and counted. */
	if (!passed) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Asks the layouts of a 1920 x 1080 image. */
static void
question(
	struct gpu_image_layouts *request,
	uint32_t format,
	uint32_t uses,
	uint32_t display_id)
{
	/* The question, its answer empty. */
	memset(request, 0, sizeof(*request));
	request->version = GPU_ABI_VERSION;
	request->size = sizeof(*request);
	request->format = format;
	request->width = 1920U;
	request->height = 1080U;
	request->uses = uses;
	request->display_id = display_id;
}

/* Lays an NV12 picture out as the executor does (vk-image.c), bound at offset 0. */
static void
decoder_picture(
	struct i915_nv12_layout *layout,
	uint32_t width,
	uint32_t height,
	uint32_t linear)
{
	uint64_t rows;

	/* Macroblocks, then the pitch and the Y rows of the layout. */
	memset(layout, 0, sizeof(*layout));
	layout->linear = linear;
	layout->width = width;
	layout->height = height;
	rows = i915_image_align(height, I915_IMAGE_VIDEO_MB);
	if (linear) {
		layout->pitch = (uint32_t)i915_image_align(i915_image_align(width, I915_IMAGE_VIDEO_MB), 64U);
	} else {
		layout->pitch = (uint32_t)i915_image_align(i915_image_align(width, I915_IMAGE_VIDEO_MB), I915_IMAGE_TILE_Y_BYTES);
		rows = i915_image_align(rows, I915_IMAGE_TILE_Y_ROWS);
	}
	layout->chroma_offset = (uint64_t)layout->pitch * rows;
}

/* An NV12 export's description as libvulkan asks it: no layout named. */
static void
asked(
	struct gpu_image_descriptor *image,
	uint32_t width,
	uint32_t height,
	uint64_t bytes)
{
	/* The picture and its allocation. */
	memset(image, 0, sizeof(*image));
	image->version = GPU_ABI_VERSION;
	image->size = sizeof(*image);
	image->width = width;
	image->height = height;
	image->format = GPU_PIXEL_NV12;
	image->allocation_bytes = bytes;
	image->usage = 4U;
	image->tiling = 0U;
}
