/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: the browser's display shaders, which read a packed struct
 * gpu_item, draw the pixels of the shaders that read a whole struct
 * gpu_instance (tests/browser-paint-pack/old-display.h).  Random items of
 * every kind, a 64 by 64 cell each, are staged as struct gpu_instance and
 * drawn three times into an image on the host's Vulkan: by the old shaders;
 * packed with paint/instance.h's gpu_item_pack and drawn by the long shaders
 * alone (display, shadow, tile); and with the short ways of the plain
 * rectangles, the glyphs and the images too.  No channel of a pixel may
 * differ by more than 1 from the old one, and the pixels that differ by 1 in
 * a pass may be no more than a ten thousandth of those drawn (the rounding of
 * ties, not a value packed a step off).
 * An image of its own texture, of other sides than the atlas, is among them,
 * and in the short pass an image a rounded clip or an edge between two pixels
 * keeps from the short way is drawn in the pieces paint/instance.h's
 * gpu_image_cut gives, as paint/vulkan.c draws it.  Before drawing, many random
 * rectangles are cut by gpu_round_boxes and gpu_image_cut and each pixel
 * counted: no pixel drawn twice or left out, and none by the short way where a
 * rounded clip's corner is.
 *
 * The composition of layers (paint/layer.c) is compared the same way: each
 * cell a quad of a random mode, clip and place in the picture, with 0, 1, 2 or
 * 8 filter functions, drawn by the shader that loops over its functions
 * (tests/browser-paint-pack/old-composite.h) and by paint's.
 *
 *   PROGRAM [--skew | --dim]
 *
 * --skew moves a corner's radius, a shadow's deviation and the texel a glyph
 * and an image read in the packed items after packing, and the red offset of
 * each filter function paint's composition reads: each comparison must then
 * find pixels that differ by more.  --dim packs every red one 255th
 * less: the pixels that differ by 1 must then be too many.
 */

#include <vulkan/vulkan.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "paint/instance.h"
#include "paint/shaders.h"
#include "browser-paint-pack/old-display.h"
#include "browser-paint-pack/old-composite.h"

/* The side of the target and of the atlas in pixels, and of an item's cell. */
#define TEST_SIDE		2048
#define TEST_CELL		64
#define TEST_COLUMNS		(TEST_SIDE / TEST_CELL)
#define TEST_ITEMS		(TEST_COLUMNS * TEST_COLUMNS)

/* The frames of random items drawn, the passes of each and the bytes of the corners before the instances. */
#define TEST_FRAMES		8
#define TEST_PASSES		3
#define TEST_CORNER_BYTES	(GPU_CORNERS * 4U * sizeof(float))

/* The most pixels of a pass that may differ by 1: a ten thousandth of those drawn. */
#define TEST_ONES_MAX		((long)TEST_FRAMES * TEST_SIDE * TEST_SIDE / 10000)

/* The sides of the texture of an image's own, unlike the atlas's. */
#define TEST_TEXTURE_WIDTH	1536
#define TEST_TEXTURE_HEIGHT	720

/* The random rectangles cut into pieces, and the sides of the target they are cut in. */
#define TEST_CUTS		20000
#define TEST_CUT_WIDTH		320
#define TEST_CUT_HEIGHT		240

/*
 * The composition's push constants and vertex, as paint/layer.c's (16 and 4
 * vectors), the bytes of a uniform block of eight functions of four vectors
 * each, and the frames drawn.
 */
#define TEST_PUSH_BYTES		128U
#define TEST_PUSH_FLOATS	(TEST_PUSH_BYTES / sizeof(float))
#define TEST_VERTEX_FLOATS	16U
#define TEST_BLOCK_FLOATS	128U
#define TEST_BLOCK_BYTES	(TEST_BLOCK_FLOATS * sizeof(float))
#define TEST_COMPOSITE_FRAMES	4
#define TEST_COUNTS		4

/* What the negative controls change in the packed items. */
#define TEST_CHANGE_NONE	0
#define TEST_CHANGE_SKEW	1
#define TEST_CHANGE_DIM		2

/* How a packed item is drawn. */
#define TEST_WAY_DISPLAY	0
#define TEST_WAY_SHADOW		1
#define TEST_WAY_TILE		2
#define TEST_WAY_FLAT		3
#define TEST_WAY_TINT		4
#define TEST_WAY_GLYPH		5
#define TEST_WAY_IMAGE		6
#define TEST_WAYS		7

/* The kinds of random item. */
enum test_category {
	TEST_RECT,
	TEST_FRACTION,
	TEST_PLAIN,
	TEST_GLYPH,
	TEST_GLYPH_CLIPPED,
	TEST_SIDEWAYS,
	TEST_UPWARD,
	TEST_TILE,
	TEST_IMAGE,
	TEST_IMAGE_CLIPPED,
	TEST_MASK,
	TEST_NEAREST,
	TEST_TEXTURE,
	TEST_ROUND,
	TEST_SHARP_SHADOW,
	TEST_SHADOW,
	TEST_CATEGORIES
};

/* Their names, in the same order. */
static const char *const test_names[TEST_CATEGORIES] = {
	"rect+clip", "rect fraction", "plain rect", "glyph", "glyph+clip", "sideways", "upward", "glyph of image",
	"image", "image+clip", "mask", "nearest", "own texture", "rounded", "sharp shadow", "shadow"
};

/* What the test draws with, made once. */
struct harness {
	VkDevice device;
	VkPhysicalDevice physical;
	VkPhysicalDeviceMemoryProperties memory;
	VkQueue queue;
	VkRenderPass pass;
	VkPipelineLayout layout;
	VkDescriptorSet set;
	VkDescriptorSet texture_set;
	VkPipeline old_pipeline;
	VkPipeline pipelines[TEST_WAYS];
	VkImage atlas;
	VkImage texture;
	VkImage target;
	VkFramebuffer framebuffer;
	VkBuffer atlas_buffer;
	VkBuffer read_buffer;
	VkBuffer vertex_buffer;
	void *atlas_map;
	void *read_map;
	void *vertex_map;
	VkCommandBuffer commands;
};

/* What the composition is compared with: its pipelines, the uniform block's set and the quads. */
struct composition {
	VkPipelineLayout layout;
	VkPipeline pipelines[2];
	VkDescriptorSet block_set;
	VkBuffer block_buffer;
	VkBuffer vertex_buffer;
	void *block_map;
	void *vertex_map;
};

/* The state of the random numbers. */
static uint32_t random_state = 1U;

/* The frame's staged items and what each is. */
static struct gpu_instance items[TEST_ITEMS];
static int categories[TEST_ITEMS];

/* The largest difference and the pixels over 1 of each pass and category, and the pixels of each difference. */
static int largest[TEST_PASSES - 1][TEST_CATEGORIES];
static long over[TEST_PASSES - 1][TEST_CATEGORIES];
static long histogram[TEST_PASSES - 1][8];

/* How many items the short pass drew each way, and how many in pieces. */
static long ways[TEST_WAYS];
static long pieced;

/* The numbers of filter functions a composed cell has in mode 1. */
static const int function_counts[TEST_COUNTS] = {0, 1, 2, 8};

/* The frame's push constants of each composed cell, and the cells drawn with each number of functions. */
static float pushes[TEST_ITEMS][TEST_PUSH_FLOATS];
static long counted[TEST_COUNTS];

/* The composition's largest difference and its pixels by difference. */
static int composed_largest;
static long composed_histogram[8];

static void require(VkResult result, const char *what);
static uint32_t random_word(void);
static int random_int(int low, int high);
static float random_float(float low, float high);
static float sixty_fourths(float value);
static void random_radii(float *radius_x, float *radius_y, float width, float height);
static void random_item(int index);
static int item_way(const struct gpu_instance *instance, int brief);
static int check_cuts(void);
static int check_covered(const uint8_t *counts, const float *rect);
static int short_allowed(const struct gpu_instance *instance, int x, int y);
static void draw_item(struct harness *harness, int index, int pass);
static uint32_t memory_type(const struct harness *harness, uint32_t bits, VkMemoryPropertyFlags flags);
static VkBuffer make_buffer(const struct harness *harness, size_t bytes, VkBufferUsageFlags usage, void **map);
static VkImage make_image(const struct harness *harness, uint32_t width, uint32_t height, VkImageUsageFlags usage, VkImageView *view);
static VkShaderModule make_module(const struct harness *harness, const uint32_t *words, size_t size);
static VkPipeline make_pipeline(const struct harness *harness, const uint32_t *vertex, size_t vertex_size, const uint32_t *fragment, size_t fragment_size, int packed, int blend);
static void open_device(struct harness *harness);
static void open_pass(struct harness *harness);
static void open_pipelines(struct harness *harness);
static void open_resources(struct harness *harness);
static void write_picture_set(const struct harness *harness, VkDescriptorSet set, VkSampler sampler, VkImageView view);
static void upload_picture(struct harness *harness, VkImage image, uint32_t width, uint32_t height);
static void image_barrier(VkCommandBuffer commands, VkImage image, VkAccessFlags before, VkAccessFlags after, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags source, VkPipelineStageFlags target);
static VkPipeline composite_pipeline(const struct harness *harness, VkPipelineLayout layout, const uint32_t *fragment, size_t fragment_size);
static void open_composition(struct harness *harness, struct composition *composition);
static void random_cell(struct composition *composition, int index, int change);
static void open_target(struct harness *harness);
static void read_target(struct harness *harness, int pass);
static void draw_composition(struct harness *harness, const struct composition *composition, int pass);
static void submit(struct harness *harness);
static void compare_composition(const struct harness *harness);
static void draw_pass(struct harness *harness, int pass);
static void fill_vertices(struct harness *harness, int change);
static void compare_frame(const struct harness *harness);
static int report(void);

/* Draws the frames and tells whether every pass's pixels are within 1 of the old shaders'. */
int
main(
	int argc,
	char **argv)
{
	static struct harness harness;
	static struct composition composition;
	VkCommandBufferBeginInfo begin;
	VkResult result;
	int frame;
	int index;
	int pass;
	int change;
	int status;

	/* A negative control changes the packed values. */
	change = TEST_CHANGE_NONE;
	if (argc > 1 && strcmp(argv[1], "--skew") == 0)
		change = TEST_CHANGE_SKEW;
	if (argc > 1 && strcmp(argv[1], "--dim") == 0)
		change = TEST_CHANGE_DIM;

	/* The cutting into pieces, on the CPU alone. */
	status = check_cuts();
	if (status != 0)
		return status;

	/* The device and everything drawn with. */
	open_device(&harness);
	open_pass(&harness);
	open_pipelines(&harness);
	open_resources(&harness);
	upload_picture(&harness, harness.atlas, TEST_SIDE, TEST_SIDE);
	upload_picture(&harness, harness.texture, TEST_TEXTURE_WIDTH, TEST_TEXTURE_HEIGHT);
	open_composition(&harness, &composition);

	/* Each frame: random items, drawn three ways and compared. */
	for (frame = 0; frame < TEST_FRAMES; frame++) {
		for (index = 0; index < TEST_ITEMS; index++)
			random_item(index);
		fill_vertices(&harness, change);

		/* The passes of the frame, in one submission. */
		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		result = vkBeginCommandBuffer(harness.commands, &begin);
		require(result, "vkBeginCommandBuffer");
		for (pass = 0; pass < TEST_PASSES; pass++)
			draw_pass(&harness, pass);
		submit(&harness);

		compare_frame(&harness);
	}

	/* Each frame of the composition: random quads, drawn by the two shaders and compared. */
	for (frame = 0; frame < TEST_COMPOSITE_FRAMES; frame++) {
		for (index = 0; index < TEST_ITEMS; index++)
			random_cell(&composition, index, change);

		/* The passes of the frame, in one submission. */
		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		result = vkBeginCommandBuffer(harness.commands, &begin);
		require(result, "vkBeginCommandBuffer");
		for (pass = 0; pass < 2; pass++)
			draw_composition(&harness, &composition, pass);
		submit(&harness);

		compare_composition(&harness);
	}

	/* The verdict. */
	status = report();
	return status;
}

/* Exits with the name of a Vulkan call that failed. */
static void
require(
	VkResult result,
	const char *what)
{
	/* The call's own name and code tell where. */
	if (result != VK_SUCCESS) {
		fprintf(stderr, "%s: %d\n", what, (int)result);
		exit(2);
	}
}

/* Gives the next random word (xorshift). */
static uint32_t
random_word(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state;
}

/* Gives a random whole number from low to high. */
static int
random_int(
	int low,
	int high)
{
	uint32_t word;

	word = random_word();
	return low + (int)(word % (uint32_t)(high - low + 1));
}

/* Gives a random number from low to high. */
static float
random_float(
	float low,
	float high)
{
	uint32_t word;

	word = random_word();
	return low + (high - low) * (float)(word & 0xffffU) / 65535.0f;
}

/* Rounds a value down to a layout unit, a 64th of a pixel. */
static float
sixty_fourths(
	float value)
{
	return floorf(value * 64.0f) / 64.0f;
}

/* Gives the four corners of a box random radii: all alike, elliptical, full or every other one square. */
static void
random_radii(
	float *radius_x,
	float *radius_y,
	float width,
	float height)
{
	float reach;
	float radius;
	int shape;
	int corner;

	shape = random_int(0, 3);
	reach = fminf(width, height) / 2.0f;

	/* Each corner of the four. */
	for (corner = 0; corner < 4; corner++) {
		radius = random_float(0.0f, reach);
		radius_x[corner] = sixty_fourths(radius);
		radius_y[corner] = radius_x[corner];
		if (shape == 1) {
			radius = random_float(0.0f, height / 2.0f);
			radius_y[corner] = sixty_fourths(radius);
			radius = random_float(0.0f, width / 2.0f);
			radius_x[corner] = sixty_fourths(radius);
		}
		if (shape == 2) {
			radius_x[corner] = sixty_fourths(reach);
			radius_y[corner] = radius_x[corner];
		}
		if (shape == 3 && (corner & 1) != 0) {
			radius_x[corner] = 0.0f;
			radius_y[corner] = 0.0f;
		}
	}
}

/* Makes the random item of a cell, as paint/vulkan.c stages one. */
static void
random_item(
	int index)
{
	struct gpu_instance *item;
	float x;
	float y;
	float width;
	float height;
	float value;
	float grow;
	float image_width;
	float image_height;
	int category;
	int left;
	int top;
	int right;
	int bottom;
	int clipped;
	int texel_width;
	int texel_height;
	int texel_x;
	int texel_y;
	int variant;
	int channel;
	int edge;
	int choice;

	item = &items[index];
	memset(item, 0, sizeof(*item));
	category = random_int(0, TEST_CATEGORIES - 1);
	categories[index] = category;

	/* The item's rectangle within its cell, on whole pixels, and its color, opaque a third of the time. */
	x = (float)((index % TEST_COLUMNS) * TEST_CELL + 2);
	y = (float)((index / TEST_COLUMNS) * TEST_CELL + 2);
	left = random_int(0, 20);
	top = random_int(0, 20);
	right = random_int(left + 4, 59);
	bottom = random_int(top + 4, 59);
	item->rect[0] = x + (float)left;
	item->rect[1] = y + (float)top;
	item->rect[2] = x + (float)right;
	item->rect[3] = y + (float)bottom;
	for (channel = 0; channel < 4; channel++) {
		choice = random_int(0, 255);
		item->color[channel] = (float)choice / 255.0f;
	}
	choice = random_int(0, 2);
	if (choice == 0)
		item->color[3] = 1.0f;

	/* The image's size and place in the atlas. */
	width = (float)(right - left);
	height = (float)(bottom - top);
	texel_width = random_int(2, 200);
	texel_height = random_int(2, 200);
	texel_x = random_int(0, TEST_SIDE - 201);
	texel_y = random_int(0, TEST_SIDE - 201);
	clipped = 0;

	/* What the kind adds. */
	switch (category) {
	case TEST_RECT:
		clipped = 1;
		break;
	case TEST_FRACTION:
		for (edge = 0; edge < 4; edge++) {
			value = random_float(0.0f, 1.0f);
			item->rect[edge] += value;
		}
		break;
	case TEST_GLYPH:
	case TEST_GLYPH_CLIPPED:
		if (category == TEST_GLYPH_CLIPPED)
			clipped = 1;
		item->atlas[0] = (float)texel_x;
		item->atlas[1] = (float)texel_y;
		item->atlas[2] = GPU_KIND_GLYPH;
		break;
	case TEST_SIDEWAYS:
	case TEST_UPWARD:
		item->atlas[0] = (float)texel_x;
		item->atlas[1] = (float)texel_y;
		item->atlas[2] = category == TEST_SIDEWAYS ? GPU_KIND_VERTICAL_GLYPH : GPU_KIND_UP_GLYPH;
		choice = random_int(0, 3);
		item->source[0] = item->rect[0] - (float)choice;
		choice = random_int(0, 3);
		item->source[1] = item->rect[1] - (float)choice;
		choice = random_int(64, 80);
		item->source[2] = (float)choice;
		clipped = random_int(0, 1);
		break;
	case TEST_TILE:
		variant = random_int(0, 2);
		item->atlas[0] = (float)texel_x;
		item->atlas[1] = (float)texel_y;
		item->atlas[2] = variant == 0 ? GPU_KIND_GLYPH : (variant == 1 ? GPU_KIND_VERTICAL_GLYPH : GPU_KIND_UP_GLYPH);
		item->atlas[3] = 1.0f;
		if (variant != 0) {
			item->source[0] = item->rect[0];
			item->source[1] = item->rect[1];
			item->source[2] = 70.0f;
		}

		/* The image's place, its tile's top left, and its size with its texels to a pixel. */
		item->shape[0] = (float)texel_x;
		item->shape[1] = (float)texel_y;
		choice = random_int(-3, 9);
		item->shape[2] = item->rect[0] - (float)choice;
		choice = random_int(-3, 9);
		item->shape[3] = item->rect[1] - (float)choice;
		item->texels[0] = (float)texel_width;
		item->texels[1] = (float)texel_height;
		value = random_float(5.0f, 60.0f);
		item->texels[2] = (float)texel_width / value;
		value = random_float(5.0f, 60.0f);
		item->texels[3] = (float)texel_height / value;
		clipped = random_int(0, 1);
		break;
	case TEST_IMAGE:
	case TEST_IMAGE_CLIPPED:
	case TEST_MASK:
	case TEST_NEAREST:
	case TEST_TEXTURE:
		if (category == TEST_IMAGE_CLIPPED)
			clipped = 1;
		if (category == TEST_TEXTURE) {
			texel_x = random_int(0, TEST_TEXTURE_WIDTH - 201);
			texel_y = random_int(0, TEST_TEXTURE_HEIGHT - 201);
			clipped = random_int(0, 1);
		}
		item->atlas[0] = (float)texel_x;
		item->atlas[1] = (float)texel_y;
		item->atlas[2] = GPU_KIND_IMAGE;

		/* The unclipped rectangle's top left, which may be far off, and the texels to a pixel. */
		choice = random_int(0, 1);
		value = (float)random_int(0, 900);
		item->source[0] = item->rect[0] - (float)choice * value;
		choice = random_int(0, 1);
		value = (float)random_int(0, 900);
		item->source[1] = item->rect[1] - (float)choice * value;
		image_width = item->rect[2] - item->source[0] + (float)random_int(0, 9);
		image_height = item->rect[3] - item->source[1] + (float)random_int(0, 9);
		item->source[2] = (float)texel_width / image_width;
		item->source[3] = (float)texel_height / image_height;
		choice = random_int(0, 3);
		if (choice == 0) {
			item->source[2] = 1.0f;
			item->source[3] = 1.0f;
		}
		item->texels[0] = (float)texel_width;
		item->texels[1] = (float)texel_height;
		choice = random_int(0, 1);
		if (choice == 1) {
			item->texels[2] = (float)TEST_SIDE;
			item->texels[3] = (float)TEST_SIDE;
		}
		if (category == TEST_TEXTURE) {
			item->texels[2] = (float)TEST_TEXTURE_WIDTH;
			item->texels[3] = (float)TEST_TEXTURE_HEIGHT;
		}
		if (category == TEST_MASK) {
			item->atlas[3] = 1.0f;
			clipped = random_int(0, 1);
		}
		if (category == TEST_NEAREST) {
			item->shape[0] = 1.0f;
			clipped = random_int(0, 1);
		}
		/* The edges of an image sometimes between two pixels, as a clip's are. */
		if (category == TEST_IMAGE || category == TEST_IMAGE_CLIPPED || category == TEST_TEXTURE) {
			for (edge = 0; edge < 4; edge++) {
				choice = random_int(0, 3);
				if (choice != 0)
					continue;
				value = sixty_fourths(random_float(0.0f, 1.0f));
				item->rect[edge] += edge < 2 ? value : -value;
			}
		}
		break;
	case TEST_ROUND:
		item->atlas[2] = GPU_KIND_ROUND_RECT;
		memcpy(item->shape, item->rect, sizeof(item->shape));
		random_radii(item->source, item->texels, width, height);
		choice = random_int(0, 1);
		if (choice == 1)
			item->rect[0] += 3.0f;
		clipped = random_int(0, 1);
		break;
	case TEST_SHARP_SHADOW:
	case TEST_SHADOW:
		item->atlas[2] = GPU_KIND_SHADOW;
		value = random_float(-4.0f, 9.0f);
		item->shape[0] = item->rect[0] + sixty_fourths(value);
		value = random_float(-4.0f, 9.0f);
		item->shape[1] = item->rect[1] + sixty_fourths(value);
		value = random_float(-4.0f, 9.0f);
		item->shape[2] = item->rect[2] - sixty_fourths(value);
		value = random_float(-4.0f, 9.0f);
		item->shape[3] = item->rect[3] - sixty_fourths(value);
		if (item->shape[2] < item->shape[0] + 4.0f)
			item->shape[2] = item->shape[0] + 4.0f;
		if (item->shape[3] < item->shape[1] + 4.0f)
			item->shape[3] = item->shape[1] + 4.0f;
		random_radii(item->source, item->texels, item->shape[2] - item->shape[0], item->shape[3] - item->shape[1]);

		/* A blurred one's deviation, small most of the time. */
		if (category == TEST_SHADOW) {
			choice = random_int(0, 3);
			value = random_float(0.1f, choice != 0 ? 8.0f : 100.0f);
			item->atlas[0] = sixty_fourths(value);
			if (item->atlas[0] <= 0.0f)
				item->atlas[0] = 1.0f;
		}
		item->atlas[3] = (float)random_int(0, 1);
		clipped = random_int(0, 1);
		break;
	default:
		break;
	}

	/* A rounded clip around the rectangle, its left edge sometimes between pixels, cutting the rectangle as the clip does. */
	if (clipped) {
		value = random_float(0.0f, 3.0f);
		grow = sixty_fourths(value) * (float)random_int(0, 1);
		item->clip[0] = item->rect[0] - grow;
		item->clip[1] = item->rect[1] - grow;
		item->clip[2] = item->rect[2] + grow;
		item->clip[3] = item->rect[3] + grow;
		choice = random_int(0, 3);
		if (choice == 0) {
			item->clip[0] += 0.5f;
			if (item->clip[0] > item->rect[0])
				item->rect[0] = item->clip[0];

			/* A glyph is cut on whole pixels. */
			if (item->atlas[2] == GPU_KIND_GLYPH ||
			    item->atlas[2] == GPU_KIND_VERTICAL_GLYPH ||
			    item->atlas[2] == GPU_KIND_UP_GLYPH)
				item->rect[0] = floorf(item->rect[0]);
		}
		random_radii(item->radius_x, item->radius_y, item->clip[2] - item->clip[0], item->clip[3] - item->clip[1]);
	}
}

/* Tells how a packed item is drawn: by the long shaders, or (brief) the short way of a rectangle, glyph or image too. */
static int
item_way(
	const struct gpu_instance *instance,
	int brief)
{
	int blurred;
	int tiled;
	int glyph;
	int image;
	int whole;

	/* The items with shaders of their own. */
	blurred = gpu_instance_blurred(instance);
	if (blurred)
		return TEST_WAY_SHADOW;
	tiled = gpu_instance_tiled(instance);
	if (tiled)
		return TEST_WAY_TILE;
	if (!brief)
		return TEST_WAY_DISPLAY;

	/* A glyph or an image, as paint/instance.h tells it, whatever the run or the size paint/vulkan.c waits for. */
	glyph = gpu_instance_glyph_plain(instance);
	if (glyph)
		return TEST_WAY_GLYPH;
	image = gpu_instance_image_plain(instance);
	whole = gpu_rect_whole(instance->rect);
	if (image && whole && instance->clip[2] <= instance->clip[0])
		return TEST_WAY_IMAGE;

	/* A plain rectangle on whole pixels, as paint/vulkan.c's short way takes it. */
	if (instance->atlas[2] != GPU_KIND_RECT || instance->clip[2] > instance->clip[0] || !whole)
		return TEST_WAY_DISPLAY;
	if (instance->color[3] < 1.0f)
		return TEST_WAY_TINT;

	/* Succeeded: an opaque plain rectangle. */
	return TEST_WAY_FLAT;
}

/* Draws one item of the frame in a pass, its picture bound, as the pass draws it. */
static void
draw_item(
	struct harness *harness,
	int index,
	int pass)
{
	const struct gpu_instance *item;
	struct gpu_image_pieces pieces;
	VkDescriptorSet set;
	VkRect2D scissor;
	int image;
	int whole;
	int cut;
	int piece;
	int way;

	/* The atlas, or the texture of an image of its own. */
	item = &items[index];
	set = harness->set;
	if (categories[index] == TEST_TEXTURE)
		set = harness->texture_set;
	vkCmdBindDescriptorSets(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, harness->layout, 0U, 1U, &set, 0U, NULL);

	/* The old shader, or the long shader of the second pass. */
	if (pass == 0) {
		vkCmdBindPipeline(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, harness->old_pipeline);
		vkCmdDraw(harness->commands, GPU_CORNERS, 1U, 0U, (uint32_t)index);
		return;
	}

	/* An image kept from the short way, in the pieces paint/vulkan.c draws. */
	cut = 0;
	image = gpu_instance_image_plain(item);
	whole = gpu_rect_whole(item->rect);
	if (pass == 2 && image && (!whole || item->clip[2] > item->clip[0]))
		cut = gpu_image_cut(item, TEST_SIDE, TEST_SIDE, &pieces);
	if (cut) {
		pieced++;
		vkCmdBindPipeline(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, harness->pipelines[TEST_WAY_IMAGE]);
		for (piece = 0; piece < pieces.count; piece++) {
			if (piece == pieces.brief)
				vkCmdBindPipeline(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, harness->pipelines[TEST_WAY_DISPLAY]);
			scissor.offset.x = pieces.boxes[piece][0];
			scissor.offset.y = pieces.boxes[piece][1];
			scissor.extent.width = (uint32_t)(pieces.boxes[piece][2] - pieces.boxes[piece][0]);
			scissor.extent.height = (uint32_t)(pieces.boxes[piece][3] - pieces.boxes[piece][1]);
			vkCmdSetScissor(harness->commands, 0U, 1U, &scissor);
			vkCmdDraw(harness->commands, GPU_CORNERS, 1U, 0U, (uint32_t)index);
		}
		memset(&scissor, 0, sizeof(scissor));
		scissor.extent.width = TEST_SIDE;
		scissor.extent.height = TEST_SIDE;
		vkCmdSetScissor(harness->commands, 0U, 1U, &scissor);
		return;
	}

	/* Each item its way. */
	way = item_way(item, pass == 2);
	if (pass == 2)
		ways[way]++;
	vkCmdBindPipeline(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, harness->pipelines[way]);
	vkCmdDraw(harness->commands, GPU_CORNERS, 1U, 0U, (uint32_t)index);
}

/*
 * Cuts random rectangles, rounded and not, on whole pixels and between them,
 * inside the target and past its edges, by gpu_image_cut and by
 * gpu_round_boxes, and counts each pixel's draws.  Returns 0, or 1 naming the
 * first rectangle cut wrong.
 */
static int
check_cuts(void)
{
	static uint8_t counts[TEST_CUT_WIDTH * TEST_CUT_HEIGHT];
	struct gpu_instance instance;
	struct gpu_image_pieces pieces;
	float boxes[GPU_SPLIT_PIECES][4];
	float cut[4];
	float grow;
	long images;
	long rounds;
	int trial;
	int edge;
	int piece;
	int rounded;
	int fraction;
	int middle;
	int wrong;
	int x;
	int y;

	images = 0;
	rounds = 0;
	for (trial = 0; trial < TEST_CUTS; trial++) {
		/* A rectangle, sometimes with edges between pixels, and around it a rounded clip half the time. */
		memset(&instance, 0, sizeof(instance));
		instance.atlas[2] = GPU_KIND_IMAGE;
		instance.rect[0] = (float)random_int(-60, TEST_CUT_WIDTH - 10);
		instance.rect[1] = (float)random_int(-60, TEST_CUT_HEIGHT - 10);
		instance.rect[2] = instance.rect[0] + (float)random_int(1, 200);
		instance.rect[3] = instance.rect[1] + (float)random_int(1, 200);
		fraction = random_int(0, 1);
		for (edge = 0; edge < 4 && fraction; edge++)
			instance.rect[edge] += sixty_fourths(random_float(0.0f, 1.0f));
		if (instance.rect[2] <= instance.rect[0] || instance.rect[3] <= instance.rect[1])
			continue;
		rounded = random_int(0, 1);
		if (rounded) {
			for (edge = 0; edge < 4; edge++) {
				grow = sixty_fourths(random_float(0.0f, 8.0f)) * (float)random_int(0, 1);
				instance.clip[edge] = instance.rect[edge] + (edge < 2 ? -grow : grow);
			}
			random_radii(instance.radius_x, instance.radius_y, instance.clip[2] - instance.clip[0], instance.clip[3] - instance.clip[1]);
		}

		/* The image's pieces: within the limits, each pixel once, the short way only where allowed. */
		if (gpu_image_cut(&instance, TEST_CUT_WIDTH, TEST_CUT_HEIGHT, &pieces)) {
			images++;
			wrong = pieces.count > GPU_IMAGE_PIECES || pieces.brief > GPU_SPLIT_BANDS || pieces.brief < 1 || pieces.brief > pieces.count;
			memset(counts, 0, sizeof(counts));
			for (piece = 0; piece < pieces.count && !wrong; piece++) {
				for (y = pieces.boxes[piece][1]; y < pieces.boxes[piece][3]; y++) {
					for (x = pieces.boxes[piece][0]; x < pieces.boxes[piece][2]; x++) {
						if (x < 0 || y < 0 || x >= TEST_CUT_WIDTH || y >= TEST_CUT_HEIGHT) {
							wrong = 1;
							continue;
						}
						counts[y * TEST_CUT_WIDTH + x]++;
						if (piece < pieces.brief && !short_allowed(&instance, x, y))
							wrong = 1;
					}
				}
			}
			if (wrong || !check_covered(counts, instance.rect)) {
				printf("rectangle %d is cut wrong: %g %g %g %g\n", trial, instance.rect[0], instance.rect[1], instance.rect[2], instance.rect[3]);
				return 1;
			}
		}

		/* A rounded rectangle's boxes, on whole pixels, each cut to it as paint/vulkan.c stages them. */
		if (!rounded || fraction)
			continue;
		middle = gpu_round_boxes(instance.rect, instance.clip, instance.radius_x, instance.radius_y, boxes);
		if (!middle)
			continue;
		rounds++;
		wrong = 0;
		memset(counts, 0, sizeof(counts));
		for (piece = 0; piece < GPU_SPLIT_PIECES; piece++) {
			cut[0] = fmaxf(fmaxf(boxes[piece][0], instance.rect[0]), 0.0f);
			cut[1] = fmaxf(fmaxf(boxes[piece][1], instance.rect[1]), 0.0f);
			cut[2] = fminf(fminf(boxes[piece][2], instance.rect[2]), (float)TEST_CUT_WIDTH);
			cut[3] = fminf(fminf(boxes[piece][3], instance.rect[3]), (float)TEST_CUT_HEIGHT);
			for (y = (int)cut[1]; y < (int)cut[3]; y++) {
				for (x = (int)cut[0]; x < (int)cut[2]; x++) {
					counts[y * TEST_CUT_WIDTH + x]++;
					if (piece < GPU_SPLIT_BANDS && !short_allowed(&instance, x, y))
						wrong = 1;
				}
			}
		}
		if (wrong || !check_covered(counts, instance.rect)) {
			printf("rounded rectangle %d is cut wrong: %g %g %g %g\n", trial, instance.rect[0], instance.rect[1], instance.rect[2], instance.rect[3]);
			return 1;
		}
	}
	printf("cut into pieces: %ld images, %ld rounded rectangles, no pixel twice or left out\n", images, rounds);
	if (images == 0 || rounds == 0)
		return 1;

	/* Succeeded: every cut right. */
	return 0;
}

/* Whether each pixel of the target the rectangle touches was counted once, and no other. */
static int
check_covered(
	const uint8_t *counts,
	const float *rect)
{
	int touched;
	int x;
	int y;

	for (y = 0; y < TEST_CUT_HEIGHT; y++) {
		for (x = 0; x < TEST_CUT_WIDTH; x++) {
			touched = (float)(x + 1) > rect[0] && (float)x < rect[2] && (float)(y + 1) > rect[1] && (float)y < rect[3];
			if (counts[y * TEST_CUT_WIDTH + x] != touched)
				return 0;
		}
	}

	/* Succeeded: each once. */
	return 1;
}

/*
 * Whether the short way may draw a pixel: covered whole by the rectangle, its
 * center outside every corner's box of the rounded clip (where the long shader
 * would cut it by the curve).
 */
static int
short_allowed(
	const struct gpu_instance *instance,
	int x,
	int y)
{
	float center_x;
	float center_y;
	float radius_x;
	float radius_y;
	int corner;
	int left;
	int top;
	int inside_x;
	int inside_y;

	if ((float)x < instance->rect[0] || (float)(x + 1) > instance->rect[2] ||
	    (float)y < instance->rect[1] || (float)(y + 1) > instance->rect[3])
		return 0;
	if (instance->clip[2] <= instance->clip[0])
		return 1;

	/* The corners clockwise from the top left. */
	center_x = (float)x + 0.5f;
	center_y = (float)y + 0.5f;
	for (corner = 0; corner < 4; corner++) {
		radius_x = instance->radius_x[corner];
		radius_y = instance->radius_y[corner];
		if (radius_x <= 0.0f || radius_y <= 0.0f)
			continue;
		left = corner == 0 || corner == 3;
		top = corner < 2;
		inside_x = left ? center_x < instance->clip[0] + radius_x : center_x >= instance->clip[2] - radius_x;
		inside_y = top ? center_y < instance->clip[1] + radius_y : center_y >= instance->clip[3] - radius_y;
		if (inside_x && inside_y)
			return 0;
	}

	/* Succeeded: clear of every corner. */
	return 1;
}

/* Finds a memory type of the device with the flags, among those the bits allow. */
static uint32_t
memory_type(
	const struct harness *harness,
	uint32_t bits,
	VkMemoryPropertyFlags flags)
{
	uint32_t index;

	for (index = 0; index < harness->memory.memoryTypeCount; index++) {
		if ((bits >> index & 1U) == 0U)
			continue;
		if ((harness->memory.memoryTypes[index].propertyFlags & flags) == flags)
			return index;
	}

	/* No such memory: nothing to draw with. */
	fprintf(stderr, "no memory type\n");
	exit(2);
}

/* Makes a host-visible buffer of a number of bytes and maps it. */
static VkBuffer
make_buffer(
	const struct harness *harness,
	size_t bytes,
	VkBufferUsageFlags usage,
	void **map)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkDeviceMemory memory;
	VkBuffer buffer;
	VkResult result;

	/* The buffer. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = bytes;
	create.usage = usage;
	result = vkCreateBuffer(harness->device, &create, NULL, &buffer);
	require(result, "vkCreateBuffer");

	/* Its memory, mapped for good. */
	vkGetBufferMemoryRequirements(harness->device, buffer, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_type(harness, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	result = vkAllocateMemory(harness->device, &allocate, NULL, &memory);
	require(result, "vkAllocateMemory");
	result = vkBindBufferMemory(harness->device, buffer, memory, 0U);
	require(result, "vkBindBufferMemory");
	result = vkMapMemory(harness->device, memory, 0U, VK_WHOLE_SIZE, 0U, map);
	require(result, "vkMapMemory");

	/* Succeeded: the buffer. */
	return buffer;
}

/* Makes an image of width by height texels with its view. */
static VkImage
make_image(
	const struct harness *harness,
	uint32_t width,
	uint32_t height,
	VkImageUsageFlags usage,
	VkImageView *view)
{
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view_create;
	VkDeviceMemory memory;
	VkImage image;
	VkResult result;

	/* The image. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_B8G8R8A8_UNORM;
	create.extent.width = width;
	create.extent.height = height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = usage;
	result = vkCreateImage(harness->device, &create, NULL, &image);
	require(result, "vkCreateImage");

	/* Its memory. */
	vkGetImageMemoryRequirements(harness->device, image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_type(harness, requirements.memoryTypeBits, 0U);
	result = vkAllocateMemory(harness->device, &allocate, NULL, &memory);
	require(result, "vkAllocateMemory");
	result = vkBindImageMemory(harness->device, image, memory, 0U);
	require(result, "vkBindImageMemory");

	/* Its view. */
	memset(&view_create, 0, sizeof(view_create));
	view_create.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_create.image = image;
	view_create.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_create.format = VK_FORMAT_B8G8R8A8_UNORM;
	view_create.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_create.subresourceRange.levelCount = 1U;
	view_create.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(harness->device, &view_create, NULL, view);
	require(result, "vkCreateImageView");

	/* Succeeded: the image. */
	return image;
}

/* Makes a shader module from SPIR-V words. */
static VkShaderModule
make_module(
	const struct harness *harness,
	const uint32_t *words,
	size_t size)
{
	VkShaderModuleCreateInfo create;
	VkShaderModule module;
	VkResult result;

	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	create.codeSize = size;
	create.pCode = words;
	result = vkCreateShaderModule(harness->device, &create, NULL, &module);
	require(result, "vkCreateShaderModule");

	/* Succeeded: the module. */
	return module;
}

/*
 * Makes a pipeline over the pass: the old shaders' input (a struct
 * gpu_instance, one vec4 for each field) or the packed struct gpu_item's, as
 * paint/vulkan.c declares it, blending premultiplied over the target or not.
 */
static VkPipeline
make_pipeline(
	const struct harness *harness,
	const uint32_t *vertex,
	size_t vertex_size,
	const uint32_t *fragment,
	size_t fragment_size,
	int packed,
	int blend)
{
	static const uint32_t offsets[] = {
		offsetof(struct gpu_item, rect), offsetof(struct gpu_item, paint), offsetof(struct gpu_item, source),
		offsetof(struct gpu_item, texels), offsetof(struct gpu_item, shape), offsetof(struct gpu_item, clip),
		offsetof(struct gpu_item, radius_x), offsetof(struct gpu_item, radius_y)
	};
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[2];
	VkVertexInputAttributeDescription attributes[10];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo viewport_state;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend_state;
	VkPipelineDynamicStateCreateInfo dynamic_state;
	VkDynamicState dynamic;
	VkGraphicsPipelineCreateInfo create;
	VkPipeline pipeline;
	VkResult result;
	uint32_t count;
	uint32_t index;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = make_module(harness, vertex, vertex_size);
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = make_module(harness, fragment, fragment_size);
	stages[1].pName = "main";

	/* The corner per vertex, and the item per instance. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].stride = 4U * (uint32_t)sizeof(float);
	bindings[1].binding = 1U;
	bindings[1].stride = (uint32_t)(packed ? sizeof(struct gpu_item) : sizeof(struct gpu_instance));
	bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
	memset(attributes, 0, sizeof(attributes));
	attributes[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	count = packed ? 9U : 10U;
	for (index = 1U; index < count; index++) {
		attributes[index].location = index;
		attributes[index].binding = 1U;
		attributes[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
		attributes[index].offset = packed ? offsets[index - 1U] : (index - 1U) * 16U;
	}
	if (packed)
		attributes[2].format = VK_FORMAT_R32G32_SFLOAT;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 2U;
	input.pVertexBindingDescriptions = bindings;
	input.vertexAttributeDescriptionCount = count;
	input.pVertexAttributeDescriptions = attributes;

	/* The fixed state: triangles over the whole target. */
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = TEST_SIDE;
	viewport.height = TEST_SIDE;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = TEST_SIDE;
	scissor.extent.height = TEST_SIDE;
	memset(&viewport_state, 0, sizeof(viewport_state));
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1U;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1U;
	viewport_state.pScissors = &scissor;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* Premultiplied over the target, or not blended. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.blendEnable = blend ? VK_TRUE : VK_FALSE;
	attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.colorWriteMask = 15U;
	memset(&blend_state, 0, sizeof(blend_state));
	blend_state.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend_state.attachmentCount = 1U;
	blend_state.pAttachments = &attachment;

	/* The scissor set as each draw asks, as paint/vulkan.c's. */
	dynamic = VK_DYNAMIC_STATE_SCISSOR;
	memset(&dynamic_state, 0, sizeof(dynamic_state));
	dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic_state.dynamicStateCount = 1U;
	dynamic_state.pDynamicStates = &dynamic;

	/* The pipeline. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = 2U;
	create.pStages = stages;
	create.pDynamicState = &dynamic_state;
	create.pVertexInputState = &input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState = &viewport_state;
	create.pRasterizationState = &raster;
	create.pMultisampleState = &multisample;
	create.pColorBlendState = &blend_state;
	create.layout = harness->layout;
	create.renderPass = harness->pass;
	result = vkCreateGraphicsPipelines(harness->device, VK_NULL_HANDLE, 1U, &create, NULL, &pipeline);
	require(result, "vkCreateGraphicsPipelines");

	/* Succeeded: the pipeline. */
	return pipeline;
}

/* Makes the instance, the first device and its queue, and the command buffer. */
static void
open_device(
	struct harness *harness)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_create;
	VkDeviceQueueCreateInfo queue_create;
	VkDeviceCreateInfo device_create;
	VkCommandPoolCreateInfo pool_create;
	VkCommandBufferAllocateInfo allocate;
	VkPhysicalDeviceProperties properties;
	VkInstance instance;
	VkCommandPool pool;
	VkResult result;
	uint32_t count;
	float priority;

	/* The instance. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance_create, 0, sizeof(instance_create));
	instance_create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_create.pApplicationInfo = &application;
	result = vkCreateInstance(&instance_create, NULL, &instance);
	require(result, "vkCreateInstance");

	/* The first device. */
	count = 1U;
	result = vkEnumeratePhysicalDevices(instance, &count, &harness->physical);
	if (count == 0U || (result != VK_SUCCESS && result != VK_INCOMPLETE)) {
		fprintf(stderr, "no Vulkan device\n");
		exit(2);
	}
	vkGetPhysicalDeviceProperties(harness->physical, &properties);
	printf("device %s\n", properties.deviceName);
	vkGetPhysicalDeviceMemoryProperties(harness->physical, &harness->memory);

	/* Its queue. */
	priority = 1.0f;
	memset(&queue_create, 0, sizeof(queue_create));
	queue_create.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_create.queueCount = 1U;
	queue_create.pQueuePriorities = &priority;
	memset(&device_create, 0, sizeof(device_create));
	device_create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_create.queueCreateInfoCount = 1U;
	device_create.pQueueCreateInfos = &queue_create;
	result = vkCreateDevice(harness->physical, &device_create, NULL, &harness->device);
	require(result, "vkCreateDevice");
	vkGetDeviceQueue(harness->device, 0U, 0U, &harness->queue);

	/* The command buffer the frames are recorded into. */
	memset(&pool_create, 0, sizeof(pool_create));
	pool_create.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_create.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	result = vkCreateCommandPool(harness->device, &pool_create, NULL, &pool);
	require(result, "vkCreateCommandPool");
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pool;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(harness->device, &allocate, &harness->commands);
	require(result, "vkAllocateCommandBuffers");
}

/* Makes the render pass and the pipeline layout. */
static void
open_pass(
	struct harness *harness)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkRenderPassCreateInfo pass_create;
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_create;
	VkDescriptorSetLayout set_layout;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout_create;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool_create;
	VkDescriptorPool pool;
	VkDescriptorSetAllocateInfo allocate;
	VkResult result;

	/* One color attachment, cleared, read back after. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_B8G8R8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&pass_create, 0, sizeof(pass_create));
	pass_create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass_create.attachmentCount = 1U;
	pass_create.pAttachments = &attachment;
	pass_create.subpassCount = 1U;
	pass_create.pSubpasses = &subpass;
	result = vkCreateRenderPass(harness->device, &pass_create, NULL, &harness->pass);
	require(result, "vkCreateRenderPass");

	/* The atlas's set and the push constant of the target's size, as paint/vulkan.c's layout. */
	memset(&binding, 0, sizeof(binding));
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_create, 0, sizeof(set_create));
	set_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_create.bindingCount = 1U;
	set_create.pBindings = &binding;
	result = vkCreateDescriptorSetLayout(harness->device, &set_create, NULL, &set_layout);
	require(result, "vkCreateDescriptorSetLayout");
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.size = 4U * sizeof(float);
	memset(&layout_create, 0, sizeof(layout_create));
	layout_create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_create.setLayoutCount = 1U;
	layout_create.pSetLayouts = &set_layout;
	layout_create.pushConstantRangeCount = 1U;
	layout_create.pPushConstantRanges = &push;
	result = vkCreatePipelineLayout(harness->device, &layout_create, NULL, &harness->layout);
	require(result, "vkCreatePipelineLayout");

	/* The set of the atlas. */
	memset(&size, 0, sizeof(size));
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = 2U;
	memset(&pool_create, 0, sizeof(pool_create));
	pool_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_create.maxSets = 2U;
	pool_create.poolSizeCount = 1U;
	pool_create.pPoolSizes = &size;
	result = vkCreateDescriptorPool(harness->device, &pool_create, NULL, &pool);
	require(result, "vkCreateDescriptorPool");
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &set_layout;
	result = vkAllocateDescriptorSets(harness->device, &allocate, &harness->set);
	require(result, "vkAllocateDescriptorSets");
	result = vkAllocateDescriptorSets(harness->device, &allocate, &harness->texture_set);
	require(result, "vkAllocateDescriptorSets");
}

/* Makes the old pipeline and the packed ones, as paint/vulkan.c pairs them. */
static void
open_pipelines(
	struct harness *harness)
{
	harness->old_pipeline = make_pipeline(harness, old_paint_display_vert, sizeof(old_paint_display_vert), old_paint_display_frag, sizeof(old_paint_display_frag), 0, 1);
	harness->pipelines[TEST_WAY_DISPLAY] = make_pipeline(harness, paint_display_vert, sizeof(paint_display_vert), paint_display_frag, sizeof(paint_display_frag), 1, 1);
	harness->pipelines[TEST_WAY_SHADOW] = make_pipeline(harness, paint_display_vert, sizeof(paint_display_vert), paint_shadow_frag, sizeof(paint_shadow_frag), 1, 1);
	harness->pipelines[TEST_WAY_TILE] = make_pipeline(harness, paint_display_vert, sizeof(paint_display_vert), paint_tile_frag, sizeof(paint_tile_frag), 1, 1);
	harness->pipelines[TEST_WAY_FLAT] = make_pipeline(harness, paint_plain_vert, sizeof(paint_plain_vert), paint_flat_frag, sizeof(paint_flat_frag), 1, 0);
	harness->pipelines[TEST_WAY_TINT] = make_pipeline(harness, paint_plain_vert, sizeof(paint_plain_vert), paint_flat_frag, sizeof(paint_flat_frag), 1, 1);
	harness->pipelines[TEST_WAY_GLYPH] = make_pipeline(harness, paint_plain_vert, sizeof(paint_plain_vert), paint_glyph_frag, sizeof(paint_glyph_frag), 1, 1);
	harness->pipelines[TEST_WAY_IMAGE] = make_pipeline(harness, paint_image_vert, sizeof(paint_image_vert), paint_image_frag, sizeof(paint_image_frag), 1, 1);
}

/* Makes the atlas, the texture of an image's own, the target, the buffers and the sampled sets. */
static void
open_resources(
	struct harness *harness)
{
	VkImageView atlas_view;
	VkImageView texture_view;
	VkImageView target_view;
	VkSamplerCreateInfo sampler_create;
	VkSampler sampler;
	VkFramebufferCreateInfo framebuffer_create;
	VkResult result;
	size_t pixels;

	/* The images. */
	harness->atlas = make_image(harness, TEST_SIDE, TEST_SIDE, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &atlas_view);
	harness->texture = make_image(harness, TEST_TEXTURE_WIDTH, TEST_TEXTURE_HEIGHT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &texture_view);
	harness->target = make_image(harness, TEST_SIDE, TEST_SIDE, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &target_view);

	/* The atlas's texels, the passes read back, and the corners with the items. */
	pixels = (size_t)TEST_SIDE * (size_t)TEST_SIDE;
	harness->atlas_buffer = make_buffer(harness, pixels * 4U, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &harness->atlas_map);
	harness->read_buffer = make_buffer(harness, pixels * 4U * TEST_PASSES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &harness->read_map);
	harness->vertex_buffer = make_buffer(harness, TEST_CORNER_BYTES + TEST_ITEMS * (sizeof(struct gpu_instance) + sizeof(struct gpu_item)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &harness->vertex_map);

	/* The bilinear sampler, clamped at the edges, and the sets. */
	memset(&sampler_create, 0, sizeof(sampler_create));
	sampler_create.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_create.magFilter = VK_FILTER_LINEAR;
	sampler_create.minFilter = VK_FILTER_LINEAR;
	sampler_create.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_create.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_create.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	result = vkCreateSampler(harness->device, &sampler_create, NULL, &sampler);
	require(result, "vkCreateSampler");
	write_picture_set(harness, harness->set, sampler, atlas_view);
	write_picture_set(harness, harness->texture_set, sampler, texture_view);

	/* The framebuffer over the target. */
	memset(&framebuffer_create, 0, sizeof(framebuffer_create));
	framebuffer_create.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer_create.renderPass = harness->pass;
	framebuffer_create.attachmentCount = 1U;
	framebuffer_create.pAttachments = &target_view;
	framebuffer_create.width = TEST_SIDE;
	framebuffer_create.height = TEST_SIDE;
	framebuffer_create.layers = 1U;
	result = vkCreateFramebuffer(harness->device, &framebuffer_create, NULL, &harness->framebuffer);
	require(result, "vkCreateFramebuffer");
}

/* Points a set at a picture with the sampler. */
static void
write_picture_set(
	const struct harness *harness,
	VkDescriptorSet set,
	VkSampler sampler,
	VkImageView view)
{
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;

	memset(&image, 0, sizeof(image));
	image.sampler = sampler;
	image.imageView = view;
	image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image;
	vkUpdateDescriptorSets(harness->device, 1U, &write, 0U, NULL);
}

/* Fills an image with random premultiplied texels, through the atlas's buffer. */
static void
upload_picture(
	struct harness *harness,
	VkImage image,
	uint32_t width,
	uint32_t height)
{
	VkCommandBufferBeginInfo begin;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	VkResult result;
	uint32_t *texels;
	uint32_t alpha;
	uint32_t word;
	uint32_t channel;
	size_t at;
	size_t pixels;
	int choice;

	/* Random texels, opaque a quarter of the time, no color above the alpha. */
	texels = harness->atlas_map;
	pixels = (size_t)width * (size_t)height;
	for (at = 0; at < pixels; at++) {
		alpha = random_word() & 255U;
		choice = random_int(0, 3);
		if (choice == 0)
			alpha = 255U;
		word = alpha << 24;
		for (channel = 0; channel < 3U; channel++)
			word |= (random_word() % (alpha + 1U)) << (8U * channel);
		texels[at] = word;
	}

	/* The copy, and the layout the shaders read it in. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	result = vkBeginCommandBuffer(harness->commands, &begin);
	require(result, "vkBeginCommandBuffer");
	image_barrier(harness->commands, image, 0U, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(harness->commands, harness->atlas_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	image_barrier(harness->commands, image, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	result = vkEndCommandBuffer(harness->commands);
	require(result, "vkEndCommandBuffer");

	/* Submits it and waits. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &harness->commands;
	result = vkQueueSubmit(harness->queue, 1U, &submit, VK_NULL_HANDLE);
	require(result, "vkQueueSubmit");
	result = vkQueueWaitIdle(harness->queue);
	require(result, "vkQueueWaitIdle");
}

/* Records a barrier of the color image between two uses. */
static void
image_barrier(
	VkCommandBuffer commands,
	VkImage image,
	VkAccessFlags before,
	VkAccessFlags after,
	VkImageLayout from,
	VkImageLayout to,
	VkPipelineStageFlags source,
	VkPipelineStageFlags target)
{
	VkImageMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = before;
	barrier.dstAccessMask = after;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(commands, source, target, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/* Makes a pipeline of the composition, as paint/layer.c's: composite.vert with a fragment shader, premultiplied over the target. */
static VkPipeline
composite_pipeline(
	const struct harness *harness,
	VkPipelineLayout layout,
	const uint32_t *fragment,
	size_t fragment_size)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attributes[4];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo viewport_state;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend_state;
	VkGraphicsPipelineCreateInfo create;
	VkPipeline pipeline;
	VkResult result;
	uint32_t index;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = make_module(harness, paint_composite_vert, sizeof(paint_composite_vert));
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = make_module(harness, fragment, fragment_size);
	stages[1].pName = "main";

	/* Four vectors a vertex, at locations 0 to 3. */
	memset(&binding, 0, sizeof(binding));
	binding.stride = TEST_VERTEX_FLOATS * (uint32_t)sizeof(float);
	memset(attributes, 0, sizeof(attributes));
	for (index = 0U; index < 4U; index++) {
		attributes[index].location = index;
		attributes[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
		attributes[index].offset = index * 4U * (uint32_t)sizeof(float);
	}
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 4U;
	input.pVertexAttributeDescriptions = attributes;

	/* The fixed state: triangles over the whole target, premultiplied over it. */
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = TEST_SIDE;
	viewport.height = TEST_SIDE;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = TEST_SIDE;
	scissor.extent.height = TEST_SIDE;
	memset(&viewport_state, 0, sizeof(viewport_state));
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1U;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1U;
	viewport_state.pScissors = &scissor;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&attachment, 0, sizeof(attachment));
	attachment.blendEnable = VK_TRUE;
	attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.colorWriteMask = 15U;
	memset(&blend_state, 0, sizeof(blend_state));
	blend_state.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend_state.attachmentCount = 1U;
	blend_state.pAttachments = &attachment;

	/* The pipeline. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = 2U;
	create.pStages = stages;
	create.pVertexInputState = &input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState = &viewport_state;
	create.pRasterizationState = &raster;
	create.pMultisampleState = &multisample;
	create.pColorBlendState = &blend_state;
	create.layout = layout;
	create.renderPass = harness->pass;
	result = vkCreateGraphicsPipelines(harness->device, VK_NULL_HANDLE, 1U, &create, NULL, &pipeline);
	require(result, "vkCreateGraphicsPipelines");

	/* Succeeded: the pipeline. */
	return pipeline;
}

/*
 * Makes the composition's layout (the picture's set, the uniform block's set
 * with a dynamic offset and the push constants), the two pipelines, the block's
 * set and the buffers.  The picture composed is the atlas, and the sets of the
 * picture are of the atlas's layout.
 */
static void
open_composition(
	struct harness *harness,
	struct composition *composition)
{
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_create;
	VkDescriptorSetLayout set_layouts[2];
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout_create;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool_create;
	VkDescriptorPool pool;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo block;
	VkWriteDescriptorSet write;
	VkResult result;

	/* The picture's set layout, as the atlas's. */
	memset(&binding, 0, sizeof(binding));
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_create, 0, sizeof(set_create));
	set_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_create.bindingCount = 1U;
	set_create.pBindings = &binding;
	result = vkCreateDescriptorSetLayout(harness->device, &set_create, NULL, &set_layouts[0]);
	require(result, "vkCreateDescriptorSetLayout");

	/* The uniform block's set layout. */
	binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	result = vkCreateDescriptorSetLayout(harness->device, &set_create, NULL, &set_layouts[1]);
	require(result, "vkCreateDescriptorSetLayout");

	/* The pipeline layout and the two pipelines. */
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.size = TEST_PUSH_BYTES;
	memset(&layout_create, 0, sizeof(layout_create));
	layout_create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_create.setLayoutCount = 2U;
	layout_create.pSetLayouts = set_layouts;
	layout_create.pushConstantRangeCount = 1U;
	layout_create.pPushConstantRanges = &push;
	result = vkCreatePipelineLayout(harness->device, &layout_create, NULL, &composition->layout);
	require(result, "vkCreatePipelineLayout");
	composition->pipelines[0] = composite_pipeline(harness, composition->layout, old_paint_composite_frag, sizeof(old_paint_composite_frag));
	composition->pipelines[1] = composite_pipeline(harness, composition->layout, paint_composite_frag, sizeof(paint_composite_frag));

	/* The blocks of each cell (the old shader's, then paint's), the quads, and the block's set. */
	composition->block_buffer = make_buffer(harness, 2U * TEST_ITEMS * TEST_BLOCK_BYTES, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &composition->block_map);
	composition->vertex_buffer = make_buffer(harness, TEST_ITEMS * GPU_CORNERS * TEST_VERTEX_FLOATS * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &composition->vertex_map);
	memset(&size, 0, sizeof(size));
	size.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	size.descriptorCount = 1U;
	memset(&pool_create, 0, sizeof(pool_create));
	pool_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_create.maxSets = 1U;
	pool_create.poolSizeCount = 1U;
	pool_create.pPoolSizes = &size;
	result = vkCreateDescriptorPool(harness->device, &pool_create, NULL, &pool);
	require(result, "vkCreateDescriptorPool");
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &set_layouts[1];
	result = vkAllocateDescriptorSets(harness->device, &allocate, &composition->block_set);
	require(result, "vkAllocateDescriptorSets");
	memset(&block, 0, sizeof(block));
	block.buffer = composition->block_buffer;
	block.range = TEST_BLOCK_BYTES;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = composition->block_set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	write.pBufferInfo = &block;
	vkUpdateDescriptorSets(harness->device, 1U, &write, 0U, NULL);
}

/*
 * Makes one cell's composition: a quad of a random part of the picture, its
 * rounded clip and straight edges (each half the time), a mode, and in mode 1
 * a number of functions with random rows and factors.  The skew shifts the red
 * offset of the functions paint's shader reads.
 */
static void
random_cell(
	struct composition *composition,
	int index,
	int change)
{
	static const float corners[GPU_CORNERS][2] = {
		{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f},
		{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}
	};
	float *push;
	float *vertex;
	float *block;
	float *shifted;
	float rect[4];
	float part[4];
	float clip[4];
	float radius_x[4];
	float radius_y[4];
	float left;
	float top;
	int mode;
	int count;
	int function;
	int at;
	int corner;

	/* A quad inside the cell at a fraction of a pixel, showing a part of the picture stretched a little. */
	left = (float)(index % TEST_COLUMNS * TEST_CELL);
	top = (float)(index / TEST_COLUMNS * TEST_CELL);
	rect[0] = left + sixty_fourths(random_float(2.0f, 8.0f));
	rect[1] = top + sixty_fourths(random_float(2.0f, 8.0f));
	rect[2] = rect[0] + sixty_fourths(random_float(24.0f, 54.0f));
	rect[3] = rect[1] + sixty_fourths(random_float(24.0f, 54.0f));
	part[0] = random_float(0.0f, (float)TEST_SIDE - 80.0f);
	part[1] = random_float(0.0f, (float)TEST_SIDE - 80.0f);
	part[2] = part[0] + random_float(24.0f, 70.0f);
	part[3] = part[1] + random_float(24.0f, 70.0f);

	/* The rounded clip, or none. */
	memset(clip, 0, sizeof(clip));
	memset(radius_x, 0, sizeof(radius_x));
	memset(radius_y, 0, sizeof(radius_y));
	if (random_int(0, 1) == 0) {
		clip[0] = sixty_fourths(rect[0] + random_float(-2.0f, 6.0f));
		clip[1] = sixty_fourths(rect[1] + random_float(-2.0f, 6.0f));
		clip[2] = sixty_fourths(rect[2] + random_float(-6.0f, 2.0f));
		clip[3] = sixty_fourths(rect[3] + random_float(-6.0f, 2.0f));
		random_radii(radius_x, radius_y, clip[2] - clip[0], clip[3] - clip[1]);
	}

	/* The six vertices. */
	vertex = (float *)composition->vertex_map + (size_t)index * GPU_CORNERS * TEST_VERTEX_FLOATS;
	for (corner = 0; corner < (int)GPU_CORNERS; corner++) {
		vertex[0] = rect[0] + corners[corner][0] * (rect[2] - rect[0]);
		vertex[1] = rect[1] + corners[corner][1] * (rect[3] - rect[1]);
		vertex[2] = (part[0] + corners[corner][0] * (part[2] - part[0])) / (float)TEST_SIDE;
		vertex[3] = (part[1] + corners[corner][1] * (part[3] - part[1])) / (float)TEST_SIDE;
		memcpy(vertex + 4, clip, sizeof(clip));
		memcpy(vertex + 8, radius_x, sizeof(radius_x));
		memcpy(vertex + 12, radius_y, sizeof(radius_y));
		vertex += TEST_VERTEX_FLOATS;
	}

	/* The push constants: the target, the mode, the opacity, a shadow's tint and the number of functions. */
	push = pushes[index];
	memset(push, 0, TEST_PUSH_BYTES);
	mode = random_int(0, 3);
	count = 0;
	if (mode == 1) {
		at = random_int(0, TEST_COUNTS - 1);
		count = function_counts[at];
		counted[at]++;
	}
	push[0] = TEST_SIDE;
	push[1] = TEST_SIDE;
	push[2] = (float)mode;
	push[3] = random_float(0.2f, 1.0f);
	push[4] = random_float(0.0f, 1.0f);
	push[5] = random_float(0.0f, 1.0f);
	push[6] = random_float(0.0f, 1.0f);
	push[7] = random_float(0.0f, 1.0f);
	push[8] = (float)count;

	/* A backdrop's own shape, or the straight edges of the others' clip. */
	if (mode == 3) {
		memcpy(push + 12, rect, sizeof(rect));
		random_radii(push + 16, push + 20, rect[2] - rect[0], rect[3] - rect[1]);
	} else if (random_int(0, 1) == 0) {
		push[24] = sixty_fourths(rect[0] + random_float(0.0f, 8.0f));
		push[25] = sixty_fourths(rect[1] + random_float(0.0f, 8.0f));
		push[26] = sixty_fourths(rect[2] - random_float(0.0f, 8.0f));
		push[27] = sixty_fourths(rect[3] - random_float(0.0f, 8.0f));
	}

	/* The functions: each a row for red, green and blue with its offset, and the alpha's factor. */
	block = (float *)composition->block_map + (size_t)index * TEST_BLOCK_FLOATS;
	for (function = 0; function < 8; function++) {
		for (at = 0; at < 12; at++)
			block[function * 16 + at] = random_float(-0.3f, 0.7f);
		block[function * 16 + 3] = random_float(-0.1f, 0.3f);
		block[function * 16 + 7] = random_float(-0.1f, 0.3f);
		block[function * 16 + 11] = random_float(-0.1f, 0.3f);
		block[function * 16 + 12] = random_float(0.6f, 1.0f);
		block[function * 16 + 13] = 0.0f;
		block[function * 16 + 14] = 0.0f;
		block[function * 16 + 15] = 0.0f;
	}

	/* Paint's shader reads a copy of the block, in the buffer's second half; the skew shifts its red offsets. */
	shifted = block + (size_t)TEST_ITEMS * TEST_BLOCK_FLOATS;
	memcpy(shifted, block, TEST_BLOCK_BYTES);
	if (change == TEST_CHANGE_SKEW) {
		for (function = 0; function < 8; function++)
			shifted[function * 16 + 3] += 0.1f;
	}
}

/* Records the start of a pass over a clear color that the blending shows through. */
static void
open_target(
	struct harness *harness)
{
	VkRenderPassBeginInfo begin;
	VkClearValue clear;

	memset(&clear, 0, sizeof(clear));
	clear.color.float32[0] = 0.8f;
	clear.color.float32[1] = 0.6f;
	clear.color.float32[2] = 0.3f;
	clear.color.float32[3] = 1.0f;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = harness->pass;
	begin.framebuffer = harness->framebuffer;
	begin.renderArea.extent.width = TEST_SIDE;
	begin.renderArea.extent.height = TEST_SIDE;
	begin.clearValueCount = 1U;
	begin.pClearValues = &clear;
	vkCmdBeginRenderPass(harness->commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
}

/* Records the end of a pass and the copy of its pixels into the pass's part of the read buffer. */
static void
read_target(
	struct harness *harness,
	int pass)
{
	VkBufferImageCopy copy;

	vkCmdEndRenderPass(harness->commands);

	/* The pass's pixels into the read buffer. */
	image_barrier(harness->commands, harness->target, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	memset(&copy, 0, sizeof(copy));
	copy.bufferOffset = (VkDeviceSize)pass * TEST_SIDE * TEST_SIDE * 4U;
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = TEST_SIDE;
	copy.imageExtent.height = TEST_SIDE;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(harness->commands, harness->target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, harness->read_buffer, 1U, &copy);
	image_barrier(harness->commands, harness->target, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
}

/* Records one pass of the composed cells and the copy of its pixels: 0 the old shader, 1 paint's. */
static void
draw_composition(
	struct harness *harness,
	const struct composition *composition,
	int pass)
{
	VkDescriptorSet sets[2];
	VkDeviceSize offset;
	uint32_t block;
	int index;

	open_target(harness);

	/* Each cell with its own block and push constants, as paint/layer.c draws a composition. */
	offset = 0U;
	vkCmdBindPipeline(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, composition->pipelines[pass]);
	vkCmdBindVertexBuffers(harness->commands, 0U, 1U, &composition->vertex_buffer, &offset);
	sets[0] = harness->set;
	sets[1] = composition->block_set;
	for (index = 0; index < TEST_ITEMS; index++) {
		block = (uint32_t)((size_t)(index + pass * TEST_ITEMS) * TEST_BLOCK_BYTES);
		vkCmdBindDescriptorSets(harness->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, composition->layout, 0U, 2U, sets, 1U, &block);
		vkCmdPushConstants(harness->commands, composition->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, TEST_PUSH_BYTES, pushes[index]);
		vkCmdDraw(harness->commands, GPU_CORNERS, 1U, (uint32_t)index * GPU_CORNERS, 0U);
	}

	read_target(harness, pass);
}

/* Ends the command buffer, submits it and waits. */
static void
submit(
	struct harness *harness)
{
	VkSubmitInfo submitted;
	VkResult result;

	result = vkEndCommandBuffer(harness->commands);
	require(result, "vkEndCommandBuffer");
	memset(&submitted, 0, sizeof(submitted));
	submitted.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitted.commandBufferCount = 1U;
	submitted.pCommandBuffers = &harness->commands;
	result = vkQueueSubmit(harness->queue, 1U, &submitted, VK_NULL_HANDLE);
	require(result, "vkQueueSubmit");
	result = vkQueueWaitIdle(harness->queue);
	require(result, "vkQueueWaitIdle");
}

/* Records one pass of the frame's items and the copy of its pixels: 0 the old shaders, 1 the packed long ones, 2 with the short way. */
static void
draw_pass(
	struct harness *harness,
	int pass)
{
	VkBuffer buffers[2];
	VkDeviceSize offsets[2];
	VkRect2D scissor;
	float size[4];
	int index;

	open_target(harness);

	/* The corners, and the staged or the packed items. */
	buffers[0] = harness->vertex_buffer;
	buffers[1] = harness->vertex_buffer;
	offsets[0] = 0U;
	offsets[1] = TEST_CORNER_BYTES;
	if (pass != 0)
		offsets[1] += TEST_ITEMS * sizeof(struct gpu_instance);
	vkCmdBindVertexBuffers(harness->commands, 0U, 2U, buffers, offsets);
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = TEST_SIDE;
	scissor.extent.height = TEST_SIDE;
	vkCmdSetScissor(harness->commands, 0U, 1U, &scissor);
	size[0] = TEST_SIDE;
	size[1] = TEST_SIDE;
	size[2] = TEST_SIDE;
	size[3] = 0.0f;
	vkCmdPushConstants(harness->commands, harness->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, sizeof(size), size);

	/* The old shaders draw them item by item too, for an image of its own binds its texture. */
	for (index = 0; index < TEST_ITEMS; index++)
		draw_item(harness, index, pass);
	read_target(harness, pass);
}

/* Writes the corners, the staged items and their packed forms into the vertex buffer; a control then changes the packed ones. */
static void
fill_vertices(
	struct harness *harness,
	int change)
{
	static const float corners[GPU_CORNERS][4] = {
		{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f},
		{1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}
	};
	unsigned char *bytes;
	struct gpu_item *packed;
	float red;
	int blurred;
	int glyph;
	int image;
	int index;

	bytes = harness->vertex_map;
	memcpy(bytes, corners, sizeof(corners));
	memcpy(bytes + TEST_CORNER_BYTES, items, sizeof(items));

	/* The packed forms, by the product's packing. */
	packed = (struct gpu_item *)(void *)(bytes + TEST_CORNER_BYTES + sizeof(items));
	for (index = 0; index < TEST_ITEMS; index++) {
		gpu_item_pack(&packed[index], &items[index]);

		/* Every red one 255th less, which the pixels that differ by 1 show. */
		if (change == TEST_CHANGE_DIM) {
			red = floorf(packed[index].paint[0] / 65536.0f);
			if (red > 0.0f)
				packed[index].paint[0] -= 65536.0f;
		}
		if (change != TEST_CHANGE_SKEW)
			continue;

		/* A radius, a shadow's deviation and a glyph's or an image's place a little off. */
		packed[index].radius_x[0] += 0.75f;
		glyph = gpu_instance_glyph_plain(&items[index]);
		image = gpu_instance_image_plain(&items[index]);
		if (glyph || image)
			packed[index].source[0] += 1.0f;
		blurred = gpu_instance_blurred(&items[index]);
		if (blurred)
			packed[index].paint[1] += 2.0f * 256.0f * 32.0f;
	}
}

/* Compares each packed pass's pixels with the old shaders', channel by channel. */
static void
compare_frame(
	const struct harness *harness)
{
	const uint8_t *old_pixels;
	const uint8_t *new_pixels;
	size_t at;
	size_t pixels;
	int pass;
	int channel;
	int difference;
	int most;
	int cell;
	int category;

	pixels = (size_t)TEST_SIDE * (size_t)TEST_SIDE;
	old_pixels = harness->read_map;
	for (pass = 0; pass < TEST_PASSES - 1; pass++) {
		new_pixels = old_pixels + (size_t)(pass + 1) * pixels * 4U;
		for (at = 0; at < pixels; at++) {
			most = 0;
			for (channel = 0; channel < 4; channel++) {
				difference = abs((int)old_pixels[at * 4U + (size_t)channel] - (int)new_pixels[at * 4U + (size_t)channel]);
				if (difference > most)
					most = difference;
			}

			/* The category of the pixel's cell. */
			cell = (int)(at / TEST_SIDE / TEST_CELL) * TEST_COLUMNS + (int)(at % TEST_SIDE) / TEST_CELL;
			category = categories[cell];
			if (most > largest[pass][category])
				largest[pass][category] = most;
			if (most > 1)
				over[pass][category]++;
			histogram[pass][most > 7 ? 7 : most]++;
		}
	}
}

/* Compares paint's composed pixels with the old shader's, channel by channel. */
static void
compare_composition(
	const struct harness *harness)
{
	const uint8_t *old_pixels;
	const uint8_t *new_pixels;
	size_t at;
	size_t pixels;
	int channel;
	int difference;
	int most;

	pixels = (size_t)TEST_SIDE * (size_t)TEST_SIDE;
	old_pixels = harness->read_map;
	new_pixels = old_pixels + pixels * 4U;
	for (at = 0; at < pixels; at++) {
		most = 0;
		for (channel = 0; channel < 4; channel++) {
			difference = abs((int)old_pixels[at * 4U + (size_t)channel] - (int)new_pixels[at * 4U + (size_t)channel]);
			if (difference > most)
				most = difference;
		}
		if (most > composed_largest)
			composed_largest = most;
		composed_histogram[most > 7 ? 7 : most]++;
	}
}

/* Prints the differences and tells whether every pixel was within 1 and every way and number of functions was drawn. */
static int
report(void)
{
	long beyond;
	int category;
	int pass;
	int difference;
	int way;
	int many;
	int at;
	long composed_beyond;
	long composed_ones_max;

	beyond = 0;
	printf("%-16s %18s %18s\n", "kind", "long: max >1", "short: max >1");
	for (category = 0; category < TEST_CATEGORIES; category++) {
		printf("%-16s %10d %7ld %10d %7ld\n", test_names[category], largest[0][category], over[0][category], largest[1][category], over[1][category]);
		beyond += over[0][category] + over[1][category];
	}
	for (pass = 0; pass < TEST_PASSES - 1; pass++) {
		printf("pass %d pixels by difference 0..7+:", pass + 1);
		for (difference = 0; difference < 8; difference++)
			printf(" %ld", histogram[pass][difference]);
		printf("\n");
	}

	/* Every way must have drawn something, or it was not compared. */
	printf("items by way (display shadow tile flat tint glyph image):");
	for (way = 0; way < TEST_WAYS; way++)
		printf(" %ld", ways[way]);
	printf("\nimages drawn in pieces: %ld\n", pieced);
	if (pieced == 0)
		return 1;
	for (way = 0; way < TEST_WAYS; way++) {
		if (ways[way] == 0) {
			printf("a way drew nothing\n");
			return 1;
		}
	}
	/* The pixels that differ by 1 are a few, from rounding ties; more of them are a value a step off. */
	many = 0;
	for (pass = 0; pass < TEST_PASSES - 1; pass++) {
		if (histogram[pass][1] > TEST_ONES_MAX) {
			printf("pass %d: too many pixels differ by 1: %ld, over %ld\n", pass + 1, histogram[pass][1], TEST_ONES_MAX);
			many = 1;
		}
	}

	/* The composition: every number of functions drawn, and the same limits. */
	composed_beyond = 0;
	printf("composition pixels by difference 0..7+:");
	for (difference = 0; difference < 8; difference++) {
		printf(" %ld", composed_histogram[difference]);
		if (difference > 1)
			composed_beyond += composed_histogram[difference];
	}
	printf("\ncomposition cells by functions (0 1 2 8):");
	for (at = 0; at < TEST_COUNTS; at++) {
		printf(" %ld", counted[at]);
		if (counted[at] == 0)
			many = 1;
	}
	printf("\ncomposition: max %d, %ld pixels differ by more than 1\n", composed_largest, composed_beyond);
	composed_ones_max = (long)TEST_COMPOSITE_FRAMES * TEST_SIDE * TEST_SIDE / 10000;
	if (composed_histogram[1] > composed_ones_max) {
		printf("composition: too many pixels differ by 1: %ld, over %ld\n", composed_histogram[1], composed_ones_max);
		many = 1;
	}
	printf("%ld pixels differ by more than 1\n", beyond);
	if (beyond != 0 || composed_beyond != 0 || many)
		return 1;

	/* Succeeded: the packed shaders draw the old pixels. */
	return 0;
}
