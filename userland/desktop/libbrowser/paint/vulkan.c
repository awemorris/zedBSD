/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU renderer: a display list drawn with one Vulkan pipeline.
 *
 * Every rectangle, glyph and image is one instance of the unit square: its
 * exact rectangle, its color and, for a glyph or an image, its place in the
 * atlas (an image also with where it starts and its texels to a pixel).  The
 * vertex shader stretches the square over the pixels the rectangle touches
 * and the fragment shader weighs each pixel by the CPU renderer's coverage
 * rule, so the blend (straight alpha, over the canvas color the pass clears
 * to) gives the CPU renderer's picture.  A staged instance is packed into
 * the 30 floats the vertex shaders read (paint/instance.h), so that the
 * shaders stay within the 32 words the Raspberry Pi's GPU passes.  A piece
 * of a blurred shadow and a glyph that shows an image have shaders of their
 * own, and a plain rectangle, an upright glyph or an image may take a short
 * one, which does only what it needs.  A large rounded rectangle is staged in
 * pieces, and a large image that a rounded clip cuts is drawn box by box, so
 * that only its corners take the long shader.  The instances are drawn in the
 * list's order, run by run of one pipeline, and Vulkan blends them in that
 * order.  The
 * hole of a video layer is an instance too, drawn by a second pipeline
 * (the same with a blend that keeps the target by one minus the hole's
 * alpha), so the instances around it are drawn in calls of their own.  A
 * turned or filtered group is drawn in a picture of its own, filtered by
 * passes over pictures, and composed over its parent.  So is a group that
 * blends with what is under it, and the stacking context it blends within
 * (drawn over nothing): plus-lighter adds the picture, and another mode reads
 * a copy of the drawing under it (the page's frame is divided there, as for a
 * backdrop; a picture's drawing goes on in another picture).  A backdrop filter of
 * the page divides the frame: the pixels drawn so far are copied out of the
 * target, filtered in pictures and drawn over themselves again.  A group that
 * holds a backdrop filter, and a backdrop that cannot be drawn so (the target
 * cannot be copied out of, or no picture is to be had), are drawn apart by the
 * CPU renderer and staged as an image of the atlas.
 */

#include "paint/gpu.h"
#include "paint/canvas-gpu.h"
#include "paint/damage.h"
#include "paint/diagnose.h"
#include "paint/instance.h"
#include "paint/layer-key.h"
#include "paint/layer.h"
#include "paint/mapping.h"
#include "paint/shared-image.h"
#include "paint/texture.h"
#include "paint/video-gpu.h"
#include "paint/shaders.h"
#include "canvas/canvas-log.h"
#include "vector/vec-rrect.h"

#include "base/os-system.h"
#include "base/stats.h"
#include "gpu/share.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The sides of a group's picture in perspective that the cut at the viewer moved (gpu_stage_layer). */
#define GPU_TRIM_LEFT	1U
#define GPU_TRIM_TOP	2U
#define GPU_TRIM_RIGHT	4U
#define GPU_TRIM_BOTTOM	8U

/* The bytes of textures a frame makes ahead of the screen that draws them. */
#define GPU_PREFETCH_BYTES	((size_t)2U * 1024U * 1024U)

/* The same on a small device (the renderer was opened with the small budget of pictures). */
#define GPU_PREFETCH_BYTES_SMALL	((size_t)512U * 1024U)

/* How long a frame may take on the GPU, in nanoseconds. */
#define GPU_TIMEOUT		10000000000ULL

/*
 * The most times the texels of the images of a frame that does not fit the
 * atlas are halved, the most texels of an image one in the atlas stands for
 * before that, and the grid, in texels of the atlas, that the part of a large
 * image is widened to so that a small scroll finds the part placed before.
 */
#define GPU_COARSE_MAX		6U
#define GPU_STEP_MAX		4096U
#define GPU_PART_GRID		256U

/* The bytes of the corners, which the instance buffer holds before the items. */
#define GPU_CORNER_BYTES	(GPU_CORNERS * 4U * sizeof(float))

/* The fewest instances the instance buffer is made for. */
#define GPU_INSTANCES_MIN	4096U

/* The size of the atlas's table of glyphs when the first glyph arrives. */
#define GPU_SLOTS_MIN		1024U

/* The most instances a backdrop's key names; past it the picture is not kept (the key would cost more than it saves). */
#define GPU_BACKDROP_KEY_INSTANCES	2048U

/* The smallest plain rectangle, in pixels, that starts a run of the short way (a smaller one only joins such a run). */
#define GPU_FLAT_AREA_MIN	1024.0f

/*
 * The most changes of pipeline one run of commands makes between the draws of its ranges; past it the rest is drawn
 * by the long shader, but for the blurred shadows and the glyphs that show an image, which keep their own, and the
 * very large images (GPU_IMAGE_UNCAPPED_AREA_MIN), which keep their short way and their pieces.  A driver
 * may hold a bounded number of draws in one render (PowerVR 512) and go on in another job past it, which stores and
 * loads every tile.
 */
#define GPU_SWITCHES_MAX	128U

/*
 * How an instance is drawn: by the long shader; by the short way of a plain rectangle, without blending or with it,
 * of a glyph or of an image; by the shader of a blurred shadow or of a glyph that shows an image; or not at all (a
 * measuring mode).
 */
#define GPU_WAY_LONG		0
#define GPU_WAY_FLAT		1
#define GPU_WAY_TINT		2
#define GPU_WAY_SHADOW		3
#define GPU_WAY_TILE		4
#define GPU_WAY_GLYPH		5
#define GPU_WAY_IMAGE		6
#define GPU_WAY_SKIP		7
#define GPU_WAY_GRADIENT	8

/* The fewest glyphs one after another that start a run of the short way (fewer are not worth two changes of pipeline). */
#define GPU_GLYPH_RUN_MIN	4U

/*
 * How a pipeline of the items blends: premultiplied over the target, keeping it by one minus the source's alpha
 * only (a video layer's hole clears), or not at all.
 */
#define GPU_BLEND_OVER		0
#define GPU_BLEND_HOLE		1
#define GPU_BLEND_NONE		2

/* The smallest rounded rectangle or image, in pixels, split so that its middle takes the short way. */
#define GPU_SPLIT_AREA_MIN	4096.0f

/*
 * The smallest image, in pixels, that takes its short way, whole or in pieces, whatever the count of changes of
 * pipeline (it gains the most, and few are seen at once).  Smaller ones take it only under GPU_SWITCHES_MAX, so that a
 * page of many does not make many times the draws.
 */
#define GPU_IMAGE_UNCAPPED_AREA_MIN	65536.0f

/*
 * The corners of the unit square (the last two components are unused), read
 * per vertex, while the items are read per instance.
 */
static const float gpu_corners[GPU_CORNERS][4] = {
	{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f},
	{1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}
};

/*
 * One image placed in the atlas: the bitmap's serial (the key) and where
 * its pixels went.
 */
struct paint_gpu_image {
	uint64_t serial;
	uint32_t x;
	uint32_t y;
	/* For a part of an image larger than the atlas: its first texel, its size in the atlas and the image's texels to one of it.  A whole image: its first texel 0, its own size and a step of 0. */
	uint32_t crop_x;
	uint32_t crop_y;
	uint32_t crop_width;
	uint32_t crop_height;
	uint32_t step;
	/* The image's texel past the last one the part stands for, on each axis: no texel from there on is read for it. */
	uint32_t end_x;
	uint32_t end_y;
	/* For a part: whether each of its texels is the mean of the step's texels of the image (0: the one in their middle, for a picture shown by its nearest texels). */
	int mean;
	/*
	 * The lineage of a moving picture (struct img_bitmap), whose next frame may be written over this place (0 for a
	 * picture that does not move), and the last frame (paint_gpu.frame) whose staging drew from it.
	 */
	uint64_t lineage;
	uint64_t used;
};

/*
 * One glyph placed in the atlas: the bitmap it was copied from (the key,
 * which the text system keeps for its life) and where it went.
 */
struct paint_gpu_slot {
	const uint8_t *bitmap;
	uint32_t x;
	uint32_t y;
};

/*
 * The serial given to the picture of a group the CPU drew: the same pixels get the same serial, so that the atlas, or
 * the texture of the picture, keeps it.  key names what the picture was last drawn from (gpu_group_key; 0 when that
 * cannot be said): a group of the same key is not drawn again while the atlas or a texture holds its picture.  The
 * table outlives the atlas's starting over (the texture is not lost with it).
 */
struct paint_gpu_group {
	uint64_t key;
	uint64_t hash;
	int width;
	int height;
	uint64_t serial;
};

/* The most group pictures remembered at once. */
#define GPU_GROUPS_MAX	1024U

/*
 * One level of the staging: the page, or the picture of a group that is open.  Its items are cut by its own clips,
 * its instances end up in the commands it fills (the page's, or the picture's job's), and the items of a picture
 * are moved by shift_x and shift_y (the layout's units) to the picture's coordinates.  range is the first instance
 * not in a command yet, end the index of the item that ends the group, extent the picture's size, and video what
 * the items see of the video layers (a picture has no hole in it).
 */
struct gpu_level {
	struct paint_clips clips;
	struct wb_vector *commands;
	size_t range;
	size_t end;
	layout_unit shift_x;
	layout_unit shift_y;
	VkExtent2D extent;
	struct paint_video_state *video;
	struct paint_gpu_job job;
};

/* A faded group that is drawn as its items: the index of its end, and the opacity each of them is drawn with (1 inside a picture that has the opacity itself). */
struct gpu_fade {
	size_t end;
	float fade;
};

/*
 * What one staging of a frame keeps: the page's level and the levels of the groups drawn as pictures that are
 * open (the last depth of them), and the video state the keys of pictures and the items in them see (the page's
 * pictures without its holes).
 */
struct gpu_stager {
	struct paint_gpu *gpu;
	const struct paint_list *list;
	struct text_system *text;
	const struct paint_scroll *scroll;
	struct gpu_level page;
	struct gpu_level *nested;
	size_t depth;
	struct paint_video_state inner;
	/* The faded groups drawn as their items that are open, the innermost last: the index where each ends, and what its items are faded by. */
	struct gpu_fade fades[PAINT_CLIP_DEPTH];
	size_t fade_count;
};

/*
 * An image of the page in the last frame staged (gpu_replay): the item's
 * index, its instance and the command that draws it from its texture
 * (GPU_REPLAY_NONE: none), its picture's serial and whether it had pixels,
 * whether it is live, what it showed (GPU_REPLAY_*), and the clip it was cut
 * to (for a live one drawn).
 */
struct gpu_replay_image {
	size_t index;
	size_t staged;
	size_t command;
	uint64_t serial;
	int pixels;
	int live;
	int state;
	struct paint_clip clip;
};

/*
 * Where an image is drawn (gpu_image_box): its rectangle in the target's
 * pixels cut to the clip, and the uncut left and top with its texels to a
 * pixel, which the shader finds the texel under a pixel by.
 */
struct gpu_image_box {
	float rect[4];
	float source[4];
};

/* No instance, or no command. */
#define GPU_REPLAY_NONE		((size_t)-1)

/* What a live item showed: one instance of the page, nothing (outside the target or its clips), or something drawn otherwise (inside a group drawn as a picture, or not an image item). */
#define GPU_REPLAY_DRAWN	0
#define GPU_REPLAY_HIDDEN	1
#define GPU_REPLAY_HELD		2

/* What an image item's instance reads (gpu_image_instance): none is made, the atlas, or a texture of its own. */
#define GPU_IMAGE_NONE		0
#define GPU_IMAGE_ATLAS		1
#define GPU_IMAGE_TEXTURE	2

/* What opening a group as a picture asks of the walk over the list (gpu_stage_layer). */
#define GPU_LAYER_OPENED	0
#define GPU_LAYER_DONE		1
#define GPU_LAYER_SKIP		2
#define GPU_LAYER_FLAT		3
#define GPU_LAYER_APART		4

/* What staging a video from the planes of its picture did (gpu_stage_planes). */
#define GPU_PLANES_NONE		0
#define GPU_PLANES_REFUSED	1
#define GPU_PLANES_DONE		2

static VkResult gpu_pass(struct paint_gpu *gpu, VkImageLayout final_layout);
static void gpu_pass_split(struct paint_gpu *gpu, VkImageLayout final_layout);
static size_t gpu_commands_run(struct paint_gpu *gpu, VkCommandBuffer commands, const struct wb_vector *list, size_t first, VkExtent2D extent);
static void gpu_range_draw(struct paint_gpu *gpu, VkCommandBuffer commands, const struct paint_gpu_command *command, unsigned *switches);
static int gpu_range_way(const struct paint_gpu *gpu, size_t index, size_t end, int previous, unsigned switches);
static int gpu_glyph_run(const struct paint_gpu *gpu, size_t index, size_t end);
static int gpu_instance_plain(const struct gpu_instance *instance);
static int gpu_stage_rounded(struct paint_gpu *gpu, const struct gpu_instance *whole, const struct paint_clip *clip);
static VkResult gpu_item_pipeline(struct paint_gpu *gpu, const uint32_t *vertex_code, size_t vertex_size, const uint32_t *fragment_code, size_t fragment_size, int blend, VkPipeline *pipeline);
static VkPipeline gpu_way_pipeline(const struct paint_gpu *gpu, int way);
static int gpu_image_splits(const struct paint_gpu *gpu, size_t index, VkExtent2D extent, unsigned switches, struct gpu_image_pieces *pieces);
static void gpu_split_draw(struct paint_gpu *gpu, VkCommandBuffer commands, size_t index, const struct gpu_image_pieces *pieces, VkExtent2D extent);
static void gpu_box_draw(struct paint_gpu *gpu, VkCommandBuffer commands, size_t index, const int32_t *box, int switched);
static size_t gpu_level_chain(struct paint_gpu *gpu, struct gpu_level *level);
static void gpu_levels_discard(struct gpu_stager *stager);
static int gpu_region(const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, VkExtent2D extent, int *first_x, int *first_y, int *width, int *height);
static int gpu_stage_backdrop(struct gpu_stager *stager, const struct paint_item *item, layout_unit item_scroll, const struct paint_clip *clip, int *outcome);
static int gpu_span_away(const struct paint_list *list, const struct paint_span *span, const struct paint_scroll *scroll, float first, float last);
static VkResult gpu_descriptors(struct paint_gpu *gpu);
static VkResult gpu_atlas(struct paint_gpu *gpu, uint32_t size);
static void gpu_atlas_free(struct paint_gpu *gpu);
static VkResult gpu_atlas_grow(struct paint_gpu *gpu, int *grown, int *lost);
static void gpu_vertices(struct paint_gpu *gpu);
static VkResult gpu_instances(struct paint_gpu *gpu, size_t count);
static void gpu_instances_free(struct paint_gpu *gpu);
static VkResult gpu_pipeline(struct paint_gpu *gpu);
static VkResult gpu_prepare(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video);
static VkResult gpu_stage_frame(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video, const int64_t *counts, int replay, int *status);
static void gpu_stage_counts_restore(const int64_t *counts);
static size_t gpu_canvas_items(const struct paint_list *list);
static int gpu_stage_group(struct paint_gpu *gpu, struct gpu_level *level, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, size_t start, size_t end, VkExtent2D extent, const struct paint_clip *clip, const struct paint_video_state *video, int on_page, int *skipped);
static int gpu_stage_inside(struct gpu_stager *stager, size_t start, size_t end, int *skipped);
static int gpu_stage_picture(struct paint_gpu *gpu, struct gpu_level *level, const struct img_bitmap *image, int x, int y, layout_unit group_scroll, VkExtent2D extent, const struct paint_clip *clip);
static uint64_t gpu_group_hash(const uint32_t *pixels, size_t count);
static uint64_t gpu_group_key(const struct paint_list *list, size_t start, size_t end, const struct paint_scroll *scroll, VkExtent2D extent, const struct paint_clip *clip, struct paint_group_picture *place);
static int gpu_draws_program(void *context, const struct paint_item *group);
static int gpu_group_held(struct paint_gpu *gpu, const struct img_bitmap *image);
static int gpu_group_find(struct paint_gpu *gpu, const struct paint_list *list, size_t start, size_t end, const struct paint_scroll *scroll, VkExtent2D extent, const struct paint_clip *clip, struct paint_group_picture *place, uint64_t *key, uint32_t *unread, struct img_bitmap *image);
static VkResult gpu_commands(struct paint_gpu *gpu);
static void gpu_over_drop(struct paint_gpu *gpu);
static int gpu_over_stage(struct paint_gpu *gpu, VkExtent2D extent);
static void gpu_prefetch_textures(struct paint_gpu *gpu, const struct paint_list *list, const struct paint_scroll *scroll, VkExtent2D extent);
static size_t gpu_stage_cover(const struct paint_list *list, const struct paint_scroll *scroll, VkExtent2D extent);
static int gpu_item_away(const struct paint_item *item, layout_unit item_scroll, unsigned height);
static int gpu_stage(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video);
static int gpu_stage_rect(struct paint_gpu *gpu, const struct paint_item *item, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip);
static int gpu_stage_text(struct paint_gpu *gpu, const struct paint_item *item, struct text_system *text, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip);
static int gpu_stage_fill(struct paint_gpu *gpu, const struct paint_item *item, layout_unit scroll_y, struct gpu_instance *instance);
static int gpu_stage_video(struct paint_gpu *gpu, struct gpu_level *level, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static int gpu_stage_planes(struct paint_gpu *gpu, struct gpu_level *level, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, int *outcome);
static void gpu_turn_quad(const struct paint_video_planes *planes, const struct gpu_image_box *box, struct paint_video_quad *quad);
static int gpu_level_video(struct gpu_level *level, size_t index, size_t quad);
static int gpu_stage_layer(struct gpu_stager *stager, size_t index, size_t end, const struct paint_item *group, layout_unit group_scroll, int *outcome);
static void gpu_jobs_release(struct paint_gpu *gpu);
static void gpu_bind(struct paint_gpu *gpu, VkCommandBuffer commands, VkExtent2D extent);
static int gpu_stage_image(struct paint_gpu *gpu, struct gpu_level *level, const struct paint_item *item, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip);
static int gpu_place(struct paint_gpu *gpu, const struct text_glyph *glyph, int turn, uint32_t *x, uint32_t *y);
static void gpu_place_colored(struct paint_gpu *gpu, const struct text_glyph *glyph, int turn, uint32_t left, uint32_t top, uint32_t width, uint32_t height);
static int gpu_stage_color_glyph(struct paint_gpu *gpu, const struct paint_item *item, const struct text_glyph *glyph, int turned, const int *origin, const int *cut, const struct paint_clip *clip);
static int gpu_place_image(struct paint_gpu *gpu, const struct img_bitmap *image, uint32_t *x, uint32_t *y);
static int gpu_place_part(struct paint_gpu *gpu, const struct img_bitmap *image, const struct paint_gpu_image *part, uint32_t *x, uint32_t *y);
static struct paint_gpu_image *gpu_place_again(struct paint_gpu *gpu, const struct img_bitmap *image, const struct paint_gpu_image *place);
static int gpu_replay(struct paint_gpu *gpu, const struct paint_list *list, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video);
static int gpu_replay_note(struct paint_gpu *gpu, size_t index, const struct paint_item *item, size_t staged, const struct wb_vector *commands, size_t command, const struct paint_clip *clip);
static void gpu_replay_finish(struct paint_gpu *gpu, const struct paint_list *list, const struct paint_scroll *scroll, VkExtent2D extent, const struct paint_video_state *video);
static int gpu_image_instance(struct paint_gpu *gpu, const struct paint_item *item, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip, struct gpu_instance *out, size_t *texture);
static void gpu_image_finish(struct gpu_instance *instance, const struct paint_item *item, const struct paint_clip *clip);
static int gpu_image_box(const struct paint_item *item, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip, int texel_width, int texel_height, struct gpu_image_box *box);
static int gpu_stage_part(struct paint_gpu *gpu, const struct paint_item *item, VkExtent2D extent, struct gpu_instance *instance, uint32_t texel_x, uint32_t texel_y, uint32_t *x, uint32_t *y);
static int gpu_shelf(struct paint_gpu *gpu, uint32_t width, uint32_t height, uint32_t *x, uint32_t *y);
static struct paint_gpu_slot *gpu_slot(struct paint_gpu *gpu, const uint8_t *bitmap);
static int gpu_slots_grow(struct paint_gpu *gpu);
static uint32_t gpu_step(float across, float down);
static uint32_t gpu_texture_step(const struct paint_gpu *gpu, const struct paint_item *item, float across, float down);
static int gpu_image_stepped(const struct paint_gpu *gpu, const struct img_bitmap *image);
static int gpu_ramp_instance(struct paint_gpu *gpu, const struct paint_item *item, layout_unit scroll_y, VkExtent2D extent, const struct paint_clip *clip, struct gpu_instance *out, size_t *texture);
static void gpu_whole_part(const struct paint_gpu *gpu, const struct img_bitmap *image, uint32_t step, struct paint_gpu_image *part);
static uint32_t gpu_middle(uint32_t first, uint32_t step, uint32_t end);
static void gpu_part_range(float texels, uint32_t step, uint32_t atlas_size, float *first, float *last);
static void gpu_image_flat(const struct paint_item *item, VkExtent2D extent, const struct paint_clip *clip, uint32_t texel_x, uint32_t texel_y, struct gpu_instance *instance);
static int gpu_stage_again(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video, const int64_t *counts);
static void gpu_atlas_reset(struct paint_gpu *gpu);
static int gpu_atlas_empty(const struct paint_gpu *gpu);
static void gpu_color(uint32_t color, float *out);
static int gpu_round(struct gpu_instance *instance, const struct paint_clip *clip);
static int gpu_round_take(struct gpu_instance *instance, const struct paint_clip *clip, float depth[PAINT_CLIP_ROUNDS][4], int *given);
static float gpu_round_depth(const float *rect, const struct paint_clip_round *round, int corner);
static void gpu_round_sides(int corner, int *across, int *down);
static float gpu_round_reach(const float *rect, const struct paint_clip_round *round);
static void gpu_record(struct paint_gpu *gpu, VkCommandBuffer commands, VkFramebuffer framebuffer, VkExtent2D extent, uint32_t canvas);
static VkResult gpu_submit_commands(VkDevice device, VkQueue queue, VkCommandBuffer command, VkFence fence, VkSemaphore wait, VkSemaphore signal, int *submitted, const char **operation);
static VkResult offscreen_device(struct paint_offscreen *offscreen);
static VkResult offscreen_image(struct paint_offscreen *offscreen);
static VkResult offscreen_commands(struct paint_offscreen *offscreen);

/*
 * Makes the renderer's objects on a device: the pass for a color format
 * that ends in a layout, the pipeline, the atlas and the buffers, and the
 * pool of the pictures of groups (at most layer_budget bytes of them are
 * kept).  Every pipeline the renderer draws with is made here, so that
 * browser_view_prepare_gpu makes them all before the first frame.  A pool
 * that cannot be made does not fail the renderer: groups are then drawn
 * without pictures.
 */
VkResult
paint_gpu_open(
	struct paint_gpu *gpu,
	VkInstance instance,
	VkPhysicalDevice physical,
	uint32_t family,
	VkDevice device,
	VkFormat format,
	VkImageLayout final_layout,
	size_t layer_budget)
{
	VkResult error;
	int64_t started;

	/* Nothing is owned yet but the device's handles the caller lends. */
	memset(gpu, 0, sizeof(*gpu));
	gpu->instance = instance;
	gpu->physical = physical;
	gpu->family = family;
	gpu->device = device;
	gpu->format = format;
	gpu->final_layout = final_layout;
	vkGetDeviceQueue(device, family, 0U, &gpu->queue);
	wb_vector_init(&gpu->staged, sizeof(struct gpu_instance));
	wb_vector_init(&gpu->commands, sizeof(struct paint_gpu_command));
	wb_vector_init(&gpu->jobs, sizeof(struct paint_gpu_job));
	wb_vector_init(&gpu->images, sizeof(struct paint_gpu_image));
	wb_vector_init(&gpu->groups, sizeof(struct paint_gpu_group));
	wb_vector_init(&gpu->replay_images, sizeof(struct gpu_replay_image));
	wb_vector_init(&gpu->replay_dirty, sizeof(size_t));
	shared_image_open(gpu);

	/* The measuring and checking modes the environment asks for, before the pipelines, one of which only a mode draws with. */
	paint_diagnose_open(gpu);

	/* The pass that draws into the caller's images, and the ones that divide a frame at a backdrop filter (a frame is drawn without them if they cannot be made). */
	error = gpu_pass(gpu, final_layout);
	if (error != VK_SUCCESS)
		return error;
	gpu_pass_split(gpu, final_layout);

	/* The sampler and the set the atlas is bound through. */
	error = gpu_descriptors(gpu);
	if (error != VK_SUCCESS)
		return error;

	/* The atlas. */
	error = gpu_atlas(gpu, PAINT_GPU_ATLAS_SIZE);
	if (error != VK_SUCCESS)
		return error;

	/* Room for a first page's instances. */
	error = gpu_instances(gpu, GPU_INSTANCES_MIN);
	if (error != VK_SUCCESS)
		return error;

	/* The pipeline, and the time it took is counted. */
	started = wb_stats_now_us();
	error = gpu_pipeline(gpu);
	wb_stats_add(WB_STAT_GPU_PIPELINE_US, wb_stats_now_us() - started);
	if (error != VK_SUCCESS)
		return error;

	/* The command buffer and its fence. */
	error = gpu_commands(gpu);
	if (error != VK_SUCCESS)
		return error;

	/* The pictures of groups, with the pipelines that compose and blur them; a pool that failed switched itself off and the frames are drawn without it. */
	(void)layer_pool_open(gpu, layer_budget);

	/* The textures of large images; a pool that failed switched itself off and every image goes to the atlas. */
	(void)texture_pool_open(gpu);

	/* Succeeded: display lists can be drawn. */
	return VK_SUCCESS;
}

/*
 * Makes a frame ready to record: a display list, scrolled up by scroll_y,
 * turned into the instances of a target of an extent, with any new glyph
 * or image copied into the atlas.  The last frame that used the atlas and
 * the instances must have finished on the GPU.
 */
VkResult
paint_gpu_prepare(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	layout_unit scroll_y,
	VkExtent2D extent,
	struct paint_video_state *video)
{
	struct paint_scroll scroll;
	VkResult error;

	/* Every item at the one scroll. */
	memset(&scroll, 0, sizeof(scroll));
	scroll.scroll_y = scroll_y;
	scroll.pin_scroll = scroll_y;
	error = paint_gpu_prepare_at(gpu, list, text, &scroll, extent, video);
	return error;
}

/*
 * Makes a frame ready to record as paint_gpu_prepare does, each item
 * scrolled up as the scroll says (paint_item_scroll).
 */
VkResult
paint_gpu_prepare_at(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video)
{
	VkResult error;
	int64_t started;

	/* The frame is made ready, and the time it took is counted. */
	started = wb_stats_now_us();
	error = gpu_prepare(gpu, list, text, scroll, extent, video);
	wb_stats_add(WB_STAT_GPU_PREPARE_US, wb_stats_now_us() - started);
	return error;
}

/*
 * Says what the frames prepared from now on show over the page, apart from
 * its list: a rectangle from the page's top left (NULL: nothing).  It changes
 * from frame to frame while the list's own instances may be drawn again.
 */
void
paint_gpu_over(
	struct paint_gpu *gpu,
	const struct paint_item *rect)
{
	/* Nothing, or a copy of the rectangle. */
	gpu->over_set = 0;
	if (rect == NULL)
		return;
	gpu->over = *rect;
	gpu->over_set = 1;
}

/* The counters the staging of a frame adds to, put back when the frame is staged again. */
#define GPU_STAGE_COUNTS	10U
static const enum wb_stat gpu_stage_counts[GPU_STAGE_COUNTS] = {
	WB_STAT_GPU_REPLAY_COUNT,
	WB_STAT_GPU_GROUP_COUNT,
	WB_STAT_GPU_GROUP_PIXELS,
	WB_STAT_GPU_GROUP_FLAT_COUNT,
	WB_STAT_GPU_GROUP_DROPPED_COUNT,
	WB_STAT_GPU_GROUP_APART_COUNT,
	WB_STAT_GPU_LAYER_RENDERS_COUNT,
	WB_STAT_GPU_LAYER_HITS_COUNT,
	WB_STAT_GPU_BACKDROP_COUNT,
	WB_STAT_GPU_BACKDROP_HITS_COUNT,
};

/* Makes a frame ready to record (paint_gpu_prepare without the counting). */
static VkResult
gpu_prepare(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video)
{
	int64_t counts[GPU_STAGE_COUNTS];
	uint32_t canvas;
	size_t count;
	size_t attempt;
	size_t limit;
	int status;
	int ready;
	int refused;
	int lowered;
	VkResult error;

	/* What the last frame showed over the page is not a part of the list's instances, which this frame may draw again. */
	gpu_over_drop(gpu);

	/* The last frame has finished: the shared images it held are let go, the pictures over the budget go, and the new frame is counted. */
	shared_image_frame_done(gpu);
	layer_frame_end(gpu);
	layer_frame_begin(gpu);
	canvas_frame_begin(gpu);
	texture_frame_begin(gpu, extent);
	video_gpu_frame_begin(gpu);

	/* The backdrops the last frame staged are the ones a backdrop of this frame may be kept after. */
	memcpy(gpu->backdrop_seen, gpu->backdrop_now, sizeof(gpu->backdrop_now));
	gpu->backdrop_seen_count = gpu->backdrop_now_count;

	/* An atlas that filled up in the last frame, or whose glyphs were forgotten, starts over. */
	if (gpu->full)
		gpu_atlas_reset(gpu);

	/* The counts a staging adds to, as they are before the first. */
	for (count = 0; count < GPU_STAGE_COUNTS; count++)
		counts[count] = wb_stats_get(gpu_stage_counts[count]);
	gpu->dropped = 0U;

	/*
	 * A frame of the list the last frame staged, as it was but for its live pictures, is drawn again; any other is
	 * staged.  A canvas whose record does not fit the canvases' places is refused, which changes what it draws, so
	 * the frame is staged again; each refusal is for good, so no more attempts than canvases are needed.
	 */
	ready = gpu->replay_valid;
	gpu->replay_valid = 0;
	limit = 0U;
	for (attempt = 0U; ; attempt++) {
		error = gpu_stage_frame(gpu, list, text, scroll, extent, video, counts, ready, &status);
		if (error != VK_SUCCESS)
			return error;
		if (status != 0)
			break;
		refused = canvas_jobs_stage(gpu);
		if (refused == 0)
			break;

		/* A bound against a refusal that does not last. */
		if (attempt == 0U)
			limit = gpu_canvas_items(list) + 1U;
		if (attempt >= limit) {
			gpu->operation = "staging the canvases";
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}

		/* The frame is staged again from the start, its pictures and jobs given back. */
		layer_frame_reset(gpu);
		canvas_frame_reset(gpu);
		gpu_stage_counts_restore(counts);
		gpu->dropped = 0U;
		ready = 0;
	}

	/* Staging failed; a frame still full leaves out or flattens what did not fit, and the next frame starts over. */
	if (status != 0) {
		gpu->operation = "staging the display list";
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/*
	 * Pictures drawn without what did not fit the atlas, from halved images, or without a canvas there was no memory
	 * for, are not kept as the pictures of their groups.
	 */
	if (gpu->full || gpu->coarse != 0U || gpu->image_missing)
		layer_frame_discard(gpu);

	/* A staging that used an eighth of the atlas leaves room for four times the texels: the next one has more. */
	lowered = 0;
	if (gpu->coarse != 0U &&
	    !gpu->full &&
	    !gpu->replayed &&
	    gpu->shelf_y + gpu->shelf_height <= gpu->atlas_size / 8U) {
		gpu->coarse--;
		lowered = 1;
	}

	/* The places refused for lack of room are counted. */
	if (gpu->dropped != 0U)
		wb_stats_add(WB_STAT_GPU_ATLAS_DROPPED_COUNT, (int64_t)gpu->dropped);

	/* The images of the screen the page is scrolling to get their textures while this frame has the time. */
	gpu_prefetch_textures(gpu, list, scroll, extent);

	/* What is shown over the page, after all of it. */
	status = gpu_over_stage(gpu, extent);
	if (status != 0) {
		gpu->operation = "staging what is over the page";
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* A buffer large enough for them. */
	if (gpu->staged.count > gpu->instance_capacity) {
		error = gpu_instances(gpu, gpu->staged.count * 2U);
		if (error != VK_SUCCESS)
			return error;
	}

	/* The instances into the buffer. */
	if (gpu->staged.count != 0)
		gpu_vertices(gpu);
	gpu->vertices_current = 1;

	/* The compositions of the frame's pictures. */
	error = layer_stage(gpu);
	if (error != VK_SUCCESS)
		return error;

	/* The images made for the frame leave their first layout. */
	error = paint_gpu_settle(gpu);
	if (error != VK_SUCCESS)
		return error;

	/*
	 * What a frame of the same list may draw again: what this one drew again, or what it staged.  A staging the next
	 * one is to have more texels than is not kept, so that the next frame of the list is staged again.
	 */
	if (gpu->replayed)
		gpu->replay_valid = 1;
	else if (!lowered)
		gpu_replay_finish(gpu, list, scroll, extent, video);

	/* What the measuring modes take note of. */
	if (gpu->diagnose != NULL) {
		canvas = paint_canvas_pixel(list->canvas_color);
		paint_diagnose_frame(gpu, scroll, extent, canvas);
	}

	/* Succeeded: the frame can be recorded. */
	return VK_SUCCESS;
}

/* Takes the instances of what the last frame showed over the page, and the command that draws them, off the frame's. */
static void
gpu_over_drop(
	struct paint_gpu *gpu)
{
	/* The last ones of each. */
	if (gpu->over_staged == 0U)
		return;
	gpu->staged.count -= gpu->over_staged;
	gpu->commands.count--;
	gpu->over_staged = 0U;
}

/*
 * Stages what is shown over the page after the list's instances, with a
 * command of its own.  0, or ENOMEM.
 */
static int
gpu_over_stage(
	struct paint_gpu *gpu,
	VkExtent2D extent)
{
	struct paint_gpu_command command;
	struct paint_clips clips;
	size_t first;
	size_t index;
	int error;

	/* Nothing is. */
	if (!gpu->over_set)
		return 0;

	/* Its instances, inside the target. */
	first = gpu->staged.count;
	paint_clips_init(&clips, (int)extent.width, (int)extent.height);
	error = gpu_stage_rect(gpu, &gpu->over, 0, extent, paint_clips_top(&clips));
	if (error == 0 && gpu->staged.count == first)
		return 0;

	/* A frame drawn again packs only the instances it is told of. */
	if (gpu->replayed) {
		for (index = first; index < gpu->staged.count && error == 0; index++)
			error = wb_vector_push(&gpu->replay_dirty, &index);
	}

	/* The command that draws them. */
	if (error == 0) {
		command.kind = GPU_COMMAND_RANGE;
		command.first = first;
		command.count = gpu->staged.count - first;
		error = wb_vector_push(&gpu->commands, &command);
	}

	/* Without all of it the list's instances stay as they were. */
	if (error != 0) {
		gpu->staged.count = first;
		return error;
	}

	/* Succeeded: the last instances are what is over the page. */
	gpu->over_staged = command.count;
	return 0;
}

/*
 * Stages the frame (or, with replay, draws the last one's again when it may
 * be).  A frame that does not fit the atlas is staged again over an atlas
 * started over, then enlarged, then with its images at fewer texels.  *status
 * is nonzero when the host ran out of memory; counts are the ones a staging
 * adds to, as they were before the frame.
 */
static VkResult
gpu_stage_frame(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video,
	const int64_t *counts,
	int replay,
	int *status)
{
	int fresh;
	int grown;
	int lost;
	VkResult error;

	/* The frame's instances, with any new glyph copied into the atlas. */
	fresh = gpu_atlas_empty(gpu);
	gpu->replayed = 0;
	if (replay)
		gpu->replayed = gpu_replay(gpu, list, scroll, extent, video);
	if (gpu->replayed) {
		*status = 0;
	} else {
		gpu_stage_counts_restore(counts);
		gpu->dropped = 0U;
		*status = gpu_stage(gpu, list, text, scroll, extent, video);
	}

	/* The atlas filled up with earlier frames' glyphs: the frame is staged again from an empty atlas. */
	if (*status == 0 && gpu->full && !fresh)
		*status = gpu_stage_again(gpu, list, text, scroll, extent, video, counts);

	/* The frame alone needs more than the atlas: a larger one, when the device takes it, and the frame is staged again over it. */
	while (*status == 0 && gpu->full) {
		error = gpu_atlas_grow(gpu, &grown, &lost);
		if (error != VK_SUCCESS)
			return error;
		if (!grown && !lost)
			break;
		*status = gpu_stage_again(gpu, list, text, scroll, extent, video, counts);

		/* No larger one was made: what the old one held is staged again, and it is not tried twice in a frame. */
		if (!grown)
			break;
	}

	/*
	 * Still full: the frame's images are staged with half the texels on a side, and half again, until they fit.
	 * A frame of no image (none placed, none refused) is not helped by it.
	 */
	while (*status == 0 &&
	       gpu->full &&
	       gpu->coarse < GPU_COARSE_MAX &&
	       (gpu->images.count != 0 || gpu->image_refused)) {
		gpu->coarse++;
		*status = gpu_stage_again(gpu, list, text, scroll, extent, video, counts);
	}

	/* Succeeded: what staging came to is in *status. */
	return VK_SUCCESS;
}

/*
 * Stages the frame over again from an empty atlas: the pictures and canvas
 * jobs it took are given back and its counts start over from those before the
 * frame.
 */
static int
gpu_stage_again(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video,
	const int64_t *counts)
{
	int status;

	/* Gives back what the last staging took. */
	gpu_atlas_reset(gpu);
	layer_frame_reset(gpu);
	canvas_frame_reset(gpu);
	gpu_stage_counts_restore(counts);
	gpu->dropped = 0U;

	/* Stages the list anew. */
	status = gpu_stage(gpu, list, text, scroll, extent, video);
	if (status != 0)
		return status;

	/* Succeeded: the frame is staged over the empty atlas. */
	return 0;
}

/* Puts back the counts a staging adds to, as they were before the frame. */
static void
gpu_stage_counts_restore(
	const int64_t *counts)
{
	size_t count;

	/* Each of the counts. */
	for (count = 0; count < GPU_STAGE_COUNTS; count++)
		wb_stats_set(gpu_stage_counts[count], counts[count]);
}

/* Counts the items of a list that draw a canvas from its record. */
static size_t
gpu_canvas_items(
	const struct paint_list *list)
{
	const struct paint_item *item;
	size_t index;
	size_t count;

	/* Every item with a record or a frame of one. */
	count = 0U;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->image == NULL)
			continue;
		if (item->image->record == NULL && item->image->drawn == NULL)
			continue;
		count++;
	}
	return count;
}

/*
 * The rectangles of the clips a prefetch walk is inside, in the target's
 * pixels as gpu_stage's clips are (the top is the intersection of them all, a
 * rounded clip taken by the rectangle round it).  Clips nested deeper than the
 * stack are only counted, and what they hold cannot be placed.
 */
struct gpu_prefetch_clips {
	float left[PAINT_CLIP_DEPTH + 1];
	float top[PAINT_CLIP_DEPTH + 1];
	float right[PAINT_CLIP_DEPTH + 1];
	float bottom[PAINT_CLIP_DEPTH + 1];
	int depth;
	int ignored;
};

/*
 * Makes the textures of the images in the screen after the one shown, the way
 * the page scrolls (the last frames' way; down at first), so that they are
 * ready when it gets there.  The screen's images that have textures are marked
 * first, so that the ones made for the rest cannot give them up.  Only the
 * images that are drawn as the page's own are taken: not those in a group
 * drawn as a picture, held by a pin, or drawn again with each frame (a new
 * serial each time), and only those whose rectangle, cut to the clips round
 * it, is in the screen and the target's width.  What a frame makes is held to
 * GPU_PREFETCH_BYTES (GPU_PREFETCH_BYTES_SMALL on a small device), counting
 * what the frame drew and made already (the bytes of a shrunk texture); an image that would pass it waits for
 * a later frame, unless it is the first the frame makes, so that a large image
 * is made too.
 */
static void
gpu_prefetch_textures(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	const struct paint_scroll *scroll,
	VkExtent2D extent)
{
	struct gpu_prefetch_clips clips;
	const struct paint_item *item;
	layout_unit moved;
	layout_unit item_scroll;
	float top;
	float bottom;
	float left;
	float right;
	float first;
	float last;
	float value;
	float across;
	float down;
	float shown_width;
	float shown_height;
	size_t index;
	size_t limit;
	size_t span;
	size_t end;
	uint32_t step;
	int rect[4];
	int pass;

	/*
	 * The way the page is scrolled: the last way when it did not move.  A page that is not the one drawn before, the
	 * top of the page, and a jump of more than a screen (to an anchor, to the top or the end) do not tell the way.
	 */
	if (gpu->prefetch_list != list) {
		gpu->prefetch_list = list;
		gpu->prefetch_up = 0;
	} else if (scroll->scroll_y == 0) {
		gpu->prefetch_up = 0;
	} else {
		moved = scroll->scroll_y - gpu->prefetch_y;
		if (fabsf(layout_to_px(moved)) <= (float)extent.height) {
			if (moved < 0)
				gpu->prefetch_up = 1;
			else if (moved > 0)
				gpu->prefetch_up = 0;
		}
	}
	gpu->prefetch_y = scroll->scroll_y;
	if (gpu->textures == NULL)
		return;

	/* The screen next to the one shown, in the target's pixels (the screen shown is from 0 to the target's height). */
	if (gpu->prefetch_up) {
		top = -(float)extent.height;
		bottom = 0.0f;
	} else {
		top = (float)extent.height;
		bottom = 2.0f * (float)extent.height;
	}
	limit = GPU_PREFETCH_BYTES;
	if (gpu->layers != NULL && gpu->layers->budget <= PAINT_GPU_LAYER_BUDGET_SMALL)
		limit = GPU_PREFETCH_BYTES_SMALL;

	/* The images in the screen in painting order: first the ones that have textures, then the others as far as the frame's bytes go. */
	for (pass = 0; pass < 2; pass++) {
		clips.depth = 0;
		clips.ignored = 0;
		clips.left[0] = -1e30f;
		clips.top[0] = -1e30f;
		clips.right[0] = 1e30f;
		clips.bottom[0] = 1e30f;
		span = 0;
		for (index = 0; index < list->items.count; index++) {
			/* A run of items that draws only above or below the screen looked at holds none of its images (it leaves the clips as it found them). */
			if (list->spans != NULL) {
				while (span < list->span_count && list->spans[span].end <= index)
					span++;
				if (span < list->span_count && list->spans[span].first == index && gpu_span_away(list, &list->spans[span], scroll, top, bottom)) {
					index = list->spans[span].end - 1U;
					continue;
				}
			}
			item = wb_vector_at(&list->items, index);

			/* A group's mask items are not drawn by the GPU. */
			if (item->masking)
				continue;

			/* A group drawn as a picture is left to the frame that draws it (one that changes nothing is only its items). */
			if (item->kind == PAINT_GROUP && paint_group_draws(item)) {
				end = paint_group_end(list, index, list->items.count);
				if (end <= index)
					break;
				index = end;
				continue;
			}

			/* A clip starts: its rectangle, cut to the one around it, on the axes it cuts, at the scroll of its pin. */
			if (item->kind == PAINT_CLIP) {
				if (clips.depth >= PAINT_CLIP_DEPTH) {
					clips.ignored++;
					continue;
				}
				clips.depth++;
				clips.left[clips.depth] = clips.left[clips.depth - 1];
				clips.top[clips.depth] = clips.top[clips.depth - 1];
				clips.right[clips.depth] = clips.right[clips.depth - 1];
				clips.bottom[clips.depth] = clips.bottom[clips.depth - 1];
				item_scroll = paint_item_scroll(scroll, item);
				if ((item->open & PAINT_CLIP_OPEN_X) == 0U) {
					value = layout_to_px(item->x);
					if (value > clips.left[clips.depth])
						clips.left[clips.depth] = value;
					value = layout_to_px(item->x + item->width);
					if (value < clips.right[clips.depth])
						clips.right[clips.depth] = value;
				}
				if ((item->open & PAINT_CLIP_OPEN_Y) == 0U) {
					value = layout_to_px(item->y - item_scroll);
					if (value > clips.top[clips.depth])
						clips.top[clips.depth] = value;
					value = layout_to_px(item->y - item_scroll + item->height);
					if (value < clips.bottom[clips.depth])
						clips.bottom[clips.depth] = value;
				}
				continue;
			}
			if (item->kind == PAINT_UNCLIP) {
				if (clips.ignored > 0)
					clips.ignored--;
				else if (clips.depth > 0)
					clips.depth--;
				continue;
			}
			if (item->kind != PAINT_IMAGE || clips.ignored > 0 || item->pin != 0U || item->image == NULL)
				continue;
			if (item->image->pixels == NULL || item->image->serial != item->image->lineage)
				continue;

			/* The part of the image that the clips leave, in the screen and the target's width: nothing of it, no texture. */
			left = layout_to_px(item->x);
			if (left < clips.left[clips.depth])
				left = clips.left[clips.depth];
			if (left < 0.0f)
				left = 0.0f;
			right = layout_to_px(item->x + item->width);
			if (right > clips.right[clips.depth])
				right = clips.right[clips.depth];
			if (right > (float)extent.width)
				right = (float)extent.width;
			if (right <= left)
				continue;
			first = layout_to_px(item->y - scroll->scroll_y);
			if (first < clips.top[clips.depth])
				first = clips.top[clips.depth];
			if (first < top)
				first = top;
			last = layout_to_px(item->y - scroll->scroll_y + item->height);
			if (last > clips.bottom[clips.depth])
				last = clips.bottom[clips.depth];
			if (last > bottom)
				last = bottom;
			if (last <= first)
				continue;

			/* The first pass keeps the textures the images have. */
			if (pass == 0) {
				texture_touch(gpu, item->image);
				continue;
			}

			/* The second makes the others, of the texels the item shows at its size. */
			rect[0] = 0;
			rect[1] = 0;
			rect[2] = item->image->width;
			rect[3] = item->image->height;
			if (paint_item_texels(item)) {
				rect[0] = item->texel_x;
				rect[1] = item->texel_y;
				rect[2] = item->texel_x + item->texel_width;
				rect[3] = item->texel_y + item->texel_height;
			}
			shown_width = floorf(layout_to_px(item->x + item->width) + 0.5f) - floorf(layout_to_px(item->x) + 0.5f);
			shown_height = floorf(layout_to_px(item->y - scroll->scroll_y + item->height) + 0.5f) - floorf(layout_to_px(item->y - scroll->scroll_y) + 0.5f);
			across = shown_width > 0.0f ? (float)(rect[2] - rect[0]) / shown_width : 0.0f;
			down = shown_height > 0.0f ? (float)(rect[3] - rect[1]) / shown_height : 0.0f;
			step = gpu_texture_step(gpu, item, across, down);
			texture_prefetch(gpu, item->image, rect, step, limit);
		}
	}
}

/*
 * Moves the atlas, the textures, the canvases' places and the videos' planes that were made since the last frame out of the
 * layout they were made in (the host wrote them in it; the transition keeps what was written), in one
 * submission that it waits for, so no frame's record depends on a report of whether it was submitted.
 */
VkResult
paint_gpu_settle(
	struct paint_gpu *gpu)
{
	VkImageMemoryBarrier barriers[TEXTURE_BARRIERS];
	VkImage images[PAINT_GPU_TEXTURES_MAX + 4U + 2U * PAINT_GPU_VIDEOS_MAX];
	VkCommandBufferBeginInfo begin;
	VkResult error;
	size_t first;
	size_t count;
	size_t group;
	size_t index;
	int incoming;
	int submitted;

	/* The images that are still in their first layout, and the shared images that hold a new picture. */
	count = 0;
	if (gpu->atlas_fresh && gpu->atlas != VK_NULL_HANDLE)
		images[count++] = gpu->atlas;
	count += texture_fresh(gpu, images + count, PAINT_GPU_TEXTURES_MAX);
	count += canvas_fresh(gpu, images + count, 3U);
	count += video_gpu_fresh(gpu, images + count, 2U * PAINT_GPU_VIDEOS_MAX);
	incoming = shared_image_pending(gpu);
	if (count == 0 && !incoming)
		return VK_SUCCESS;

	/* The renderer's own command buffer, started over. */
	gpu->operation = "vkResetCommandBuffer";
	error = vkResetCommandBuffer(gpu->command, 0U);
	if (error != VK_SUCCESS)
		return error;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	gpu->operation = "vkBeginCommandBuffer";
	error = vkBeginCommandBuffer(gpu->command, &begin);
	if (error != VK_SUCCESS)
		return error;

	/* A barrier for each image, in groups. */
	for (first = 0; first < count; first += TEXTURE_BARRIERS) {
		group = count - first;
		if (group > TEXTURE_BARRIERS)
			group = TEXTURE_BARRIERS;
		for (index = 0; index < group; index++) {
			memset(&barriers[index], 0, sizeof(barriers[index]));
			barriers[index].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barriers[index].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
			barriers[index].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barriers[index].oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
			barriers[index].newLayout = VK_IMAGE_LAYOUT_GENERAL;
			barriers[index].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[index].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[index].image = images[first + index];
			barriers[index].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barriers[index].subresourceRange.levelCount = 1U;
			barriers[index].subresourceRange.layerCount = 1U;
		}
		vkCmdPipelineBarrier(gpu->command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, (uint32_t)group, barriers);
	}

	/* The new pictures of shared images are taken from their drawers. */
	shared_image_record(gpu, gpu->command);
	gpu->operation = "vkEndCommandBuffer";
	error = vkEndCommandBuffer(gpu->command);
	if (error != VK_SUCCESS)
		return error;

	/* Submits it and waits for it. */
	error = gpu_submit_commands(gpu->device, gpu->queue, gpu->command, gpu->fence, VK_NULL_HANDLE, VK_NULL_HANDLE, &submitted, &gpu->operation);

	/* A submitted transition ran in the order of the submissions, even when the wait failed. */
	if (submitted) {
		gpu->atlas_fresh = 0;
		texture_settled(gpu);
		canvas_settled(gpu);
		video_gpu_settled(gpu);
		shared_image_settled(gpu);
	}
	return error;
}

/*
 * Records the frame paint_gpu_prepare made ready into a command buffer
 * the caller began, drawing into a framebuffer of the renderer's pass over
 * the list's canvas color; the caller submits it.
 */
void
paint_gpu_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct paint_list *list,
	VkFramebuffer framebuffer,
	VkExtent2D extent)
{
	struct paint_check_target target;
	VkFramebuffer check;
	uint32_t canvas;
	int64_t started;
	int checked;

	/* The pass over the canvas color, with the frame's instances. */
	started = wb_stats_now_us();
	canvas = paint_canvas_pixel(list->canvas_color);
	gpu_record(gpu, commands, framebuffer, extent, canvas);

	/* The check draws the frame again, into an image of its own, to be compared once it has finished (it compares whole images, so not a page below other rows). */
	checked = 0;
	if (gpu->origin_y == 0U)
		checked = paint_check_begin(gpu, commands, extent, &target, &check);
	if (checked) {
		gpu_record(gpu, commands, check, extent, canvas);
		paint_check_end(gpu, commands, extent, &target);
	}

	/* The measuring modes write the frame's counters once it is recorded. */
	paint_diagnose_recorded(gpu, extent);

	/* The frame, with the items it drew, is counted. */
	wb_stats_add(WB_STAT_GPU_RECORD_US, wb_stats_now_us() - started);
	wb_stats_add(WB_STAT_GPU_FRAMES_COUNT, 1);
	wb_stats_set(WB_STAT_GPU_ITEMS_COUNT, (int64_t)gpu->staged.count);
	wb_stats_set(WB_STAT_GPU_VERTEX_BYTES, (int64_t)(gpu->staged.count * sizeof(struct gpu_item)));
}

/*
 * Draws a display list, scrolled up by scroll_y, into a framebuffer of an
 * extent made for the renderer's pass, and waits for it to finish.  video
 * (or NULL) says which video layers have a picture and takes the holes
 * made for them (see paint_video_state).
 *
 * wait (or VK_NULL_HANDLE) is waited for before drawing and signal (or
 * VK_NULL_HANDLE) is signalled after, as a swapchain's acquire and present
 * need.
 */
VkResult
paint_gpu_draw(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	layout_unit scroll_y,
	VkFramebuffer framebuffer,
	VkExtent2D extent,
	VkSemaphore wait,
	VkSemaphore signal,
	struct paint_video_state *video)
{
	VkCommandBufferBeginInfo begin;
	VkResult error;
	int submitted;

	/* The frame's instances and atlas. */
	error = paint_gpu_prepare(gpu, list, text, scroll_y, extent, video);
	if (error != VK_SUCCESS)
		return error;

	/* The renderer's own command buffer, started over for one submission. */
	gpu->operation = "vkResetCommandBuffer";
	error = vkResetCommandBuffer(gpu->command, 0U);
	if (error != VK_SUCCESS)
		return error;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	gpu->operation = "vkBeginCommandBuffer";
	error = vkBeginCommandBuffer(gpu->command, &begin);
	if (error != VK_SUCCESS)
		return error;

	/* Records the frame into it. */
	paint_gpu_record(gpu, gpu->command, list, framebuffer, extent);
	gpu->operation = "vkEndCommandBuffer";
	error = vkEndCommandBuffer(gpu->command);
	if (error != VK_SUCCESS)
		return error;

	/* Submits it and waits for it. */
	error = gpu_submit_commands(gpu->device, gpu->queue, gpu->command, gpu->fence, wait, signal, &submitted, &gpu->operation);

	/* A submitted frame ran, even when the wait failed: the pictures it reserved are drawn (a frame that failed before its submission leaves them reserved, which the next frame's start gives up). */
	if (submitted)
		paint_gpu_frame_done(gpu, 1);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the framebuffer holds the page. */
	return VK_SUCCESS;
}

/*
 * Forgets the glyphs placed in the atlas (the text system they came from
 * was closed, and its bitmaps' memory may be used again): the atlas starts
 * over at the next frame, and the pictures of groups that hold glyphs go.
 */
void
paint_gpu_forget_glyphs(
	struct paint_gpu *gpu)
{
	/* The next frame resets the atlas before it stages anything. */
	gpu->full = 1;

	/* What did not fit before says nothing about what comes: the images start at a texel a pixel again. */
	gpu->coarse = 0U;

	/* The pictures drawn with the faces that changed are given up at the end of the frame that may still read them, and those the CPU drew are drawn again. */
	layer_forget_text(gpu);
	wb_vector_clear(&gpu->groups);
}

/*
 * Tells the renderer how the frame it staged last ended: submitted (1), the
 * pictures of groups it drew are kept; not submitted (0: the frame failed or
 * was not drawn), the pictures hold nothing.  A caller that does not know
 * (PAINT_GPU_UNREPORTED) is taken not to have drawn the pictures.
 */
void
paint_gpu_frame_done(
	struct paint_gpu *gpu,
	int submitted)
{
	layer_frame_done(gpu, submitted > 0);
	canvas_frame_done(gpu, submitted);
	shared_image_frame_done(gpu);
	paint_diagnose_submitted(gpu, submitted);
}

/*
 * Tells whether an instance is a plain opaque rectangle: a rectangle (not
 * rounded, not a shadow) of an opaque color, with no rounded clip, on whole
 * pixels.  Every pixel its quad touches is then covered whole, so that a
 * shader that writes its color without blending draws the same picture.
 */
int
paint_instance_flat(
	const struct gpu_instance *instance)
{
	int plain;

	/* An opaque color. */
	if (instance->color[3] < 1.0f)
		return 0;

	/* Of a plain rectangle. */
	plain = gpu_instance_plain(instance);
	if (!plain)
		return 0;

	/* Succeeded: a plain opaque rectangle. */
	return 1;
}

/*
 * Gives up every picture of groups the renderer kept (the page changed): they
 * go at the end of the frame that may still read them.
 */
void
paint_gpu_forget_layers(
	struct paint_gpu *gpu)
{
	layer_forget_all(gpu);
	wb_vector_clear(&gpu->groups);
}

/*
 * Tells how many url() programs the frame staged last left out for lack of
 * room on the GPU and of budget on the CPU: a later drawing of the same frame
 * may draw them.
 */
size_t
paint_gpu_filters_left(
	const struct paint_gpu *gpu)
{
	return gpu->filters_left;
}

/*
 * Releases the renderer's objects (not the device, which is the caller's).
 */
void
paint_gpu_close(
	struct paint_gpu *gpu)
{
	/* The device's objects, once nothing runs. */
	if (gpu->device != VK_NULL_HANDLE) {
		(void)vkDeviceWaitIdle(gpu->device);
		paint_diagnose_close(gpu);
		gpu_instances_free(gpu);

		/* The pictures of groups and their objects. */
		layer_pool_close(gpu);

		/* The shared images the last frame held, let go once nothing reads them. */
		shared_image_close(gpu);

		/* The videos' planes, while the textures' table is there. */
		video_gpu_close(gpu);

		/* The textures of large images. */
		texture_pool_close(gpu);

		/* The canvases' pictures' objects (the textures' table held their entries). */
		canvas_pool_close(gpu);

		/* The drawing objects. */
		if (gpu->pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->pipeline, NULL);
		if (gpu->hole_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->hole_pipeline, NULL);
		if (gpu->flat_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->flat_pipeline, NULL);
		if (gpu->tint_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->tint_pipeline, NULL);
		if (gpu->glyph_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->glyph_pipeline, NULL);
		if (gpu->image_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->image_pipeline, NULL);
		if (gpu->shadow_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->shadow_pipeline, NULL);
		if (gpu->tile_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->tile_pipeline, NULL);
		if (gpu->gradient_pipeline != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, gpu->gradient_pipeline, NULL);
		if (gpu->layout != VK_NULL_HANDLE)
			vkDestroyPipelineLayout(gpu->device, gpu->layout, NULL);
		if (gpu->descriptor_pool != VK_NULL_HANDLE)
			vkDestroyDescriptorPool(gpu->device, gpu->descriptor_pool, NULL);
		if (gpu->set_layout != VK_NULL_HANDLE)
			vkDestroyDescriptorSetLayout(gpu->device, gpu->set_layout, NULL);
		if (gpu->sampler != VK_NULL_HANDLE)
			vkDestroySampler(gpu->device, gpu->sampler, NULL);
		if (gpu->split_first != VK_NULL_HANDLE)
			vkDestroyRenderPass(gpu->device, gpu->split_first, NULL);
		if (gpu->split_middle != VK_NULL_HANDLE)
			vkDestroyRenderPass(gpu->device, gpu->split_middle, NULL);
		if (gpu->split_last != VK_NULL_HANDLE)
			vkDestroyRenderPass(gpu->device, gpu->split_last, NULL);
		if (gpu->pass != VK_NULL_HANDLE)
			vkDestroyRenderPass(gpu->device, gpu->pass, NULL);

		/* The atlas. */
		gpu_atlas_free(gpu);

		/* The commands and the fence. */
		if (gpu->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(gpu->device, gpu->pool, NULL);
		if (gpu->fence != VK_NULL_HANDLE)
			vkDestroyFence(gpu->device, gpu->fence, NULL);
	}

	/* The host's tables. */
	wb_vector_release(&gpu->staged);
	gpu_jobs_release(gpu);
	wb_vector_release(&gpu->commands);
	wb_vector_release(&gpu->jobs);
	free(gpu->levels);
	wb_vector_release(&gpu->images);
	wb_vector_release(&gpu->groups);
	wb_vector_release(&gpu->replay_images);
	wb_vector_release(&gpu->replay_dirty);
	paint_budget_release(&gpu->budget);
	free(gpu->slots);
	memset(gpu, 0, sizeof(*gpu));
}

/*
 * Makes a device and an image of the renderer's own, width by height, for
 * drawing without a window: the caller draws into the image (in the
 * transfer source layout when it is done) and reads it back.
 *
 * On failure offscreen->operation names the Vulkan call that failed, and
 * paint_offscreen_close releases what was made.
 */
VkResult
paint_offscreen_open(
	struct paint_offscreen *offscreen,
	uint32_t width,
	uint32_t height)
{
	VkResult error;

	/* Nothing is owned yet. */
	memset(offscreen, 0, sizeof(*offscreen));
	offscreen->format = VK_FORMAT_B8G8R8A8_UNORM;
	offscreen->extent.width = width;
	offscreen->extent.height = height;

	/* The instance, the device and its queue. */
	error = offscreen_device(offscreen);
	if (error != VK_SUCCESS)
		return error;

	/* The image with its memory and its view. */
	error = offscreen_image(offscreen);
	if (error != VK_SUCCESS)
		return error;

	/* The command buffer and the fence of the read back. */
	error = offscreen_commands(offscreen);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the image can be drawn into. */
	return VK_SUCCESS;
}

/*
 * Copies the offscreen image (drawn, in the transfer source layout) into
 * 0xAARRGGBB pixels whose rows are stride bytes apart, through a
 * host-visible buffer.
 */
VkResult
paint_offscreen_read(
	struct paint_offscreen *offscreen,
	uint32_t *pixels,
	size_t stride)
{
	VkBufferCreateInfo buffer_info;
	VkMemoryRequirements requirements;
	VkCommandBufferBeginInfo begin;
	VkBufferImageCopy region;
	VkBufferMemoryBarrier barrier;
	VkBuffer buffer;
	VkDeviceMemory memory;
	size_t memory_bytes;
	const unsigned char *texel;
	uint32_t *row_start;
	uint32_t row;
	uint32_t column;
	void *map;
	VkResult error;

	/* The buffer the image is copied into: four bytes a pixel, rows packed. */
	buffer = VK_NULL_HANDLE;
	memory = VK_NULL_HANDLE;
	memory_bytes = 0;
	memset(&buffer_info, 0, sizeof(buffer_info));
	buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer_info.size = (VkDeviceSize)offscreen->extent.width * (VkDeviceSize)offscreen->extent.height * 4U;
	buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	offscreen->operation = "vkCreateBuffer";
	error = vkCreateBuffer(offscreen->device, &buffer_info, NULL, &buffer);

	/* Its memory, which the host reads. */
	if (error == VK_SUCCESS) {
		vkGetBufferMemoryRequirements(offscreen->device, buffer, &requirements);
		error = paint_gpu_memory(
			offscreen->physical,
			offscreen->device,
			&requirements,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			&memory,
			&offscreen->operation);
		if (error == VK_SUCCESS)
			memory_bytes = (size_t)requirements.size;
	}

	/* Binds the memory to the buffer. */
	if (error == VK_SUCCESS) {
		offscreen->operation = "vkBindBufferMemory";
		error = vkBindBufferMemory(offscreen->device, buffer, memory, 0U);
	}

	/* Starts the command buffer over. */
	if (error == VK_SUCCESS) {
		offscreen->operation = "vkResetCommandBuffer";
		error = vkResetCommandBuffer(offscreen->command, 0U);
	}

	/* Records the copy and the host's read after it. */
	if (error == VK_SUCCESS) {
		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		(void)vkBeginCommandBuffer(offscreen->command, &begin);
		memset(&region, 0, sizeof(region));
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.layerCount = 1U;
		region.imageExtent.width = offscreen->extent.width;
		region.imageExtent.height = offscreen->extent.height;
		region.imageExtent.depth = 1U;
		vkCmdCopyImageToBuffer(offscreen->command, offscreen->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1U, &region);
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.buffer = buffer;
		barrier.size = VK_WHOLE_SIZE;
		vkCmdPipelineBarrier(offscreen->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &barrier, 0U, NULL);
		offscreen->operation = "vkEndCommandBuffer";
		error = vkEndCommandBuffer(offscreen->command);
	}

	/* Runs the copy and waits for it. */
	if (error == VK_SUCCESS) {
		error = gpu_submit_commands(
			offscreen->device,
			offscreen->queue,
			offscreen->command,
			offscreen->fence,
			VK_NULL_HANDLE,
			VK_NULL_HANDLE,
			NULL,
			&offscreen->operation);
	}

	/* Maps the copy. */
	map = NULL;
	if (error == VK_SUCCESS) {
		offscreen->operation = "vkMapMemory";
		error = vkMapMemory(offscreen->device, memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	}

	/* Each pixel's blue, green, red and alpha bytes become one 0xAARRGGBB word in the caller's row. */
	if (error == VK_SUCCESS) {
		texel = map;
		for (row = 0U; row < offscreen->extent.height; row++) {
			row_start = (uint32_t *)(void *)((unsigned char *)pixels + (size_t)row * stride);
			for (column = 0U; column < offscreen->extent.width; column++) {
				row_start[column] = (uint32_t)texel[3] << 24;
				row_start[column] |= (uint32_t)texel[2] << 16;
				row_start[column] |= (uint32_t)texel[1] << 8;
				row_start[column] |= (uint32_t)texel[0];
				texel += 4;
			}
		}

		/* The host is done reading. */
		vkUnmapMemory(offscreen->device, memory);
	}

	/* The buffer and its memory go. */
	if (buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(offscreen->device, buffer, NULL);
	if (memory != VK_NULL_HANDLE) {
		vkFreeMemory(offscreen->device, memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)memory_bytes);
	}
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the pixels hold the picture. */
	return VK_SUCCESS;
}

/*
 * Releases the offscreen image, its device and its instance, children
 * before their parents.
 */
void
paint_offscreen_close(
	struct paint_offscreen *offscreen)
{
	/* The device's objects, once nothing runs. */
	if (offscreen->device != VK_NULL_HANDLE) {
		(void)vkDeviceWaitIdle(offscreen->device);

		/* The read back's commands and fence. */
		if (offscreen->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(offscreen->device, offscreen->pool, NULL);
		if (offscreen->fence != VK_NULL_HANDLE)
			vkDestroyFence(offscreen->device, offscreen->fence, NULL);

		/* The image, its view and its memory. */
		if (offscreen->view != VK_NULL_HANDLE)
			vkDestroyImageView(offscreen->device, offscreen->view, NULL);
		if (offscreen->image != VK_NULL_HANDLE)
			vkDestroyImage(offscreen->device, offscreen->image, NULL);
		if (offscreen->memory != VK_NULL_HANDLE) {
			vkFreeMemory(offscreen->device, offscreen->memory, NULL);
			wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)offscreen->memory_bytes);
			offscreen->memory_bytes = 0;
		}

		/* The device. */
		vkDestroyDevice(offscreen->device, NULL);
	}

	/* The instance. */
	if (offscreen->instance != VK_NULL_HANDLE)
		vkDestroyInstance(offscreen->instance, NULL);

	/* Nothing is owned any more. */
	memset(offscreen, 0, sizeof(*offscreen));
}

/*
 * Allocates memory of the first allowed type that has the wanted properties,
 * counted as the process's GPU memory (the caller gives it back when it frees it).
 */
VkResult
paint_gpu_memory(
	VkPhysicalDevice physical,
	VkDevice device,
	const VkMemoryRequirements *requirements,
	VkMemoryPropertyFlags wanted,
	VkDeviceMemory *memory,
	const char **operation)
{
	VkPhysicalDeviceMemoryProperties properties;
	VkMemoryAllocateInfo allocate;
	uint32_t index;
	VkResult error;

	/* The first allowed type with every wanted property. */
	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		/* A type the resource cannot live in. */
		if ((requirements->memoryTypeBits & (1U << index)) == 0U)
			continue;

		/* A type with the properties wanted. */
		if ((properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}

	/* No type fits. */
	if (index == properties.memoryTypeCount) {
		*operation = "choosing a memory type";
		return VK_ERROR_FEATURE_NOT_PRESENT;
	}

	/* The allocation. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements->size;
	allocate.memoryTypeIndex = index;
	*operation = "vkAllocateMemory";
	error = vkAllocateMemory(device, &allocate, NULL, memory);
	if (error != VK_SUCCESS)
		return error;
	wb_stats_memory_add(WB_MEMORY_GPU, (int64_t)requirements->size);

	/* Succeeded: the memory. */
	return VK_SUCCESS;
}

/*
 * Fills in the two dependencies of every render pass of the renderer (its own and the pictures'), which two passes
 * must have alike to be compatible: what an earlier pass of the frame read of the image (a picture sampled, or the
 * pixels of a backdrop copied out) is done before the pass writes it, and the pass's drawing is done before a later shader reads the image or a copy reads
 * it out.
 */
void
paint_gpu_dependencies(
	VkSubpassDependency *dependencies)
{
	/* The reads of the image before the pass are done before it is written. */
	memset(dependencies, 0, 2U * sizeof(*dependencies));
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0U;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

	/* The drawing is done before a shader of a later pass reads the image, or a copy out of it starts. */
	dependencies[1].srcSubpass = 0U;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
}

/*
 * Makes a pass of the renderer: one color attachment that starts in a layout,
 * is cleared or loaded, and is kept and left in the final layout.  All such
 * passes of one format are compatible.
 */
VkResult
paint_gpu_pass_make(
	struct paint_gpu *gpu,
	VkAttachmentLoadOp load,
	VkImageLayout initial,
	VkImageLayout final_layout,
	VkRenderPass *pass)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo create;
	VkResult error;

	/* The target, cleared (or loaded) at the start and kept at the end. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = gpu->format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = load;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = initial;
	attachment.finalLayout = final_layout;

	/* The one subpass. */
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* The dependencies every pass of the renderer has (the pictures' pass has the same: the passes are compatible only so). */
	paint_gpu_dependencies(dependencies);

	/* The pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	create.attachmentCount = 1U;
	create.pAttachments = &attachment;
	create.subpassCount = 1U;
	create.pSubpasses = &subpass;
	create.dependencyCount = 2U;
	create.pDependencies = dependencies;
	gpu->operation = "vkCreateRenderPass";
	error = vkCreateRenderPass(gpu->device, &create, NULL, pass);
	if (error != VK_SUCCESS) {
		/* The handle is undefined after a failure: none is kept. */
		*pass = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: the pass. */
	return VK_SUCCESS;
}

/* Makes the pass: one color attachment, cleared to the canvas, left in the final layout. */
static VkResult
gpu_pass(
	struct paint_gpu *gpu,
	VkImageLayout final_layout)
{
	return paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, final_layout, &gpu->pass);
}

/*
 * Makes the passes a frame is drawn in when a backdrop filter divides it: the
 * pixels the filter reads are copied out of the image between two passes, so
 * the image is in the transfer source layout there.  The first clears, a
 * middle one (for a frame with more than one backdrop) keeps what is drawn,
 * the last keeps it too and leaves the final layout.  They are compatible with
 * the frame's own pass.  When one cannot be made none is kept, and backdrops
 * are drawn apart.
 */
static void
gpu_pass_split(
	struct paint_gpu *gpu,
	VkImageLayout final_layout)
{
	VkResult error;

	error = paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, &gpu->split_first);
	if (error == VK_SUCCESS)
		error = paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, &gpu->split_middle);
	if (error == VK_SUCCESS)
		error = paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, final_layout, &gpu->split_last);
	if (error == VK_SUCCESS)
		return;

	/* None is kept. */
	if (gpu->split_first != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, gpu->split_first, NULL);
	if (gpu->split_middle != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, gpu->split_middle, NULL);
	gpu->split_first = VK_NULL_HANDLE;
	gpu->split_middle = VK_NULL_HANDLE;
	gpu->split_last = VK_NULL_HANDLE;
}

/* Makes the sampler, the set layout, the pool and the one set the atlas is bound through. */
static VkResult
gpu_descriptors(
	struct paint_gpu *gpu)
{
	VkSamplerCreateInfo sampler;
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo allocate;
	VkFormatProperties format_properties;
	VkFilter filter;
	VkResult error;

	/* Linear filtering where the format's linear-tiled images take it (a glyph's texel is read at its centre, so it has the same value either way; an image is read between its texels), else nearest (the shader's place then picks the texel under it). */
	vkGetPhysicalDeviceFormatProperties(gpu->physical, VK_FORMAT_B8G8R8A8_UNORM, &format_properties);
	filter = (format_properties.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0U ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = filter;
	sampler.minFilter = filter;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	gpu->operation = "vkCreateSampler";
	error = vkCreateSampler(gpu->device, &sampler, NULL, &gpu->sampler);
	if (error != VK_SUCCESS)
		return error;

	/* One combined image sampler for the fragment shader. */
	memset(&binding, 0, sizeof(binding));
	binding.binding = 0U;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 1U;
	set_layout.pBindings = &binding;
	gpu->operation = "vkCreateDescriptorSetLayout";
	error = vkCreateDescriptorSetLayout(gpu->device, &set_layout, NULL, &gpu->set_layout);
	if (error != VK_SUCCESS)
		return error;

	/* A pool for the one set. */
	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = 1U;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 1U;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	gpu->operation = "vkCreateDescriptorPool";
	error = vkCreateDescriptorPool(gpu->device, &pool, NULL, &gpu->descriptor_pool);
	if (error != VK_SUCCESS)
		return error;

	/* The set, pointed at the atlas once it exists. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = gpu->descriptor_pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &gpu->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &gpu->set);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the atlas can be bound. */
	return VK_SUCCESS;
}

/* Makes the atlas of size texels on a side (linear, host-written, mapped for good, cleared) and binds it to the set. */
static VkResult
gpu_atlas(
	struct paint_gpu *gpu,
	uint32_t size)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkImageViewCreateInfo view;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	uint32_t row;
	void *map;
	VkResult error;

	/* The image: linear so the host writes its rows, sampled by the fragment shader. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = VK_FORMAT_B8G8R8A8_UNORM;
	image.extent.width = size;
	image.extent.height = size;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_LINEAR;
	image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
	gpu->operation = "vkCreateImage";
	error = vkCreateImage(gpu->device, &image, NULL, &gpu->atlas);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory, which the host sees and keeps coherent. */
	vkGetImageMemoryRequirements(gpu->device, gpu->atlas, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &gpu->atlas_memory, &gpu->operation);
	if (error != VK_SUCCESS)
		return error;
	gpu->atlas_memory_bytes = (size_t)requirements.size;

	/* Binds the memory to the image. */
	gpu->operation = "vkBindImageMemory";
	error = vkBindImageMemory(gpu->device, gpu->atlas, gpu->atlas_memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* Maps it for the host's writes, for good. */
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, gpu->atlas_memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (error != VK_SUCCESS)
		return error;

	/* Where the rows start and how far apart they are. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkGetImageSubresourceLayout(gpu->device, gpu->atlas, &subresource, &layout);
	gpu->atlas_map = (unsigned char *)map + layout.offset;
	gpu->atlas_pitch = (size_t)layout.rowPitch;
	gpu->atlas_fresh = 1;
	gpu->atlas_size = size;
	gpu->atlas_generation++;

	/* Clears it: no glyph is placed yet. */
	for (row = 0U; row < size; row++)
		memset(gpu->atlas_map + (size_t)row * gpu->atlas_pitch, 0, (size_t)size * 4U);

	/* The view the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = gpu->atlas;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_B8G8R8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &gpu->atlas_view);
	if (error != VK_SUCCESS)
		return error;

	/* The set names the atlas in the general layout it is kept in. */
	memset(&image_info, 0, sizeof(image_info));
	image_info.sampler = gpu->sampler;
	image_info.imageView = gpu->atlas_view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = gpu->set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* Succeeded: glyphs can be copied into the atlas. */
	return VK_SUCCESS;
}

/* Gives the atlas back (its view, image and memory, each if it was made). */
static void
gpu_atlas_free(
	struct paint_gpu *gpu)
{
	if (gpu->atlas_view != VK_NULL_HANDLE)
		vkDestroyImageView(gpu->device, gpu->atlas_view, NULL);
	gpu->atlas_view = VK_NULL_HANDLE;
	if (gpu->atlas != VK_NULL_HANDLE)
		vkDestroyImage(gpu->device, gpu->atlas, NULL);
	gpu->atlas = VK_NULL_HANDLE;
	if (gpu->atlas_memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, gpu->atlas_memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)gpu->atlas_memory_bytes);
	}
	gpu->atlas_memory = VK_NULL_HANDLE;
	gpu->atlas_memory_bytes = 0;
	gpu->atlas_map = NULL;
	gpu->atlas_fresh = 0;
}

/*
 * Makes the atlas twice as large on a side, when the device takes an image of that size (up to PAINT_GPU_ATLAS_MAX);
 * *grown says whether it was made, and *lost whether what the old atlas held is gone (the caller starts it over): also
 * when there was no memory for the larger one and the old size was made again.  A larger atlas is kept for the
 * renderer's life.
 */
static VkResult
gpu_atlas_grow(
	struct paint_gpu *gpu,
	int *grown,
	int *lost)
{
	VkImageFormatProperties properties;
	uint32_t limit;
	uint32_t size;
	VkResult error;

	*grown = 0;
	*lost = 0;

	/* The largest side the device takes for a linear sampled image of the atlas's format, and the renderer's own limit. */
	size = gpu->atlas_size * 2U;
	limit = PAINT_GPU_ATLAS_MAX;
	memset(&properties, 0, sizeof(properties));
	gpu->operation = "vkGetPhysicalDeviceImageFormatProperties";
	if (vkGetPhysicalDeviceImageFormatProperties(gpu->physical, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, &properties) != VK_SUCCESS)
		return VK_SUCCESS;
	if (properties.maxExtent.width < limit)
		limit = properties.maxExtent.width;
	if (properties.maxExtent.height < limit)
		limit = properties.maxExtent.height;
	if (size > limit)
		return VK_SUCCESS;

	/* The device is idle before the atlas it may still read goes (it is rare enough). */
	gpu->operation = "vkDeviceWaitIdle";
	error = vkDeviceWaitIdle(gpu->device);
	if (error != VK_SUCCESS)
		return error;
	gpu_atlas_free(gpu);
	*lost = 1;
	error = gpu_atlas(gpu, size);
	if (error == VK_SUCCESS) {
		*grown = 1;
		return VK_SUCCESS;
	}

	/* Not made: the old size again, empty. */
	gpu_atlas_free(gpu);
	return gpu_atlas(gpu, size / 2U);
}

/* Packs the staged items into the buffer, after the corners. */
static void
gpu_vertices(
	struct paint_gpu *gpu)
{
	const struct gpu_instance *items;
	struct gpu_item *buffer;
	size_t index;
	size_t at;

	items = gpu->staged.items;
	buffer = (struct gpu_item *)(void *)((unsigned char *)gpu->instance_map + GPU_CORNER_BYTES);

	/* A frame drawn again packs only the instances it changed, when the buffer holds the others. */
	if (gpu->replayed && gpu->vertices_current) {
		for (index = 0; index < gpu->replay_dirty.count; index++) {
			at = *(const size_t *)wb_vector_at(&gpu->replay_dirty, index);
			gpu_item_pack(&buffer[at], &items[at]);
		}
		return;
	}

	/* Packs every one of them. */
	for (at = 0; at < gpu->staged.count; at++)
		gpu_item_pack(&buffer[at], &items[at]);
}

/* Makes the instance buffer for a number of instances, replacing the old one. */
static VkResult
gpu_instances(
	struct paint_gpu *gpu,
	size_t count)
{
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkResult error;

	/* The old buffer goes once nothing uses it. */
	if (gpu->instances != VK_NULL_HANDLE) {
		gpu->operation = "vkDeviceWaitIdle";
		error = vkDeviceWaitIdle(gpu->device);
		if (error != VK_SUCCESS)
			return error;
		gpu_instances_free(gpu);
	}

	/* The buffer. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)(GPU_CORNER_BYTES + count * sizeof(struct gpu_item));
	buffer.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	gpu->operation = "vkCreateBuffer";
	error = vkCreateBuffer(gpu->device, &buffer, NULL, &gpu->instances);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory. */
	vkGetBufferMemoryRequirements(gpu->device, gpu->instances, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &gpu->instance_memory, &gpu->operation);
	if (error != VK_SUCCESS)
		return error;
	gpu->instance_memory_bytes = (size_t)requirements.size;

	/* Binds the memory to the buffer. */
	gpu->operation = "vkBindBufferMemory";
	error = vkBindBufferMemory(gpu->device, gpu->instances, gpu->instance_memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* Maps it for good. */
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, gpu->instance_memory, 0U, VK_WHOLE_SIZE, 0U, &gpu->instance_map);
	if (error != VK_SUCCESS)
		return error;

	/* The corners, which do not change. */
	memcpy(gpu->instance_map, gpu_corners, sizeof(gpu_corners));

	/* Succeeded: room for count instances. */
	gpu->instance_capacity = count;
	gpu->vertices_current = 0;
	return VK_SUCCESS;
}

/* Releases the instance buffer and its memory. */
static void
gpu_instances_free(
	struct paint_gpu *gpu)
{
	/* The buffer and the memory, where made. */
	if (gpu->instances != VK_NULL_HANDLE)
		vkDestroyBuffer(gpu->device, gpu->instances, NULL);
	if (gpu->instance_memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, gpu->instance_memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)gpu->instance_memory_bytes);
		gpu->instance_memory_bytes = 0;
	}

	/* Nothing of it is left. */
	gpu->instances = VK_NULL_HANDLE;
	gpu->instance_memory = VK_NULL_HANDLE;
	gpu->instance_map = NULL;
	gpu->instance_capacity = 0;
}

/* Makes the pipelines of the items and their layout: the atlas's set and the target's size. */
static VkResult
gpu_pipeline(
	struct paint_gpu *gpu)
{
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkResult error;

	/* The layout: the atlas's set and the target's size. */
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.offset = 0U;
	push.size = 4U * sizeof(float);
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &gpu->set_layout;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &push;
	gpu->operation = "vkCreatePipelineLayout";
	error = vkCreatePipelineLayout(gpu->device, &layout, NULL, &gpu->layout);
	if (error != VK_SUCCESS)
		return error;

	/* The long shader, which draws most items. */
	error = gpu_item_pipeline(gpu, paint_display_vert, sizeof(paint_display_vert), paint_display_frag, sizeof(paint_display_frag), GPU_BLEND_OVER, &gpu->pipeline);
	if (error != VK_SUCCESS)
		return error;

	/* The holes of video layers are the same shaders that clear: the target is kept by one minus the hole's alpha. */
	error = gpu_item_pipeline(gpu, paint_display_vert, sizeof(paint_display_vert), paint_display_frag, sizeof(paint_display_frag), GPU_BLEND_HOLE, &gpu->hole_pipeline);
	if (error != VK_SUCCESS)
		return error;

	/* The blurred shadows' shader, without which they could not be drawn. */
	error = gpu_item_pipeline(gpu, paint_display_vert, sizeof(paint_display_vert), paint_shadow_frag, sizeof(paint_shadow_frag), GPU_BLEND_OVER, &gpu->shadow_pipeline);
	if (error != VK_SUCCESS)
		return error;

	/* The shader of the glyphs that show an image, without which they could not be drawn. */
	error = gpu_item_pipeline(gpu, paint_display_vert, sizeof(paint_display_vert), paint_tile_frag, sizeof(paint_tile_frag), GPU_BLEND_OVER, &gpu->tile_pipeline);
	if (error != VK_SUCCESS)
		return error;

	/* The shader of the gradients' ramps, without which they could not be drawn. */
	error = gpu_item_pipeline(gpu, paint_display_vert, sizeof(paint_display_vert), paint_gradient_frag, sizeof(paint_gradient_frag), GPU_BLEND_OVER, &gpu->gradient_pipeline);
	if (error != VK_SUCCESS)
		return error;

	/*
	 * The short way of the plain rectangles, a shader that writes the item's color: without blending for the opaque
	 * ones (the hidden surface removal of a tiling GPU can then use it), blended for the see-through ones.  One that
	 * cannot be made is left out, and its items take the long shader.
	 */
	(void)gpu_item_pipeline(gpu, paint_plain_vert, sizeof(paint_plain_vert), paint_flat_frag, sizeof(paint_flat_frag), GPU_BLEND_NONE, &gpu->flat_pipeline);
	(void)gpu_item_pipeline(gpu, paint_plain_vert, sizeof(paint_plain_vert), paint_flat_frag, sizeof(paint_flat_frag), GPU_BLEND_OVER, &gpu->tint_pipeline);

	/* The short ways of the glyphs and the images, left out the same way. */
	(void)gpu_item_pipeline(gpu, paint_plain_vert, sizeof(paint_plain_vert), paint_glyph_frag, sizeof(paint_glyph_frag), GPU_BLEND_OVER, &gpu->glyph_pipeline);
	(void)gpu_item_pipeline(gpu, paint_image_vert, sizeof(paint_image_vert), paint_image_frag, sizeof(paint_image_frag), GPU_BLEND_OVER, &gpu->image_pipeline);

	/* Succeeded: the pipelines. */
	return VK_SUCCESS;
}

/*
 * Makes one pipeline of the items: a corner and its packed item per vertex, a vertex and a fragment shader, and a
 * blend (GPU_BLEND_*).  Its modules are destroyed again; the pipeline is VK_NULL_HANDLE when it cannot be made.
 */
static VkResult
gpu_item_pipeline(
	struct paint_gpu *gpu,
	const uint32_t *vertex_code,
	size_t vertex_size,
	const uint32_t *fragment_code,
	size_t fragment_size,
	int blend,
	VkPipeline *pipeline)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	/* Where each field of a packed item is, locations 1 to 8 (location 0 is the corner). */
	static const uint32_t offsets[] = {
		offsetof(struct gpu_item, rect), offsetof(struct gpu_item, paint), offsetof(struct gpu_item, source),
		offsetof(struct gpu_item, texels), offsetof(struct gpu_item, shape), offsetof(struct gpu_item, clip),
		offsetof(struct gpu_item, radius_x), offsetof(struct gpu_item, radius_y)
	};
	VkShaderModule vertex;
	VkShaderModule fragment;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[2];
	VkVertexInputAttributeDescription attributes[9];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend_state;
	VkPipelineDynamicStateCreateInfo dynamic_state;
	VkGraphicsPipelineCreateInfo create;
	uint32_t index;
	VkResult error;

	/* No pipeline until one is made. */
	*pipeline = VK_NULL_HANDLE;

	/* The vertex shader module. */
	error = paint_gpu_module(gpu, vertex_code, vertex_size, &vertex);
	if (error != VK_SUCCESS)
		return error;

	/* The fragment module; the vertex module goes when it cannot be made. */
	error = paint_gpu_module(gpu, fragment_code, fragment_size, &fragment);
	if (error != VK_SUCCESS) {
		vkDestroyShaderModule(gpu->device, vertex, NULL);
		return error;
	}

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;
	stages[1].pName = "main";

	/* Two bindings: a vertex's corner (four floats, of which the shaders read two), and an instance's packed item. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0U;
	bindings[0].stride = 4U * (uint32_t)sizeof(float);
	bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	bindings[1].binding = 1U;
	bindings[1].stride = (uint32_t)sizeof(struct gpu_item);
	bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

	/*
	 * The corner at location 0, and the item's fields at 1 to 8, each of four floats but paint's two.  Every
	 * pipeline is given them all; a shader that reads fewer or narrower ones leaves the rest.
	 */
	memset(attributes, 0, sizeof(attributes));
	attributes[0].location = 0U;
	attributes[0].binding = 0U;
	attributes[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	attributes[0].offset = 0U;
	for (index = 1U; index < 9U; index++) {
		attributes[index].location = index;
		attributes[index].binding = 1U;
		attributes[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
		attributes[index].offset = offsets[index - 1U];
	}
	attributes[2].format = VK_FORMAT_R32G32_SFLOAT;

	/* The input state: those bindings, drawn as a list of triangles. */
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 2U;
	input.pVertexBindingDescriptions = bindings;
	input.vertexAttributeDescriptionCount = 9U;
	input.pVertexAttributeDescriptions = attributes;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	/* The viewport and scissor follow the target, set each frame. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* The color leaves the shader premultiplied: over the target; the target stays opaque. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.blendEnable = VK_TRUE;
	attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.colorBlendOp = VK_BLEND_OP_ADD;
	attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.alphaBlendOp = VK_BLEND_OP_ADD;
	attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

	/* A hole keeps the target by one minus its alpha and adds nothing; an opaque rectangle replaces it. */
	if (blend == GPU_BLEND_HOLE) {
		attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
		attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
	} else if (blend == GPU_BLEND_NONE) {
		attachment.blendEnable = VK_FALSE;
	}
	memset(&blend_state, 0, sizeof(blend_state));
	blend_state.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend_state.attachmentCount = 1U;
	blend_state.pAttachments = &attachment;
	memset(&dynamic_state, 0, sizeof(dynamic_state));
	dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic_state.dynamicStateCount = 2U;
	dynamic_state.pDynamicStates = dynamic;

	/* The pipeline. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = 2U;
	create.pStages = stages;
	create.pVertexInputState = &input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState = &viewport;
	create.pRasterizationState = &raster;
	create.pMultisampleState = &multisample;
	create.pColorBlendState = &blend_state;
	create.pDynamicState = &dynamic_state;
	create.layout = gpu->layout;
	create.renderPass = gpu->pass;
	gpu->operation = "vkCreateGraphicsPipelines";
	error = vkCreateGraphicsPipelines(gpu->device, VK_NULL_HANDLE, 1U, &create, NULL, pipeline);

	/* The modules are not needed once the pipeline is made. */
	vkDestroyShaderModule(gpu->device, vertex, NULL);
	vkDestroyShaderModule(gpu->device, fragment, NULL);
	if (error != VK_SUCCESS) {
		*pipeline = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: the pipeline, counted. */
	wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
	return VK_SUCCESS;
}

/* Makes a shader module from SPIR-V words. */
VkResult
paint_gpu_module(
	struct paint_gpu *gpu,
	const uint32_t *code,
	size_t size,
	VkShaderModule *module)
{
	VkShaderModuleCreateInfo create;
	VkResult error;

	/* The module over the words. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	create.codeSize = size;
	create.pCode = code;
	gpu->operation = "vkCreateShaderModule";
	error = vkCreateShaderModule(gpu->device, &create, NULL, module);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the module. */
	return VK_SUCCESS;
}

/* Makes the command pool and buffer and the frame's fence. */
static VkResult
gpu_commands(
	struct paint_gpu *gpu)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo command;
	VkFenceCreateInfo fence;
	VkResult error;

	/* A pool whose one buffer is reset every frame. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = gpu->family;
	gpu->operation = "vkCreateCommandPool";
	error = vkCreateCommandPool(gpu->device, &pool, NULL, &gpu->pool);
	if (error != VK_SUCCESS)
		return error;

	/* The buffer. */
	memset(&command, 0, sizeof(command));
	command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	command.commandPool = gpu->pool;
	command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.commandBufferCount = 1U;
	gpu->operation = "vkAllocateCommandBuffers";
	error = vkAllocateCommandBuffers(gpu->device, &command, &gpu->command);
	if (error != VK_SUCCESS)
		return error;

	/* The fence the submission's end signals. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	gpu->operation = "vkCreateFence";
	error = vkCreateFence(gpu->device, &fence, NULL, &gpu->fence);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: one submission at a time can be recorded and waited for. */
	return VK_SUCCESS;
}

/* Keeps what a key needs of the frame to find the CPU's picture of a video: its state and the shift the group's items are drawn with. */
struct gpu_key_context {
	struct paint_video_state *video;
	layout_unit shift_y;
};

/* The key of a group asks for the serial of the picture the CPU holds for a video that is not a hole. */
static uint64_t
gpu_key_video(
	void *context,
	const struct paint_item *item)
{
	const struct gpu_key_context *known;
	const struct img_bitmap *picture;
	struct paint_video_state *video;
	struct paint_video_planes planes;
	int given;

	/* A picture given by its planes names itself, with no conversion on the CPU. */
	known = context;
	video = known->video;
	if (video != NULL && video->planes != NULL && item->layer != 0U) {
		given = video->planes(video->picture_context, item->layer, &planes);
		if (given)
			return planes.serial;
	}

	/* The picture at the size the video is drawn at inside the group; none means the serial 0. */
	picture = paint_video_picture(item, known->shift_y, known->video);
	if (picture == NULL)
		return 0;

	/* Succeeded: the picture's serial. */
	return picture->serial;
}

/* Tells the frame's budget whether the GPU draws a group's filters itself (a masked group, or one whose filters it cannot make, the CPU draws). */
static int
gpu_draws_program(
	void *context,
	const struct paint_item *group)
{
	const struct paint_gpu *gpu;

	gpu = context;
	if (group->masked)
		return 0;
	return layer_filters_ready(gpu, group->filters, group->filter_count);
}

/* Reports whether a group has a filter that is drawn (a url without a program is not). */
static int
gpu_group_filtered(
	const struct paint_item *group)
{
	int index;

	/* Any function but a url without a program. */
	for (index = 0; index < group->filter_count; index++) {
		if (group->filters[index].kind != CSS_FILTER_URL || group->filters[index].program != NULL)
			return 1;
	}
	return 0;
}

/* Reports whether a group's items hold a backdrop that is drawn (a picture does not draw it: the CPU renderer draws the group instead). */
static int
gpu_group_holds_backdrop(
	const struct paint_list *list,
	size_t start,
	size_t end)
{
	const struct paint_item *item;
	size_t index;

	for (index = start + 1; index < end && index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_BACKDROP && paint_group_draws(item))
			return 1;
	}
	return 0;
}

/*
 * Reports whether a group of the page blends with what is under it, or holds one that does, in a way the device cannot
 * compose (the CPU renderer draws the group instead): a mode without its pipeline, a group of the page itself that
 * blends by a mode that reads the pixels under it when the target cannot be copied out of, or one inside that is
 * masked or that has filters the device cannot draw (drawn apart on its own it would not have the pixels under it).
 */
static int
gpu_group_holds_blend(
	const struct paint_gpu *gpu,
	const struct paint_list *list,
	size_t start,
	size_t end)
{
	const struct paint_item *item;
	size_t index;

	for (index = start; index < end && index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind != PAINT_GROUP || item->blend == 0)
			continue;
		if (!layer_blend_ready(gpu, item->blend) ||
		    (index > start && (item->masked || !layer_filters_ready(gpu, item->filters, item->filter_count))))
			return 1;
		if (index == start && item->blend != PAINT_BLEND_PLUS_LIGHTER && (!gpu->target_copy || gpu->split_first == VK_NULL_HANDLE))
			return 1;
	}
	return 0;
}

/*
 * What is done with a group no picture can be had for.  One whose items are where they belong without it (one that
 * only fades) is drawn as it is (flat).  A turned or filtered group is drawn apart by the CPU renderer, whether it is
 * in the page or inside a picture: its items would be drawn unturned, or show what the filters hide.
 */
static void
gpu_layer_fallback(
	int apart,
	int *outcome)
{
	if (!apart) {
		wb_stats_add(WB_STAT_GPU_GROUP_FLAT_COUNT, 1);
		*outcome = GPU_LAYER_FLAT;
		return;
	}
	wb_stats_add(WB_STAT_GPU_GROUP_APART_COUNT, 1);
	*outcome = GPU_LAYER_APART;
}

/*
 * Asks for a smaller picture of a group that had no room: one of only the part
 * that is seen (cut), then one of half the texels along each axis, up to limit
 * pixels a texel.  filtered says the group has filters.  Returns nonzero when
 * there is one to try.
 */
static int
gpu_layer_smaller(
	struct paint_gpu *gpu,
	int filtered,
	uint32_t limit,
	int *cut,
	uint32_t *scale)
{
	/* A frame that has all the pictures it may take has no room for a smaller one either. */
	if (gpu->layers != NULL && gpu->layers->taken >= PAINT_GPU_LAYERS_FRAME)
		return 0;

	/* Nor, for a group with filters, one that has taken all that filters may take (a group without them takes none of that). */
	if (filtered && gpu->layers != NULL &&
	    (gpu->layers->blocks >= gpu->layers->blocks_max || gpu->layers->temps >= LAYER_TEMPS_FRAME || gpu->layers->quads >= gpu->layers->stage_quads_max))
		return 0;

	/* The part that is seen looks the same. */
	if (!*cut) {
		*cut = 1;
		return 1;
	}
	if (*scale >= limit)
		return 0;

	/* Fewer texels than the group should have: the frame is not drawn again from its record, as a later frame may have the room. */
	*scale *= 2U;
	gpu->replay_blocked = 1;
	return 1;
}

/* The innermost level of the staging: the page, or the picture of the group last opened. */
static struct gpu_level *
gpu_level_top(
	struct gpu_stager *stager)
{
	if (stager->depth == 0)
		return &stager->page;
	return &stager->nested[stager->depth - 1U];
}

/* Ends the range of instances a level has staged so far as a command of its own. */
static int
gpu_level_flush(
	struct paint_gpu *gpu,
	struct gpu_level *level)
{
	struct paint_gpu_command command;

	/* Nothing was staged since the last command. */
	if (gpu->staged.count <= level->range)
		return 0;

	/* The instances from the range's start to the last one. */
	command.kind = GPU_COMMAND_RANGE;
	command.first = level->range;
	command.count = gpu->staged.count - level->range;
	level->range = gpu->staged.count;
	return wb_vector_push(level->commands, &command);
}

/* Makes the instance just staged at an index a hole: the range before it ends, and the next range starts after it. */
static int
gpu_level_hole(
	struct gpu_level *level,
	size_t index)
{
	struct paint_gpu_command command;
	int error;

	/* The instances before it. */
	if (index > level->range) {
		command.kind = GPU_COMMAND_RANGE;
		command.first = level->range;
		command.count = index - level->range;
		error = wb_vector_push(level->commands, &command);
		if (error != 0)
			return error;
	}

	/* The hole itself. */
	command.kind = GPU_COMMAND_HOLE;
	command.first = index;
	command.count = 1U;
	level->range = index + 1U;
	return wb_vector_push(level->commands, &command);
}

/* Makes the instance just staged at an index one drawn from the texture of an image: the range before it ends, and the next range starts after it. */
static int
gpu_level_texture(
	struct gpu_level *level,
	size_t index,
	size_t texture)
{
	struct paint_gpu_command command;
	int error;

	/* The instances before it. */
	memset(&command, 0, sizeof(command));
	if (index > level->range) {
		command.kind = GPU_COMMAND_RANGE;
		command.first = level->range;
		command.count = index - level->range;
		error = wb_vector_push(level->commands, &command);
		if (error != 0)
			return error;
	}

	/* The instance itself, drawn through the texture's set. */
	command.kind = GPU_COMMAND_IMAGE;
	command.first = index;
	command.count = 1U;
	command.texture = texture;
	level->range = index + 1U;
	return wb_vector_push(level->commands, &command);
}

/* Makes the instance just staged at an index one that a video's quad is drawn in place of: the range before it ends, and the next range starts after it. */
static int
gpu_level_video(
	struct gpu_level *level,
	size_t index,
	size_t quad)
{
	struct paint_gpu_command command;
	int error;

	/* The instances before it. */
	memset(&command, 0, sizeof(command));
	if (index > level->range) {
		command.kind = GPU_COMMAND_RANGE;
		command.first = level->range;
		command.count = index - level->range;
		error = wb_vector_push(level->commands, &command);
		if (error != 0)
			return error;
	}

	/* The quad's command. */
	command.kind = GPU_COMMAND_VIDEO;
	command.first = index;
	command.count = 1U;
	command.texture = quad;
	level->range = index + 1U;
	return wb_vector_push(level->commands, &command);
}

/* Gives a job of the frame to the list of jobs and the composition of it to the level that holds it (its parent). */
static int
gpu_level_compose(
	struct paint_gpu *gpu,
	struct gpu_level *parent,
	struct paint_gpu_job *job)
{
	struct paint_gpu_command command;
	int error;

	/* The job joins the frame's, after the jobs of the groups inside it. */
	error = wb_vector_push(&gpu->jobs, job);
	if (error != 0) {
		layer_job_release(job);
		return error;
	}

	/* The parent composes it (or, for a backdrop, divides its drawing and filters what is drawn; for a blend, reads its drawing so far) at this point. */
	command.kind = job->backdrop && !job->cached ? GPU_COMMAND_BACKDROP : GPU_COMMAND_LAYER;
	if (job->blend > PAINT_BLEND_PLUS_LIGHTER)
		command.kind = GPU_COMMAND_BLEND;
	command.first = gpu->jobs.count - 1U;
	command.count = 1U;
	error = wb_vector_push(parent->commands, &command);
	if (error != 0)
		return error;

	/* What the parent stages next is a range of its own again, after the instances of the picture. */
	parent->range = gpu->staged.count;
	return 0;
}

/*
 * Gives the groups composed in a picture that blend by a mode that reads the picture's drawing so far the pictures they
 * read and leave: the drawing starts in a picture of the passes' and goes on in another after each such group, the last
 * being the picture's own (its source).  A group no picture is left for is composed as a normal one, and counted.
 * Returns how many were so composed.
 */
static size_t
gpu_level_chain(
	struct paint_gpu *gpu,
	struct gpu_level *level)
{
	struct paint_gpu_command *command;
	struct paint_gpu_job *blended;
	struct paint_gpu_job *previous;
	size_t picture;
	size_t index;
	size_t given_up;

	previous = NULL;
	given_up = 0;
	for (index = 0; index < level->job.commands.count; index++) {
		command = wb_vector_at(&level->job.commands, index);
		if (command->kind != GPU_COMMAND_BLEND)
			continue;
		blended = wb_vector_at(&gpu->jobs, command->first);
		if (layer_take_temp(gpu, level->job.width, level->job.height, &picture) != 0) {
			wb_stats_add(WB_STAT_GPU_GROUP_DROPPED_COUNT, 1);
			blended->blend = 0;
			command->kind = GPU_COMMAND_LAYER;
			given_up++;
			continue;
		}

		/* The drawing so far is in the picture the last blend left, or (for the first) in the one taken now. */
		if (previous == NULL) {
			level->job.chained = 1;
			level->job.first = picture;
		} else {
			previous->next = picture;
		}
		blended->under = picture;
		blended->under_x = 0;
		blended->under_y = 0;
		blended->parent_width = level->job.width;
		blended->parent_height = level->job.height;
		previous = blended;
	}

	/* The last goes on in the picture's own. */
	if (previous != NULL)
		previous->next = level->job.source;

	/* Succeeded: the pictures are given. */
	return given_up;
}

/*
 * Marks the pictures still open as not to be kept: something inside the innermost was drawn without its filter or its
 * blend, and each of them holds it.  A later frame may have the room to draw it right.
 */
static void
gpu_levels_discard(
	struct gpu_stager *stager)
{
	size_t depth;

	/* Each open level's picture. */
	for (depth = 0; depth < stager->depth; depth++)
		layer_discard(stager->gpu, stager->nested[depth].job.layer);
}

/* Ends the group drawn as a picture that was opened last: its drawing is complete, and its parent composes it. */
static int
gpu_level_close(
	struct gpu_stager *stager)
{
	struct gpu_level *level;
	struct gpu_level *parent;
	struct paint_gpu *gpu;
	size_t given_up;
	int error;

	/* The instances left in the picture's last range. */
	gpu = stager->gpu;
	level = gpu_level_top(stager);
	error = gpu_level_flush(gpu, level);
	if (error != 0)
		return error;

	/* The groups inside that blend with its drawing so far take the pictures the drawing goes on in; a picture that holds one composed without its blend is not kept. */
	given_up = gpu_level_chain(gpu, level);
	if (given_up != 0)
		gpu_levels_discard(stager);

	/* The picture is closed; its job goes to the frame's. */
	stager->depth--;
	parent = gpu_level_top(stager);
	error = gpu_level_compose(gpu, parent, &level->job);
	memset(&level->job, 0, sizeof(level->job));
	return error;
}

/* Gives up the pictures still open (the staging failed), freeing what they hold. */
static void
gpu_stager_release(
	struct gpu_stager *stager)
{
	/* Each open level's commands. */
	while (stager->depth > 0) {
		layer_job_release(&stager->nested[stager->depth - 1U].job);
		stager->depth--;
	}
}

/* Frees the jobs of the last frame and the commands of the frame, leaving them empty. */
static void
gpu_jobs_release(
	struct paint_gpu *gpu)
{
	size_t index;

	/* Each job's commands. */
	for (index = 0; index < gpu->jobs.count; index++)
		layer_job_release(wb_vector_at(&gpu->jobs, index));
	wb_vector_clear(&gpu->jobs);
	wb_vector_clear(&gpu->commands);
}

/* Starts fading the items up to end by an opacity (those nested deeper than the frame keeps are faded by what is around them). */
static void
gpu_fade_open(
	struct gpu_stager *stager,
	size_t end,
	float fade)
{
	/* The room is as deep as the clips'. */
	if (stager->fade_count >= PAINT_CLIP_DEPTH)
		return;
	stager->fades[stager->fade_count].end = end;
	stager->fades[stager->fade_count].fade = fade;
	stager->fade_count++;
}

/*
 * Opens a transformed or filtered group (one the page draws turned or with
 * filters) as a picture of its own: the picture is the group's rectangle,
 * grown by as far as its filters spread it and a pixel wider on each side,
 * drawn unturned at one texel to a pixel (fewer for a wide blur, whose
 * picture needs no more, and for one that has no room otherwise); its key is looked up, and a picture
 * kept is only composed.  The group's items are staged in the picture's
 * coordinates by the walk that follows (a level is opened for them); the
 * passes of its filters are made here.
 *
 * group is the group's item in the current level's coordinates and group_scroll how far up the level's items
 * are scrolled (the page's scroll of the item; 0 in a picture).  outcome says what the caller does with the
 * group: GPU_LAYER_OPENED (stage its items now), GPU_LAYER_DONE (the picture is kept: skip its items),
 * GPU_LAYER_SKIP (it draws nothing: skip its items), GPU_LAYER_FLAT (draw its items as they are; never
 * for a turned or filtered group, whose items would be out of place or show what the filters hide) or GPU_LAYER_APART
 * (such a group that no picture can be had for: the CPU renderer draws it, whether it is in the page or inside a
 * picture).
 * Returns 0, or an errno (the host is out of memory).
 */
static int
gpu_stage_layer(
	struct gpu_stager *stager,
	size_t index,
	size_t end,
	const struct paint_item *group,
	layout_unit group_scroll,
	int *outcome)
{
	struct gpu_key_context context;
	struct layer_key_input input;
	struct paint_gpu_job job;
	struct paint_gpu *gpu;
	struct gpu_instance box;
	struct gpu_level *parent;
	struct gpu_level *level;
	const struct paint_clip *clip;
	layout_unit shift_x;
	layout_unit shift_y;
	float map[8];
	float inverse[9];
	float drawn[4];
	float mapped[4];
	float origin_x;
	float origin_y;
	float determinant;
	float corner_x[4];
	float corner_y[4];
	float rect_left;
	float rect_top;
	float rect_right;
	float rect_bottom;
	float left;
	float top;
	float right;
	float bottom;
	float mapped_x;
	float mapped_y;
	float box_left;
	float box_top;
	float box_right;
	float box_bottom;
	uint64_t key;
	int64_t started;
	size_t layer;
	uint32_t scale;
	uint32_t limit;
	uint32_t texel_width;
	uint32_t texel_height;
	int bounds_x;
	int bounds_y;
	int bounds_right;
	int bounds_bottom;
	int grow_left;
	int grow_top;
	int grow_right;
	int grow_bottom;
	int source_x;
	int source_y;
	int source_right;
	int source_bottom;
	int width;
	int height;
	int cached;
	int text;
	int cut;
	int divides;
	int found;
	unsigned trimmed;
	int filtered;
	int programmed;
	int keep;
	int apart;
	int error;
	int k;

	/* The time of the group's opening is counted with the groups'. */
	started = wb_stats_now_us();
	gpu = stager->gpu;
	parent = gpu_level_top(stager);
	clip = paint_clips_top(&parent->clips);
	*outcome = GPU_LAYER_SKIP;

	/* A group that holds nothing draws nothing: it takes no picture from the groups that do (a <filter>'s program may draw from nothing). */
	programmed = paint_filters_programmed(group->filters, group->filter_count);
	if ((group->width <= 0 || group->height <= 0) && !programmed)
		return 0;

	/* The map about its origin, as the CPU renderer reads it (a group that only filters does not move what it holds); one that turns the group to a line draws nothing. */
	memset(map, 0, sizeof(map));
	map[0] = 1.0f;
	map[3] = 1.0f;
	origin_x = 0.0f;
	origin_y = 0.0f;
	if (group->transformed) {
		paint_map_pixels(group, map);
		origin_x = layout_to_px(group->map_x);
		origin_y = layout_to_px(group->map_y - group_scroll);
	}
	determinant = map[0] * map[3] - map[1] * map[2];
	divides = paint_map_divides(map);
	if (divides) {
		found = paint_map_inverse(map, inverse);
		if (!found)
			return 0;
	} else if (fabsf(determinant) < 1e-6f) {
		return 0;
	}

	/* The filters spread the group's pixels past its rectangle: it grows by how far, before it is mapped. */
	filtered = gpu_group_filtered(group);

	/* A group that keeps its texels when room is short: a filtered one, and one of the page that blends or isolates what it holds (the CPU renderer draws it sharp). */
	keep = filtered || (stager->depth == 0 && (group->blend != 0 || group->isolate));

	/* A group that must not be drawn flat: those, and any that is turned. */
	apart = keep || group->transformed;
	grow_left = 0;
	grow_top = 0;
	grow_right = 0;
	grow_bottom = 0;
	if (filtered)
		layer_filter_outset(group->filters, group->filter_count, 1, &grow_left, &grow_top, &grow_right, &grow_bottom);

	/* The group's rectangle, grown, and where its corners go. */
	rect_left = layout_to_px(group->x) - (float)grow_left;
	rect_top = layout_to_px(group->y - group_scroll) - (float)grow_top;
	rect_right = layout_to_px(group->x + group->width) + (float)grow_right;
	rect_bottom = layout_to_px(group->y - group_scroll + group->height) + (float)grow_bottom;
	if (rect_right <= rect_left || rect_bottom <= rect_top)
		return 0;
	corner_x[0] = rect_left;
	corner_y[0] = rect_top;
	corner_x[1] = rect_right;
	corner_y[1] = rect_top;
	corner_x[2] = rect_left;
	corner_y[2] = rect_bottom;
	corner_x[3] = rect_right;
	corner_y[3] = rect_bottom;
	left = 0.0f;
	top = 0.0f;
	right = 0.0f;
	bottom = 0.0f;
	trimmed = 0U;
	if (divides) {
		/* In perspective, the rectangle is cut to what is before the viewer, and its cut corners bound where it goes. */
		drawn[0] = rect_left - origin_x;
		drawn[1] = rect_top - origin_y;
		drawn[2] = rect_right - origin_x;
		drawn[3] = rect_bottom - origin_y;
		found = paint_map_cut(map, drawn);
		if (!found)
			return 0;
		paint_map_bounds(map, drawn, mapped);
		left = origin_x + mapped[0];
		top = origin_y + mapped[1];
		right = origin_x + mapped[2];
		bottom = origin_y + mapped[3];

		/* The sides the cut moved: the picture stops at them. */
		if (drawn[0] > rect_left - origin_x)
			trimmed |= GPU_TRIM_LEFT;
		if (drawn[1] > rect_top - origin_y)
			trimmed |= GPU_TRIM_TOP;
		if (drawn[2] < rect_right - origin_x)
			trimmed |= GPU_TRIM_RIGHT;
		if (drawn[3] < rect_bottom - origin_y)
			trimmed |= GPU_TRIM_BOTTOM;
		rect_left = origin_x + drawn[0];
		rect_top = origin_y + drawn[1];
		rect_right = origin_x + drawn[2];
		rect_bottom = origin_y + drawn[3];
	} else {
		for (k = 0; k < 4; k++) {
			mapped_x = origin_x + map[0] * (corner_x[k] - origin_x) + map[2] * (corner_y[k] - origin_y);
			mapped_y = origin_y + map[1] * (corner_x[k] - origin_x) + map[3] * (corner_y[k] - origin_y);
			if (k == 0 || mapped_x < left)
				left = mapped_x;
			if (k == 0 || mapped_x > right)
				right = mapped_x;
			if (k == 0 || mapped_y < top)
				top = mapped_y;
			if (k == 0 || mapped_y > bottom)
				bottom = mapped_y;
		}
	}

	box_left = left;
	box_top = top;
	box_right = right;
	box_bottom = bottom;

	/* Where it is seen: the whole pixels the mapped rectangle touches, inside the clip and the target. */
	bounds_x = (int)floorf(left);
	bounds_y = (int)floorf(top);
	bounds_right = (int)ceilf(right);
	bounds_bottom = (int)ceilf(bottom);
	if (bounds_x < (int)floorf(clip->left))
		bounds_x = (int)floorf(clip->left);
	if (bounds_y < (int)floorf(clip->top))
		bounds_y = (int)floorf(clip->top);
	if (bounds_right > (int)ceilf(clip->right))
		bounds_right = (int)ceilf(clip->right);
	if (bounds_bottom > (int)ceilf(clip->bottom))
		bounds_bottom = (int)ceilf(clip->bottom);
	if (bounds_x < 0)
		bounds_x = 0;
	if (bounds_y < 0)
		bounds_y = 0;
	if (bounds_right > (int)parent->extent.width)
		bounds_right = (int)parent->extent.width;
	if (bounds_bottom > (int)parent->extent.height)
		bounds_bottom = (int)parent->extent.height;
	if (bounds_right <= bounds_x || bounds_bottom <= bounds_y)
		return 0;

	/* A picture inside pictures this deep, or one whose filters the device cannot make, is not made: the group is drawn as it is, or (its turn or its filters would be lost) apart. */
	if (stager->depth >= PAINT_GPU_LAYER_DEPTH || !layer_filters_ready(gpu, group->filters, group->filter_count)) {
		gpu_layer_fallback(apart, outcome);
		return 0;
	}

	/* The rooms for the levels of the staging are made when the first picture is to be drawn. */
	if (gpu->levels == NULL) {
		gpu->levels = malloc(PAINT_GPU_LAYER_DEPTH * sizeof(struct gpu_level));
		if (gpu->levels == NULL)
			return ENOMEM;
	}
	stager->nested = gpu->levels;

	/*
	 * The group's picture: its rectangle and a pixel around it, so that it is the same wherever the page scrolls it
	 * or whatever map is put on it.  One too large (or much larger than the target) is cut to the part that is seen
	 * (cut), and one that no picture can be had for is tried cut, then with fewer texels, up to limit pixels a texel.
	 */
	cut = 0;
	scale = 1U;

	/*
	 * Fewer texels are for a group whose blur hides them, for one that only turns (it is drawn in every frame as it
	 * turns, which the CPU renderer is slow at) and for one filtered inside a picture.  Any other group keeps its
	 * texels: the CPU renderer draws it sharp.
	 */
	limit = 1U;
	if (filtered)
		limit = layer_filter_scale(group->filters, group->filter_count, LAYER_SCALE_SIGMA_LEAST);
	if ((!keep && group->transformed) || (filtered && stager->depth > 0))
		limit = LAYER_SCALE_MAX;
retry:
	source_x = (trimmed & GPU_TRIM_LEFT) != 0U ? (int)ceilf(rect_left) : (int)floorf(rect_left) - 1;
	source_y = (trimmed & GPU_TRIM_TOP) != 0U ? (int)ceilf(rect_top) : (int)floorf(rect_top) - 1;
	source_right = (trimmed & GPU_TRIM_RIGHT) != 0U ? (int)floorf(rect_right) : (int)ceilf(rect_right) + 1;
	source_bottom = (trimmed & GPU_TRIM_BOTTOM) != 0U ? (int)floorf(rect_bottom) : (int)ceilf(rect_bottom) + 1;
	width = source_right - source_x;
	height = source_bottom - source_y;
	if (width <= 0 || height <= 0)
		return 0;
	if (!cut && (width > (int)(PAINT_GPU_LAYER_WHOLE * scale) || height > (int)(PAINT_GPU_LAYER_WHOLE * scale) ||
	    (double)width * (double)height > 4.0 * (double)(scale * scale) * (double)parent->extent.width * (double)parent->extent.height))
		cut = 1;
	if (cut) {
		/* The visible pixels put back by the map's inverse, cut to the rectangle, as wide again as the filters take pixels from. */
		if (divides) {
			/* In perspective, the whole cut rectangle: the corners put back do not bound it where the division turns. */
			left = rect_left;
			top = rect_top;
			right = rect_right;
			bottom = rect_bottom;
		} else {
			corner_x[0] = (float)bounds_x;
			corner_y[0] = (float)bounds_y;
			corner_x[1] = (float)bounds_right;
			corner_y[1] = (float)bounds_y;
			corner_x[2] = (float)bounds_x;
			corner_y[2] = (float)bounds_bottom;
			corner_x[3] = (float)bounds_right;
			corner_y[3] = (float)bounds_bottom;
			for (k = 0; k < 4; k++) {
				mapped_x = origin_x + (map[3] * (corner_x[k] - origin_x) - map[2] * (corner_y[k] - origin_y)) / determinant;
				mapped_y = origin_y + (map[0] * (corner_y[k] - origin_y) - map[1] * (corner_x[k] - origin_x)) / determinant;
				if (k == 0 || mapped_x < left)
					left = mapped_x;
				if (k == 0 || mapped_x > right)
					right = mapped_x;
				if (k == 0 || mapped_y < top)
					top = mapped_y;
				if (k == 0 || mapped_y > bottom)
					bottom = mapped_y;
			}
			left -= (float)grow_right;
			top -= (float)grow_bottom;
			right += (float)grow_left;
			bottom += (float)grow_top;
			if (left < rect_left)
				left = rect_left;
			if (top < rect_top)
				top = rect_top;
			if (right > rect_right)
				right = rect_right;
			if (bottom > rect_bottom)
				bottom = rect_bottom;
		}
		if (right <= left || bottom <= top)
			return 0;
		/* In perspective, the whole cut rectangle is taken already (source_x and the rest). */
		if (!divides) {
			source_x = (int)floorf(left) - 1;
			source_y = (int)floorf(top) - 1;
			source_right = (int)ceilf(right) + 1;
			source_bottom = (int)ceilf(bottom) + 1;
		}
		width = source_right - source_x;
		height = source_bottom - source_y;

		/* Still large: a wide blur needs few texels (a group that fits keeps them, as lines thinner than a texel would change their strength). */
		if (filtered && scale == 1U && (width > (int)PAINT_GPU_LAYER_WHOLE || height > (int)PAINT_GPU_LAYER_WHOLE))
			scale = layer_filter_scale(group->filters, group->filter_count, LAYER_SCALE_SIGMA);

		/* Larger than a picture can be: it is drawn with fewer texels, or another way. */
		while (scale < limit && (width > (int)(PAINT_GPU_LAYER_EDGE * scale) || height > (int)(PAINT_GPU_LAYER_EDGE * scale)))
			scale *= 2U;
		if (width > (int)(PAINT_GPU_LAYER_EDGE * scale) || height > (int)(PAINT_GPU_LAYER_EDGE * scale)) {
			gpu_layer_fallback(apart, outcome);
			return 0;
		}
	}

	/* The picture's texels, and the pixels they stand for (whole texels). */
	texel_width = ((uint32_t)width + scale - 1U) / scale;
	texel_height = ((uint32_t)height + scale - 1U) / scale;
	width = (int)(texel_width * scale);
	height = (int)(texel_height * scale);

	/* What the group's items are shifted by: the picture's top left, and the scroll (the CPU renderer draws a turned group's items at the group's scroll). */
	shift_x = parent->shift_x + layout_from_px((float)source_x);
	shift_y = parent->shift_y + layout_from_px((float)source_y) + group_scroll;

	/* The key: what the picture is drawn from, the group's place and map left out. */
	memset(&input, 0, sizeof(input));
	input.origin_x = (int)(shift_x / LAYOUT_UNIT);
	input.origin_y = 0;
	input.width = texel_width;
	input.height = texel_height;
	input.scale = 1.0f / (float)scale;
	input.scroll_y = shift_y;
	input.video_serial = gpu_key_video;
	context.video = &stager->inner;
	context.shift_y = shift_y;
	input.context = &context;
	input.turned = group->transformed;
	input.budget = stager->list->budget;
	key = layer_key(stager->list, index, end, &input, &text);

	/* The picture: the kept one of the key, or one to draw. */
	error = layer_take(gpu, key, texel_width, texel_height, text, &layer, &cached);
	if (error != 0) {
		/* A smaller picture may have room. */
		if (error == ENOMEM && gpu_layer_smaller(gpu, filtered, limit, &cut, &scale))
			goto retry;

		/* No picture is to be had (none room, or pictures are off): the group is drawn as it is, or (its turn or its filters would be lost) apart.  The frame is not drawn again from its record, as a later frame may have the room. */
		if (error == ENOMEM)
			gpu->layer_short = 1;
		gpu->replay_blocked = 1;
		gpu_layer_fallback(apart, outcome);

		/* Inside a picture, a group drawn flat for lack of room leaves the pictures around it not to be kept. */
		if (*outcome == GPU_LAYER_FLAT && stager->depth > 0) {
			wb_stats_add(WB_STAT_GPU_GROUP_DROPPED_COUNT, 1);
			gpu_levels_discard(stager);
		}
		return 0;
	}

	/* How the picture is composed over its parent. */
	memset(&job, 0, sizeof(job));
	wb_vector_init(&job.commands, sizeof(struct paint_gpu_command));
	wb_vector_init(&job.stages, sizeof(struct paint_gpu_stage));
	job.layer = layer;
	job.source = layer;
	job.cached = cached;
	job.key = key;
	job.text = text;
	job.group = index;
	job.group_end = end;
	job.origin_x = source_x;
	job.origin_y = source_y;
	job.width = texel_width;
	job.height = texel_height;
	job.scale = scale;
	job.fade = 1.0f;
	if (group->faded)
		job.fade = group->fade;
	if (programmed) {
		/* A <filter>'s program is measured from its box's border box. */
		job.filter_origin[0] = layout_to_px(group->x + group->filter_x) - (float)source_x;
		job.filter_origin[1] = layout_to_px(group->y + group->filter_y - group_scroll) - (float)source_y;
	}
	for (k = 0; k < 8; k++)
		job.map[k] = map[k];
	job.map_x = origin_x;
	job.map_y = origin_y;
	job.scissor[0] = bounds_x;
	job.scissor[1] = bounds_y;
	job.scissor[2] = bounds_right;
	job.scissor[3] = bounds_bottom;
	memset(&box, 0, sizeof(box));
	box.rect[0] = box_left;
	box.rect[1] = box_top;
	box.rect[2] = box_right;
	box.rect[3] = box_bottom;
	gpu_round(&box, clip);
	for (k = 0; k < 4; k++) {
		job.clip[k] = box.clip[k];
		job.radius_x[k] = box.radius_x[k];
		job.radius_y[k] = box.radius_y[k];
	}
	job.edges[0] = clip->left;
	job.edges[1] = clip->top;
	job.edges[2] = clip->right;
	job.edges[3] = clip->bottom;

	/*
	 * How it blends with what is under it.  In the page, a mode that reads the pixels under it copies them out where
	 * the frame is divided, into a picture of the part it covers; in a picture, the picture's closing gives it the
	 * pictures it reads and leaves.
	 */
	job.blend = group->blend;
	if (group->blend > PAINT_BLEND_PLUS_LIGHTER && stager->depth == 0) {
		error = layer_take_temp(gpu, (uint32_t)(bounds_right - bounds_x), (uint32_t)(bounds_bottom - bounds_y), &job.under);
		if (error != 0) {
			if (error == ENOMEM)
				gpu->layer_short = 1;
			layer_job_release(&job);
			layer_give_back(gpu, layer);
			gpu->replay_blocked = 1;
			gpu_layer_fallback(1, outcome);
			return 0;
		}
		job.under_x = bounds_x;
		job.under_y = bounds_y;
		job.grab[0] = bounds_x;
		job.grab[1] = bounds_y;
		job.grab[2] = bounds_right - bounds_x;
		job.grab[3] = bounds_bottom - bounds_y;
		gpu->replay_blocked = 1;
	}

	/* The passes of its filters, and the pictures they use. */
	if (filtered) {
		error = layer_filters(gpu, &job, group->filters, group->filter_count, group->transformed);
		if (error != 0) {
			/* The filters cannot be made: the pictures it took are given back, and the group is drawn another way. */
			layer_job_release(&job);
			layer_give_back(gpu, layer);
			if (job.blend > PAINT_BLEND_PLUS_LIGHTER && stager->depth == 0)
				layer_give_back(gpu, job.under);

			/*
			 * A smaller picture leaves more room for the passes, and its shadow's fits the largest picture.  One
			 * a count of the frame's refused would be refused at any size, so the frame's smaller filters keep
			 * their room.
			 */
			if (!job.over_count && (error == ENOMEM || error == EINVAL) && gpu_layer_smaller(gpu, filtered, limit, &cut, &scale))
				goto retry;
			if (error == ENOMEM)
				gpu->layer_short = 1;
			gpu_layer_fallback(apart, outcome);
			return 0;
		}
	}

	/* What the parent staged so far is drawn before the composition. */
	error = gpu_level_flush(gpu, parent);
	if (error != 0) {
		layer_job_release(&job);
		return error;
	}

	/* A picture kept is only composed. */
	if (cached) {
		wb_stats_add(WB_STAT_GPU_LAYER_HITS_COUNT, 1);
		*outcome = GPU_LAYER_DONE;
		error = gpu_level_compose(gpu, parent, &job);
		wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);
		return error;
	}

	/* Otherwise its items are staged next, in a level of their own (a frame that draws a picture is not drawn again). */
	gpu->replay_blocked = 1;
	wb_stats_add(WB_STAT_GPU_LAYER_RENDERS_COUNT, 1);
	wb_stats_add(WB_STAT_GPU_GROUP_COUNT, 1);
	level = &stager->nested[stager->depth];
	paint_clips_init(&level->clips, width, height);
	level->job = job;
	level->commands = &level->job.commands;
	level->range = gpu->staged.count;
	level->end = end;
	level->shift_x = shift_x;
	level->shift_y = shift_y;
	level->extent.width = (uint32_t)width;
	level->extent.height = (uint32_t)height;
	level->video = &stager->inner;
	stager->depth++;
	*outcome = GPU_LAYER_OPENED;
	wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);

	/* Succeeded: the group's items are staged in its picture. */
	return 0;
}

/*
 * Finds the pixels of an item's rectangle (as the box's edges snap), cut to a clip and the target; reports whether any
 * is left.  The CPU renderer finds the same (software_region): a backdrop changes the part cut to the clip and reads the
 * whole rectangle within the target.
 */
static int
gpu_region(
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	VkExtent2D extent,
	int *first_x,
	int *first_y,
	int *width,
	int *height)
{
	float left;
	float top;
	float right;
	float bottom;
	int last_x;
	int last_y;

	left = layout_to_px(item->x);
	top = layout_to_px(item->y - scroll_y);
	right = layout_to_px(item->x + item->width);
	bottom = layout_to_px(item->y - scroll_y + item->height);
	if (clip != NULL) {
		if (left < clip->left)
			left = clip->left;
		if (top < clip->top)
			top = clip->top;
		if (right > clip->right)
			right = clip->right;
		if (bottom > clip->bottom)
			bottom = clip->bottom;
	}
	*first_x = (int)floorf(left + 0.5f);
	*first_y = (int)floorf(top + 0.5f);
	last_x = (int)floorf(right + 0.5f);
	last_y = (int)floorf(bottom + 0.5f);
	if (*first_x < 0)
		*first_x = 0;
	if (*first_y < 0)
		*first_y = 0;
	if (last_x > (int)extent.width)
		last_x = (int)extent.width;
	if (last_y > (int)extent.height)
		last_y = (int)extent.height;
	*width = last_x - *first_x;
	*height = last_y - *first_y;
	if (*width <= 0 || *height <= 0) {
		*width = 0;
		*height = 0;
		return 0;
	}
	return 1;
}

/* Tells whether a rectangle (widened by a pixel for the pixels its edges touch) meets the part of the target a backdrop reads. */
static int
gpu_backdrop_meets(
	float left,
	float top,
	float right,
	float bottom,
	const int grab[4])
{
	/* Wholly to the left or to the right of the part: it does not meet. */
	if (floorf(left) - 1.0f >= (float)(grab[0] + grab[2]) || ceilf(right) + 1.0f <= (float)grab[0])
		return 0;

	/* Wholly above or below the part: it does not meet. */
	if (floorf(top) - 1.0f >= (float)(grab[1] + grab[3]) || ceilf(bottom) + 1.0f <= (float)grab[1])
		return 0;

	/* Succeeded: it meets the part. */
	return 1;
}

/*
 * The key of a backdrop's filtered picture: its filters and the part of the target it reads (grab), and what the
 * page staged so far draws there (the instances that meet it, the images' serials, the pictures and backdrops
 * composed there by what makes them).  0 when that cannot be said (a picture that is not kept is drawn there).
 */
static uint64_t
gpu_backdrop_key(
	const struct gpu_stager *stager,
	const struct paint_item *item,
	const int grab[4])
{
	const struct paint_gpu *gpu;
	const struct wb_vector *commands;
	const struct paint_gpu_command *command;
	const struct gpu_instance *instance;
	const struct paint_gpu_job *job;
	const struct paint_gpu_texture *texture;
	uint64_t hash;
	uint64_t serial;
	size_t index;
	size_t at;
	size_t met;
	int meets;
	int named;

	/* What is drawn before it is the commands of the page so far, from the first. */
	gpu = stager->gpu;
	commands = stager->page.commands;
	met = 0;
	hash = layer_key_backdrop(item->filters, item->filter_count, grab, paint_canvas_pixel(stager->list->canvas_color), gpu->atlas_generation);
	for (index = 0; index < commands->count; index++) {
		command = wb_vector_at(commands, index);

		/* A picture composed there: what makes it and where it is composed. */
		if (command->kind == GPU_COMMAND_LAYER || command->kind == GPU_COMMAND_BACKDROP || command->kind == GPU_COMMAND_BLEND) {
			job = wb_vector_at(&gpu->jobs, command->first);
			if (!gpu_backdrop_meets((float)job->scissor[0], (float)job->scissor[1], (float)job->scissor[2], (float)job->scissor[3], grab))
				continue;

			/* A picture that is not kept cannot be named, so neither can what is drawn over it. */
			named = paint_damage_job_hash(gpu, job, &hash);
			if (!named)
				return 0;
			continue;
		}

		/* A range or an image: the instances that meet the part (the atlas holds their pixels while its generation stays). */
		meets = 0;
		for (at = command->first; at < command->first + command->count; at++) {
			instance = wb_vector_at(&gpu->staged, at);
			if (!gpu_backdrop_meets(instance->rect[0], instance->rect[1], instance->rect[2], instance->rect[3], grab))
				continue;

			/* So many instances meet it that naming them costs more than drawing the picture again. */
			met++;
			if (met > GPU_BACKDROP_KEY_INSTANCES)
				return 0;

			/* The kind of the command is named once, before the first instance of it. */
			if (!meets)
				hash = layer_key_mix(hash, &command->kind, sizeof(command->kind));
			meets = 1;
			hash = layer_key_mix_words(hash, instance, sizeof(*instance));
		}

		/* An image's pixels are named by the serial of its texture. */
		if (meets && command->kind == GPU_COMMAND_IMAGE) {
			texture = wb_vector_at(&gpu->textures->table, command->texture);
			hash = layer_key_mix(hash, &texture->serial, sizeof(texture->serial));
		}

		/* A video's by the number of the picture in its planes. */
		if (meets && command->kind == GPU_COMMAND_VIDEO) {
			serial = video_gpu_serial(gpu, command->texture);
			hash = layer_key_mix(hash, &serial, sizeof(serial));
		}
	}

	/* Succeeded: the key. */
	return hash;
}

/*
 * Stages a backdrop filter of the page: its job divides the frame there (what is drawn so far is copied out, filtered
 * in pictures and drawn over itself again by the item's opacity and shape).  outcome is GPU_LAYER_DONE when it is
 * staged or draws nothing, and GPU_LAYER_APART when it cannot be drawn this way (the target cannot be copied out of,
 * the rectangle is larger than a picture, no picture is to be had): the CPU renderer draws it.
 * Returns 0, or an errno (the host is out of memory).
 */
static int
gpu_stage_backdrop(
	struct gpu_stager *stager,
	const struct paint_item *item,
	layout_unit item_scroll,
	const struct paint_clip *clip,
	int *outcome)
{
	struct paint_gpu_job job;
	struct gpu_instance box;
	struct paint_gpu *gpu;
	int64_t started;
	float alpha;
	int first_x;
	int first_y;
	int width;
	int height;
	int read_x;
	int read_y;
	int read_width;
	int read_height;
	int grab[4];
	uint64_t key;
	size_t seen;
	int corner;
	int error;

	/* What it changes is the pixels cut to the clip; what its filters read is the whole rectangle within the target. */
	started = wb_stats_now_us();
	gpu = stager->gpu;
	*outcome = GPU_LAYER_DONE;
	alpha = (float)(item->color >> 24) / 255.0f;
	if (alpha <= 0.0f || layer_backdrop_count(item->filters, item->filter_count) == 0)
		return 0;
	if (!gpu_region(item, item_scroll, clip, stager->page.extent, &first_x, &first_y, &width, &height))
		return 0;
	if (!gpu_region(item, item_scroll, NULL, stager->page.extent, &read_x, &read_y, &read_width, &read_height))
		return 0;

	/* The frame can be divided, and the rectangle fits a picture. */
	if (!gpu->target_copy || gpu->split_first == VK_NULL_HANDLE || !layer_backdrop_ready(gpu) ||
	    read_width > (int)PAINT_GPU_LAYER_EDGE || read_height > (int)PAINT_GPU_LAYER_EDGE) {
		wb_stats_add(WB_STAT_GPU_GROUP_APART_COUNT, 1);
		*outcome = GPU_LAYER_APART;
		return 0;
	}

	/* What the page drew so far is complete, and the picture of the filters is named by it: one the last frame had too is kept. */
	error = gpu_level_flush(gpu, &stager->page);
	if (error != 0)
		return error;

	/* The part of the target the filters read, and the key of what the picture is made of. */
	grab[0] = read_x;
	grab[1] = read_y;
	grab[2] = read_width;
	grab[3] = read_height;
	key = gpu_backdrop_key(stager, item, grab);

	/* This frame's keys are what the next frame looks for. */
	if (key != 0U && gpu->backdrop_now_count < PAINT_GPU_BACKDROP_SEEN)
		gpu->backdrop_now[gpu->backdrop_now_count++] = key;

	/* Only a key that the last frame had too is kept; the first time it is drawn and not kept. */
	for (seen = 0; key != 0U && seen < gpu->backdrop_seen_count; seen++) {
		if (gpu->backdrop_seen[seen] == key)
			break;
	}
	if (key != 0U && seen == gpu->backdrop_seen_count)
		key = 0U;

	/* The passes of its filters, in pictures of the rectangle's size. */
	memset(&job, 0, sizeof(job));
	wb_vector_init(&job.commands, sizeof(struct paint_gpu_command));
	wb_vector_init(&job.stages, sizeof(struct paint_gpu_stage));
	error = layer_backdrop(gpu, &job, item->filters, item->filter_count, (uint32_t)read_width, (uint32_t)read_height, key);
	if (error != 0) {
		layer_job_release(&job);
		wb_stats_add(WB_STAT_GPU_GROUP_APART_COUNT, 1);
		*outcome = GPU_LAYER_APART;
		return 0;
	}

	/* Where the pixels come from, and where the filtered ones go: the part cut to the clip, composed with no map. */
	job.grab[0] = read_x;
	job.grab[1] = read_y;
	job.grab[2] = read_width;
	job.grab[3] = read_height;
	job.origin_x = first_x;
	job.origin_y = first_y;
	job.width = (uint32_t)width;
	job.height = (uint32_t)height;
	job.scale = 1U;
	job.fade = 1.0f;
	job.part_x = first_x - read_x;
	job.part_y = first_y - read_y;
	job.map[0] = 1.0f;
	job.map[3] = 1.0f;
	job.scissor[0] = first_x;
	job.scissor[1] = first_y;
	job.scissor[2] = first_x + width;
	job.scissor[3] = first_y + height;
	job.opacity = alpha;

	/* The clip's rounded corners cut the composition; the item's own corners cover it (its edges snapped to pixels). */
	memset(&box, 0, sizeof(box));
	box.rect[0] = (float)first_x;
	box.rect[1] = (float)first_y;
	box.rect[2] = (float)(first_x + width);
	box.rect[3] = (float)(first_y + height);
	gpu_round(&box, clip);
	for (corner = 0; corner < 4; corner++) {
		job.clip[corner] = box.clip[corner];
		job.radius_x[corner] = box.radius_x[corner];
		job.radius_y[corner] = box.radius_y[corner];
	}
	if (item->rounded) {
		job.shape[0] = floorf(layout_to_px(item->x) + 0.5f);
		job.shape[1] = floorf(layout_to_px(item->y - item_scroll) + 0.5f);
		job.shape[2] = floorf(layout_to_px(item->x + item->width) + 0.5f);
		job.shape[3] = floorf(layout_to_px(item->y - item_scroll + item->height) + 0.5f);
		for (corner = 0; corner < 4; corner++) {
			job.shape_x[corner] = layout_to_px(item->radius[corner][0]);
			job.shape_y[corner] = layout_to_px(item->radius[corner][1]);
		}
	}

	/* It divides the frame there (a picture kept is composed, and the frame is not divided). */
	if (job.cached)
		wb_stats_add(WB_STAT_GPU_BACKDROP_HITS_COUNT, 1);
	error = gpu_level_compose(gpu, &stager->page, &job);
	if (error != 0)
		return error;
	wb_stats_add(WB_STAT_GPU_BACKDROP_COUNT, 1);
	wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);

	/* Succeeded: the backdrop is staged. */
	return 0;
}

/*
 * Finds the last item of the page that covers the whole target with opaque
 * pixels: what is painted before it is not seen.  Only a plain rectangle and
 * a video count, outside groups (whatever a group does to what it holds), with
 * no rounded corner of their own or of their clips.  Returns 0 when there is
 * none (or it is the first item).
 */
static size_t
gpu_stage_cover(
	const struct paint_list *list,
	const struct paint_scroll *scroll,
	VkExtent2D extent)
{
	struct paint_clips clips;
	const struct paint_clip *clip;
	const struct paint_item *item;
	layout_unit item_scroll;
	size_t cover;
	size_t index;
	size_t span;

	paint_clips_init(&clips, (int)extent.width, (int)extent.height);
	cover = 0;
	span = 0;
	for (index = 0; index < list->items.count; index++) {
		/* A run of items that draws only above or below the target covers nothing of it, and is passed over. */
		if (list->spans != NULL) {
			while (span < list->span_count && list->spans[span].end <= index)
				span++;
			if (span < list->span_count && list->spans[span].first == index && gpu_span_away(list, &list->spans[span], scroll, 0.0f, (float)extent.height)) {
				index = list->spans[span].end - 1U;
				continue;
			}
		}
		item = wb_vector_at(&list->items, index);

		/* A group is passed over whole (its clips end inside it). */
		if (item->kind == PAINT_GROUP) {
			index = paint_group_end(list, index, list->items.count);
			continue;
		}
		if (item->kind == PAINT_CLIP) {
			paint_clips_push(&clips, item, paint_item_scroll(scroll, item));
			continue;
		}
		if (item->kind == PAINT_UNCLIP) {
			paint_clips_pop(&clips);
			continue;
		}

		/* An opaque rectangle, or an opaque video (a hole in the page, the video's picture or black). */
		if (item->kind != PAINT_RECT && item->kind != PAINT_VIDEO)
			continue;
		if (item->masking || item->rounded || item->shadow != NULL || item->color >> 24 != 0xffU)
			continue;

		/* The whole target is in it and in the clips. */
		item_scroll = paint_item_scroll(scroll, item);
		clip = paint_clips_top(&clips);
		if (layout_to_px(item->x) > 0.0f || layout_to_px(item->y - item_scroll) > 0.0f ||
		    layout_to_px(item->x + item->width) < (float)extent.width || layout_to_px(item->y - item_scroll + item->height) < (float)extent.height)
			continue;
		if (clip->round_count != 0 || clip->left > 0.0f || clip->top > 0.0f || clip->right < (float)extent.width || clip->bottom < (float)extent.height)
			continue;
		cover = index;
	}

	/* Succeeded: the item, or none. */
	return cover;
}

/*
 * Tells whether two scenes draw the same picture at a scroll (as struct
 * paint_scroll has it) into a target of a size (1): the items a drawing
 * looks at are the same, in the same order, from the last one that covers
 * the target on, the runs above and below the target passed over.  What
 * differs only under the cover or off the target is not seen.  left_roll and
 * right_roll are where each list's rolled scroller is drawn scrolled to.  0
 * when they differ, or when it cannot be told.
 */
int
paint_scene_alike(
	const struct paint_scene *left,
	const struct paint_scene *right,
	layout_unit scroll_y,
	layout_unit pin_scroll,
	layout_unit left_roll,
	layout_unit right_roll,
	unsigned width,
	unsigned height)
{
	const struct paint_list *lists[2];
	const struct paint_list *list;
	const struct paint_item *items[2];
	struct paint_scroll scrolls[2];
	VkExtent2D extent;
	layout_unit moved[2];
	size_t at[2];
	size_t spans[2];
	int groups;
	int side;

	/* The same canvas and font files. */
	if (left->list.canvas_color != right->list.canvas_color || memcmp(left->faces, right->faces, sizeof(left->faces)) != 0 ||
	    memcmp(left->adjust, right->adjust, sizeof(left->adjust)) != 0)
		return 0;

	/* Each list from the item that covers the target, at the scroll of its own pins. */
	lists[0] = &left->list;
	lists[1] = &right->list;
	extent.width = width;
	extent.height = height;
	for (side = 0; side < 2; side++) {
		scrolls[side].scroll_y = scroll_y;
		scrolls[side].pin_scroll = pin_scroll;
		scrolls[side].pins = lists[side]->pins;
		scrolls[side].pin_count = lists[side]->pin_count;
		scrolls[side].roll_y = side == 0 ? left_roll : right_roll;
		scrolls[side].roll_set = lists[side]->roll != 0U;
		at[side] = gpu_stage_cover(lists[side], &scrolls[side], extent);
		spans[side] = 0;
	}

	/* The items side by side (and so the groups they are in: a group may draw what it holds elsewhere). */
	groups = 0;
	for (;;) {
		/* The next item of each list that is not in a run off the target. */
		for (side = 0; side < 2; side++) {
			list = lists[side];
			for (; spans[side] < list->span_count && list->spans[spans[side]].first <= at[side]; spans[side]++) {
				if (list->spans[spans[side]].first == at[side] && gpu_span_away(list, &list->spans[spans[side]], &scrolls[side], 0.0f, (float)height))
					at[side] = list->spans[spans[side]].end;
			}
		}

		/* One list ends: the other ends too, or draws more. */
		if (at[0] >= lists[0]->items.count || at[1] >= lists[1]->items.count)
			return at[0] >= lists[0]->items.count && at[1] >= lists[1]->items.count;
		for (side = 0; side < 2; side++) {
			items[side] = wb_vector_at(&lists[side]->items, at[side]);
			moved[side] = paint_item_scroll(&scrolls[side], items[side]);
		}

		/* Both are off the target, or draw the same at the same place. */
		if ((groups != 0 || !gpu_item_away(items[0], moved[0], height) || !gpu_item_away(items[1], moved[1], height)) &&
		    (moved[0] != moved[1] || paint_items_differ(items[0], items[1], 0) != NULL))
			return 0;
		if (items[0]->kind == PAINT_GROUP)
			groups++;
		else if (items[0]->kind == PAINT_GROUP_END)
			groups--;
		at[0]++;
		at[1]++;
	}
}

/* Tells whether a rectangle or an image is wholly above or below a target of a height (a pixel of margin each way for the rounding). */
static int
gpu_item_away(
	const struct paint_item *item,
	layout_unit item_scroll,
	unsigned height)
{
	/* Others may draw beyond their rectangles. */
	if (item->kind != PAINT_RECT && item->kind != PAINT_IMAGE)
		return 0;
	return layout_to_px(item->y - item_scroll + item->height) < -1.0f || layout_to_px(item->y - item_scroll) > (float)height + 1.0f;
}

/* Turns a display list into the frame's instances; nonzero when the host ran out of memory. */
static int
gpu_stage(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video)
{
	struct paint_list budgeted;
	struct gpu_stager stager;
	struct gpu_level *level;
	struct paint_item shifted;
	const struct paint_item *item;
	const struct paint_item *used;
	layout_unit item_scroll;
	size_t index;
	size_t end;
	size_t whole;
	size_t cover;
	size_t span;
	size_t refused;
	int outcome;
	int skipped;
	int status;
	int apart;
	int holds;
	int only;
	int away;

	/* Starts the frame's instances, commands and jobs empty, and what a frame drawn again would need. */
	gpu->backdrop_now_count = 0;
	wb_vector_clear(&gpu->staged);
	gpu_jobs_release(gpu);
	wb_vector_clear(&gpu->replay_images);
	gpu->replay_blocked = 0;
	gpu->image_missing = 0;
	video_gpu_stage_begin(gpu);
	if (video != NULL)
		video->count = 0;

	/* The pipelines the url() programs of the list draw with are made first, so that the frame's answers about them are all the same. */
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP && !item->masked && paint_group_draws(item))
			layer_filters_prepare(gpu, item->filters, item->filter_count);
	}

	/*
	 * The url() programs the CPU will draw are decided in the frame's budget, made anew for each staging, on the frame's
	 * own copy of the list; a budget that cannot be made runs none.
	 */
	paint_budget_release(&gpu->budget);
	gpu->filters_left = 0U;
	budgeted = *list;
	budgeted.budget = &gpu->budget;
	list = &budgeted;
	(void)paint_budget_open(&gpu->budget, list, (int)extent.width, (int)extent.height, gpu_draws_program, gpu);

	/* The page is the first level, drawn into the target; the pictures of groups are opened above it. */
	stager.gpu = gpu;
	stager.list = list;
	stager.text = text;
	stager.scroll = scroll;
	stager.nested = NULL;
	stager.depth = 0;
	stager.fade_count = 0;
	memset(&stager.inner, 0, sizeof(stager.inner));
	if (video != NULL) {
		stager.inner.picture = video->picture;
		stager.inner.picture_context = video->picture_context;
		stager.inner.planes = video->planes;
	}
	level = &stager.page;
	paint_clips_init(&level->clips, (int)extent.width, (int)extent.height);
	level->commands = &gpu->commands;
	level->range = 0;
	level->end = 0;
	level->shift_x = 0;
	level->shift_y = 0;
	level->extent = extent;
	level->video = video;
	memset(&level->job, 0, sizeof(level->job));

	/* Each item in painting order, cut to the clips the list starts and ends; of those before the last that covers the target, only the clips count. */
	cover = gpu_stage_cover(list, scroll, extent);
	span = 0;
	for (index = 0; index < list->items.count; index++) {
		/* A run of the page's items that draws only above or below the target is passed over. */
		if (stager.depth == 0 && list->spans != NULL) {
			while (span < list->span_count && list->spans[span].end <= index)
				span++;
			if (span < list->span_count && list->spans[span].first == index && gpu_span_away(list, &list->spans[span], scroll, 0.0f, (float)extent.height)) {
				index = list->spans[span].end - 1U;
				continue;
			}
		}

		/* An item under the one that covers the target is not drawn (a group is passed over whole). */
		if (index < cover) {
			item = wb_vector_at(&list->items, index);
			if (item->kind == PAINT_GROUP)
				index = paint_group_end(list, index, list->items.count);
			if (item->kind != PAINT_CLIP && item->kind != PAINT_UNCLIP)
				continue;
		}

		/* The end of the group drawn as a picture that is open: the picture is complete. */
		if (stager.depth > 0 && index == gpu_level_top(&stager)->end) {
			while (stager.depth > 0 && index == gpu_level_top(&stager)->end) {
				status = gpu_level_close(&stager);
				if (status != 0)
					goto failed;
			}
			continue;
		}

		/* An item of the page at its scroll, or of a picture at the picture's coordinates (every item at the group's scroll, taken off with the picture's origin). */
		level = gpu_level_top(&stager);
		item = wb_vector_at(&list->items, index);
		while (stager.fade_count > 0 && index >= stager.fades[stager.fade_count - 1U].end)
			stager.fade_count--;

		/* A group's mask items are not drawn by the GPU: the CPU covers the group by them. */
		if (item->masking)
			continue;

		/* An item that draws only above or below the picture it is in is passed over (the picture's key leaves it out too). */
		if (stager.depth > 0) {
			away = layer_item_away(item, level->shift_y, (float)level->extent.height);
			if (away)
				continue;
		}
		used = item;
		item_scroll = 0;
		if (stager.depth == 0) {
			item_scroll = paint_item_scroll(scroll, item);
		} else {
			shifted = *item;
			shifted.x -= level->shift_x;
			shifted.y -= level->shift_y;
			if (item->kind == PAINT_GROUP) {
				shifted.map_x -= level->shift_x;
				shifted.map_y -= level->shift_y;
			}
			used = &shifted;
		}

		/* An item of a faded group that has no picture is faded itself. */
		if (stager.fade_count > 0) {
			if (used == item)
				shifted = *item;
			paint_item_fade(&shifted, stager.fades[stager.fade_count - 1U].fade);
			used = &shifted;
		}

		/* A clip starts. */
		if (item->kind == PAINT_CLIP) {
			paint_clips_push(&level->clips, used, item_scroll);
			continue;
		}

		/* The end of a clip. */
		if (item->kind == PAINT_UNCLIP) {
			paint_clips_pop(&level->clips);
			continue;
		}

		/*
		 * A group the page turns or filters is drawn as a picture of its own, which is composed turned and with its
		 * filters applied (a picture inside a picture is drawn the same way).  A group that changes nothing, or that
		 * holds a video a layer shows (the layer is a hole in the page, which a picture cannot make), or that has no
		 * room for a picture, is only its items.  A group of the page that holds a backdrop filter is drawn apart by the
		 * CPU renderer, which draws the page up to the backdrop inside it: a picture cannot.  So is one that blends in a way
		 * the device cannot compose.  A masked group, and a turned or filtered one that no picture can be had for (the device
		 * cannot draw its filters, pictures are too deep, too many or too large), is drawn apart too, inside a picture as in the
		 * page: only that group, the pictures around it staying the GPU's.
		 */
		if (item->kind == PAINT_GROUP) {
			if (!paint_group_draws(used))
				continue;
			end = paint_group_end(list, index, list->items.count);
			whole = end;
			holds = 0;
			if (gpu->draw_mode != PAINT_DRAW_NO_BACKDROP)
				holds = gpu_group_holds_backdrop(list, index, end + 1);
			apart = used->masked;
			if (stager.depth == 0 && (holds || gpu_group_holds_blend(gpu, list, index, end + 1)))
				apart = 1;

			/* A group that is not closed holds the items up to the list's last: the last one is not its end. */
			if (!apart && ((const struct paint_item *)wb_vector_at(&list->items, end))->kind != PAINT_GROUP_END)
				end = list->items.count;

			/* One that is a hole's, or that only fades and holds a backdrop filter, is its items, each faded. */
			only = paint_group_only_fades(used);
			if (paint_group_shows_layer(list, index, end, level->video) || (only && holds)) {
				gpu_fade_open(&stager, end, used->faded ? used->fade : 1.0f);
				continue;
			}
			gpu->layer_short = 0;
			if (!apart) {
				status = gpu_stage_layer(&stager, index, end, used, item_scroll, &outcome);
				if (status != 0)
					goto failed;
				if (outcome != GPU_LAYER_APART) {
					if (outcome == GPU_LAYER_DONE || outcome == GPU_LAYER_SKIP)
						index = end;
					else if (outcome == GPU_LAYER_OPENED && stager.fade_count > 0)
						gpu_fade_open(&stager, end, 1.0f);
					else if (outcome == GPU_LAYER_FLAT && used->faded)
						gpu_fade_open(&stager, end, used->fade);
					continue;
				}
			}

			/* Drawn apart: from the page's items, or in an open picture from a copy in the picture's coordinates. */
			gpu->replay_blocked = 1;
			skipped = 0;
			refused = gpu->budget.refused;
			if (stager.depth > 0)
				status = gpu_stage_inside(&stager, index, whole, &skipped);
			else
				status = gpu_stage_group(gpu, level, list, text, scroll, index, whole, extent, paint_clips_top(&level->clips), video, 1, &skipped);
			if (status != 0)
				goto failed;

			/* A group left without its filter for lack of room on the GPU and budget on the CPU may be drawn by a later frame. */
			if (gpu->layer_short && gpu->budget.refused > refused)
				gpu->filters_left += gpu->budget.refused - refused;

			/* In a picture, a group drawn without its filter (no memory to draw it apart, or past the budget) or its blend leaves the pictures around it not to be kept. */
			if (stager.depth > 0 && (skipped || used->blend != 0 || gpu->budget.refused > refused)) {
				wb_stats_add(WB_STAT_GPU_GROUP_DROPPED_COUNT, 1);
				gpu_levels_discard(&stager);
			}
			if (!skipped)
				index = whole;
			else if (used->faded)
				gpu_fade_open(&stager, end, used->fade);
			continue;
		}

		/*
		 * A backdrop filter works on pixels already drawn: the page's frame is divided there, the pixels are copied out,
		 * filtered in pictures and drawn over themselves.  When that cannot be (the target cannot be copied out of, or no
		 * picture is to be had) the CPU renderer draws the rectangle again, staged as one image.  Inside a picture, and over a
		 * layer's hole, it is not drawn.
		 */
		if (item->kind == PAINT_BACKDROP) {
			if (!paint_group_draws(used) || gpu->draw_mode == PAINT_DRAW_NO_BACKDROP || paint_video_hole_meets(used, item_scroll, level->video))
				continue;
			if (stager.depth > 0) {
				wb_stats_add(WB_STAT_GPU_GROUP_DROPPED_COUNT, 1);
				continue;
			}
			gpu->replay_blocked = 1;
			status = gpu_stage_backdrop(&stager, used, item_scroll, paint_clips_top(&level->clips), &outcome);
			if (status != 0)
				goto failed;
			if (outcome != GPU_LAYER_APART)
				continue;
			status = gpu_stage_group(gpu, level, list, text, scroll, index, index, extent, paint_clips_top(&level->clips), video, 1, &skipped);
			if (status != 0)
				goto failed;
			continue;
		}
		if (item->kind == PAINT_GROUP_END)
			continue;

		/* A frame committed apart that the drawing did not resolve shows nothing. */
		if (item->kind == PAINT_FRAME)
			continue;

		/* A rectangle is one instance. */
		if (item->kind == PAINT_RECT) {
			status = gpu_stage_rect(gpu, used, item_scroll, level->extent, paint_clips_top(&level->clips));
			if (status != 0)
				goto failed;
			continue;
		}

		/* A video is one instance: a hole, its picture or a black rectangle. */
		if (item->kind == PAINT_VIDEO) {
			gpu->replay_blocked = 1;
			status = gpu_stage_video(gpu, level, used, item_scroll, paint_clips_top(&level->clips));
			if (status != 0)
				goto failed;
			continue;
		}

		/* An image is one instance (one of the page is noted for a frame drawn again). */
		if (item->kind == PAINT_IMAGE) {
			whole = gpu->staged.count;
			end = level->commands->count;
			status = gpu_stage_image(gpu, level, used, item_scroll, level->extent, paint_clips_top(&level->clips));
			if (status == 0 && stager.depth == 0)
				status = gpu_replay_note(gpu, index, item, whole, level->commands, end, paint_clips_top(&level->clips));
			if (status != 0)
				goto failed;
			continue;
		}

		/* A text run is one instance a glyph. */
		status = gpu_stage_text(gpu, used, text, item_scroll, level->extent, paint_clips_top(&level->clips));
		if (status != 0)
			goto failed;
	}

	/* A group that was not closed ends with the list. */
	while (stager.depth > 0) {
		status = gpu_level_close(&stager);
		if (status != 0)
			goto failed;
	}

	/* The page's last range of instances. */
	status = gpu_level_flush(gpu, &stager.page);
	if (status != 0)
		goto failed;

	/* Succeeded: the instances are staged. */
	return 0;

failed:
	gpu_stager_release(&stager);
	return status;
}

/*
 * Tells whether a run of a list's items draws nothing in the rows of a
 * target from first to last (in its pixels; the target itself is from 0 to
 * its height): every row it can draw in is above or below them at the run's
 * scroll (a pixel of margin each way for the renderers' rounding).
 */
static int
gpu_span_away(
	const struct paint_list *list,
	const struct paint_span *span,
	const struct paint_scroll *scroll,
	float first,
	float last)
{
	layout_unit item_scroll;
	float top;
	float bottom;

	/* A run that may draw anywhere, or that draws nothing, is walked. */
	if (!span->reach || span->top > span->bottom)
		return 0;

	/* Its rows at its items' scroll (they have one pin), in pixels. */
	item_scroll = paint_item_scroll(scroll, wb_vector_at(&list->items, span->first));
	top = (float)(span->top - item_scroll) / (float)LAYOUT_UNIT;
	bottom = (float)(span->bottom - item_scroll) / (float)LAYOUT_UNIT;
	return bottom < first - 1.0f || top > last + 1.0f;
}

/*
 * Draws the frame the last one staged again for a list of the same lineage
 * (its items are the same but for the pictures of its live ones), at the
 * same scroll, extent and atlas: the pictures of its groups are taken again
 * (each must be kept as it was), the textures of its images are marked as
 * the frame's, and each live item whose picture changed has its instance
 * made again in its place.  Reports 1 when the frame is ready so (the
 * instances changed are listed for the buffer), 0 when it must be staged:
 * what the attempt took is given back.
 */
static int
gpu_replay(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	struct paint_video_state *video)
{
	struct gpu_replay_image *entry;
	struct paint_gpu_command *command;
	struct paint_gpu_job *job;
	const struct paint_item *item;
	struct gpu_instance instance;
	size_t index;
	size_t layer;
	size_t texture;
	int cached;
	int pixels;
	int drawn;
	int held;
	int error;

	/* The same lineage at the same scroll, extent and atlas. */
	wb_vector_clear(&gpu->replay_dirty);
	if (list->lineage == 0U || list->lineage != gpu->replay_lineage)
		return 0;
	if (scroll->scroll_y != gpu->replay_scroll.scroll_y || scroll->pin_scroll != gpu->replay_scroll.pin_scroll ||
	    scroll->pins != gpu->replay_scroll.pins || scroll->pin_count != gpu->replay_scroll.pin_count)
		return 0;
	if (scroll->roll_y != gpu->replay_scroll.roll_y || scroll->roll_set != gpu->replay_scroll.roll_set)
		return 0;
	if (extent.width != gpu->replay_extent.width || extent.height != gpu->replay_extent.height)
		return 0;
	if (gpu->full || gpu->atlas_generation != gpu->replay_generation)
		return 0;

	/* The pictures of its groups, each the one kept, with the blocks of the color functions it is composed with. */
	for (index = 0; index < gpu->jobs.count; index++) {
		job = wb_vector_at(&gpu->jobs, index);
		if (layer_take(gpu, job->key, job->width, job->height, job->text, &layer, &cached) != 0)
			goto refused;
		if (!cached || layer != job->layer)
			goto refused;
		wb_stats_add(WB_STAT_GPU_LAYER_HITS_COUNT, 1);
		item = wb_vector_at(&list->items, job->group);
		if (gpu_group_filtered(item) && layer_filters(gpu, job, item->filters, item->filter_count, item->transformed) != 0)
			goto refused;
	}

	/* The textures of its images, each still the one the command draws (a live picture that changed takes its own below). */
	for (index = 0; index < gpu->replay_images.count; index++) {
		entry = wb_vector_at(&gpu->replay_images, index);
		if (entry->command == GPU_REPLAY_NONE)
			continue;
		item = wb_vector_at(&list->items, entry->index);
		if (item->image->serial != entry->serial)
			continue;
		command = wb_vector_at(&gpu->commands, entry->command);
		held = texture_touch_drawn(gpu, command->texture, entry->serial);
		if (!held)
			goto refused;
		if (item->image->shared != NULL) {
			error = shared_image_hold(gpu, item->image->shared);
			if (error != 0)
				goto refused;
		}
	}

	/* Each live picture that changed: in the instance it had, or nowhere when it showed nothing. */
	for (index = 0; index < gpu->replay_images.count; index++) {
		entry = wb_vector_at(&gpu->replay_images, index);
		if (!entry->live)
			continue;
		item = wb_vector_at(&list->items, entry->index);
		pixels = item->image != NULL && img_bitmap_drawn(item->image);
		if (item->image != NULL && item->image->serial == entry->serial && pixels == entry->pixels)
			continue;
		if (entry->state == GPU_REPLAY_HELD || item->image == NULL || pixels != entry->pixels)
			goto refused;
		entry->serial = item->image->serial;
		if (entry->state == GPU_REPLAY_HIDDEN)
			continue;
		drawn = gpu_image_instance(gpu, item, paint_item_scroll(scroll, item), extent, &entry->clip, &instance, &texture);
		if (gpu->full || drawn == GPU_IMAGE_NONE || (drawn == GPU_IMAGE_TEXTURE) != (entry->command != GPU_REPLAY_NONE))
			goto refused;
		*(struct gpu_instance *)wb_vector_at(&gpu->staged, entry->staged) = instance;
		if (wb_vector_push(&gpu->replay_dirty, &entry->staged) != 0)
			goto refused;
		if (drawn == GPU_IMAGE_TEXTURE) {
			command = wb_vector_at(&gpu->commands, entry->command);
			command->texture = texture;
		}
	}

	/* Drawn again: no video in it. */
	if (video != NULL)
		video->count = 0;
	wb_stats_add(WB_STAT_GPU_REPLAY_COUNT, 1);
	return 1;

refused:
	layer_frame_reset(gpu);
	canvas_frame_reset(gpu);
	return 0;
}

/*
 * Notes an image of the page the frame staged (the walk staged it from
 * instance staged on, its commands from command on) for a frame drawn
 * again: a live one, and one drawn from a texture.  0, or ENOMEM.
 */
static int
gpu_replay_note(
	struct paint_gpu *gpu,
	size_t index,
	const struct paint_item *item,
	size_t staged,
	const struct wb_vector *commands,
	size_t command,
	const struct paint_clip *clip)
{
	struct gpu_replay_image entry;
	const struct paint_gpu_command *last;

	/* The command that draws it from its texture, if it made one (after the range before it). */
	memset(&entry, 0, sizeof(entry));
	entry.command = GPU_REPLAY_NONE;
	if (commands->count > command) {
		last = wb_vector_at(commands, commands->count - 1U);
		if (last->kind == GPU_COMMAND_IMAGE)
			entry.command = commands->count - 1U;
	}
	if (!item->live && entry.command == GPU_REPLAY_NONE)
		return 0;

	/* What it showed. */
	entry.index = index;
	entry.staged = gpu->staged.count > staged ? staged : GPU_REPLAY_NONE;
	entry.serial = item->image->serial;
	entry.pixels = img_bitmap_drawn(item->image);
	entry.live = item->live;
	entry.state = entry.staged != GPU_REPLAY_NONE ? GPU_REPLAY_DRAWN : GPU_REPLAY_HIDDEN;
	if (item->live)
		entry.clip = *clip;
	return wb_vector_push(&gpu->replay_images, &entry);
}

/*
 * Keeps what the frame just staged for a frame of the same list to draw
 * again, when it can be: the live items the walk did not meet are noted as
 * showing nothing, or as held when a group drawn as a picture holds them or
 * they are not image items.
 */
static void
gpu_replay_finish(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	const struct paint_video_state *video)
{
	struct gpu_replay_image entry;
	const struct gpu_replay_image *noted;
	const struct paint_gpu_job *job;
	const struct paint_item *item;
	size_t live;
	size_t at;
	size_t count;
	size_t low;
	size_t high;
	size_t middle;

	/* A list of no lineage, or a frame that drew something it cannot draw again. */
	if (list->lineage == 0U || gpu->replay_blocked || gpu->full || gpu->dropped != 0U || (video != NULL && video->count != 0))
		return;

	/* Each live item the walk did not note (those it noted are in the order of the items). */
	count = gpu->replay_images.count;
	for (live = 0; live < list->live_count; live++) {
		low = 0;
		high = count;
		while (low < high) {
			middle = low + (high - low) / 2U;
			noted = wb_vector_at(&gpu->replay_images, middle);
			if (noted->index < list->live[live].index)
				low = middle + 1U;
			else
				high = middle;
		}
		if (low < count && ((const struct gpu_replay_image *)wb_vector_at(&gpu->replay_images, low))->index == list->live[live].index)
			continue;
		item = wb_vector_at(&list->items, list->live[live].index);
		memset(&entry, 0, sizeof(entry));
		entry.index = list->live[live].index;
		entry.staged = GPU_REPLAY_NONE;
		entry.command = GPU_REPLAY_NONE;
		entry.serial = item->image != NULL ? item->image->serial : 0U;
		entry.pixels = item->image != NULL && img_bitmap_drawn(item->image);
		entry.live = 1;
		entry.state = item->kind == PAINT_IMAGE ? GPU_REPLAY_HIDDEN : GPU_REPLAY_HELD;
		for (at = 0; at < gpu->jobs.count && entry.state == GPU_REPLAY_HIDDEN; at++) {
			job = wb_vector_at(&gpu->jobs, at);
			if (entry.index > job->group && entry.index <= job->group_end)
				entry.state = GPU_REPLAY_HELD;
		}
		if (wb_vector_push(&gpu->replay_images, &entry) != 0)
			return;
	}

	/* Succeeded: a frame of the list at this scroll, extent and atlas may be drawn again. */
	gpu->replay_lineage = list->lineage;
	gpu->replay_scroll = *scroll;
	gpu->replay_extent = extent;
	gpu->replay_generation = gpu->atlas_generation;
	gpu->replay_valid = 1;
}

/* Hashes pixels: 64-bit FNV-1a over each pixel as one word. */
static uint64_t
gpu_group_hash(
	const uint32_t *pixels,
	size_t count)
{
	uint64_t hash;
	size_t index;

	hash = 0xcbf29ce484222325ULL;
	for (index = 0; index < count; index++) {
		hash ^= pixels[index];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

/*
 * Finds the pixels of the target a group the CPU renderer draws apart takes (place's x, y, width and height, as
 * software_group_colors finds them) and makes the key of its picture: what the group holds, its rectangle, its filters
 * and the clip that cuts it, all from the place's top left, so that the key stays while the page scrolls the group by
 * whole pixels.  0 when the picture cannot be named so: the group reads what is under it (a backdrop, a blend), is
 * turned, holds a video, or holds an item of another scroll than its own.
 */
static uint64_t
gpu_group_key(
	const struct paint_list *list,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	const struct paint_clip *clip,
	struct paint_group_picture *place)
{
	const struct paint_clip_round *round;
	const struct paint_item *group;
	const struct paint_item *item;
	struct layer_key_input input;
	layout_unit group_scroll;
	layout_unit item_scroll;
	uint64_t hash;
	size_t index;
	float edges[4];
	float cut[12];
	float reach;
	int32_t box[4];
	int32_t masked;
	int grow[4];
	int refused;
	int round_index;
	int corner;
	int text;

	/* Only a group drawn from its own items: not one that reads what is under it, nor one that is turned. */
	group = wb_vector_at(&list->items, start);
	if (group->kind != PAINT_GROUP ||
	    group->blend != 0 ||
	    group->transformed)
		return 0;

	/* Only one whose items are all at its scroll, none of them a video. */
	group_scroll = paint_item_scroll(scroll, group);
	for (index = start + 1U; index < end; index++) {
		item = wb_vector_at(&list->items, index);

		/* A video's picture changes from frame to frame. */
		if (item->kind == PAINT_VIDEO)
			return 0;

		/* A backdrop filter reads what is under the group, which the key does not hold. */
		if (item->kind == PAINT_BACKDROP)
			return 0;

		/* An item of another scroll would move apart from the group as the page scrolls. */
		item_scroll = paint_item_scroll(scroll, item);
		if (item_scroll != group_scroll)
			return 0;
	}

	/* The pixels its rectangle touches, grown by its filters and cut to the clip and the target. */
	refused = paint_budget_refused(list->budget, group);
	layer_filter_outset(group->filters, group->filter_count, !refused, &grow[0], &grow[1], &grow[2], &grow[3]);
	edges[0] = fmaxf(fmaxf(layout_to_px(group->x) - (float)grow[0], clip->left), 0.0f);
	edges[1] = fmaxf(fmaxf(layout_to_px(group->y - group_scroll) - (float)grow[1], clip->top), 0.0f);
	edges[2] = fminf(fminf(layout_to_px(group->x + group->width) + (float)grow[2], clip->right), (float)extent.width);
	edges[3] = fminf(fminf(layout_to_px(group->y - group_scroll + group->height) + (float)grow[3], clip->bottom), (float)extent.height);
	place->x = (int)floorf(edges[0]);
	place->y = (int)floorf(edges[1]);
	place->width = (int)ceilf(edges[2]) - place->x;
	place->height = (int)ceilf(edges[3]) - place->y;
	if (place->width <= 0 || place->height <= 0)
		return 0;

	/* What it holds and its filters, all of them (the CPU applies those a kept picture of the GPU is composed with). */
	memset(&input, 0, sizeof(input));
	input.origin_x = place->x;
	input.origin_y = place->y;
	input.width = (uint32_t)place->width;
	input.height = (uint32_t)place->height;
	input.scale = 1.0f;
	input.scroll_y = group_scroll;
	input.turned = 1;
	input.baked_fade = 1;
	input.budget = list->budget;
	hash = layer_key(list, start, end, &input, &text);

	/* Its rectangle, whose part past the clip the filters read. */
	box[0] = (int32_t)(group->x - layout_from_px((float)place->x));
	box[1] = (int32_t)(group->y - group_scroll - layout_from_px((float)place->y));
	box[2] = (int32_t)group->width;
	box[3] = (int32_t)group->height;
	hash = layer_key_mix(hash, box, sizeof(box));
	masked = group->masked;
	hash = layer_key_mix(hash, &masked, sizeof(masked));

	/* The clip's fractional edges, where they cut a pixel of the place. */
	cut[0] = fmaxf(clip->left - (float)place->x, 0.0f);
	cut[1] = fmaxf(clip->top - (float)place->y, 0.0f);
	cut[2] = fminf(clip->right - (float)place->x, (float)place->width);
	cut[3] = fminf(clip->bottom - (float)place->y, (float)place->height);
	hash = layer_key_mix(hash, cut, 4U * sizeof(float));

	/* The rounded corners that reach the place. */
	edges[0] = (float)place->x;
	edges[1] = (float)place->y;
	edges[2] = (float)(place->x + place->width);
	edges[3] = (float)(place->y + place->height);
	for (round_index = 0; round_index < clip->round_count; round_index++) {
		round = &clip->round[round_index];

		/* A clip whose corners miss the place cuts nothing there. */
		reach = gpu_round_reach(edges, round);
		if (reach <= 0.0f)
			continue;

		/* Its rectangle from the place's top left. */
		cut[0] = round->left - (float)place->x;
		cut[1] = round->top - (float)place->y;
		cut[2] = round->right - (float)place->x;
		cut[3] = round->bottom - (float)place->y;

		/* The two radii of each corner. */
		for (corner = 0; corner < 4; corner++) {
			cut[4 + 2 * corner] = round->radius[corner][0];
			cut[5 + 2 * corner] = round->radius[corner][1];
		}
		hash = layer_key_mix(hash, cut, sizeof(cut));
	}

	/* A hash of 0 says that there is no key, so no key is 0. */
	if (hash == 0U)
		hash = 1U;

	/* Succeeded: the key of the group's picture. */
	return hash;
}

/* Reports whether the pixels of an image are on the GPU where the frame being staged would draw them from (its texture, or its whole in the atlas): it can then be staged without them. */
static int
gpu_group_held(
	struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	const struct paint_gpu_image *known;
	struct paint_gpu_image whole;
	size_t index;
	int rect[4];
	int stepped;
	int wanted;
	int held;

	/*
	 * One large enough for a texture of its own (the picture is shown at a texel a pixel) is held when that texture,
	 * with every texel of it, is (which is then marked as the frame's); without it, staging would copy the pixels.
	 */
	rect[0] = 0;
	rect[1] = 0;
	rect[2] = image->width;
	rect[3] = image->height;
	wanted = texture_wanted(gpu, image, rect, 1U);
	if (wanted) {
		held = texture_held(gpu, image);
		return held;
	}

	/* What its staging would look for in the atlas (gpu_image_instance, gpu_stage_part): the image as it is (step 0), or the whole of it at the frame's step. */
	memset(&whole, 0, sizeof(whole));
	whole.serial = image->serial;
	stepped = gpu_image_stepped(gpu, image);
	if (stepped)
		gpu_whole_part(gpu, image, 1U << gpu->coarse, &whole);

	/* One placed so: a part of the image, or a whole one of other texels, would be copied from the pixels again. */
	for (index = 0; index < gpu->images.count; index++) {
		/* Another image's place, or one of other texels. */
		known = wb_vector_at(&gpu->images, index);
		if (known->serial != whole.serial || known->step != whole.step)
			continue;

		/* A part of single texels does not hold the means a smooth picture is staged from. */
		if (whole.step != 0U && !known->mean)
			continue;

		/* The image as it is has one place. */
		if (whole.step == 0U)
			return 1;

		/* A stepped one holds it only as the whole of it. */
		if (known->crop_x == whole.crop_x &&
		    known->crop_y == whole.crop_y &&
		    known->crop_width == whole.crop_width &&
		    known->crop_height == whole.crop_height &&
		    known->end_x == whole.end_x &&
		    known->end_y == whole.end_y)
			return 1;
	}

	/* The GPU does not hold the pixels. */
	return 0;
}

/*
 * Looks for the picture the CPU renderer drew of a group in an earlier frame,
 * of the key the group has now, that the GPU still holds: 1 with image a
 * bitmap that stands for it (staging it asks only that it has pixels, at
 * unread, and reads none of them).  place and key are the group's either way
 * (a key of 0 names nothing).
 */
static int
gpu_group_find(
	struct paint_gpu *gpu,
	const struct paint_list *list,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	const struct paint_clip *clip,
	struct paint_group_picture *place,
	uint64_t *key,
	uint32_t *unread,
	struct img_bitmap *image)
{
	const struct paint_gpu_group *known;
	size_t index;
	int held;

	memset(place, 0, sizeof(*place));
	*key = gpu_group_key(list, start, end, scroll, extent, clip, place);
	for (index = 0; *key != 0U && index < gpu->groups.count; index++) {
		known = wb_vector_at(&gpu->groups, index);

		/* Another group's picture. */
		if (known->key != *key ||
		    known->width != place->width ||
		    known->height != place->height)
			continue;

		/* The atlas or the texture it was in may have been given up since. */
		*unread = 0U;
		memset(image, 0, sizeof(*image));
		image->serial = known->serial;
		image->pixels = unread;
		image->width = known->width;
		image->height = known->height;
		held = gpu_group_held(gpu, image);
		return held;
	}
	return 0;
}

/*
 * Stages a group drawn apart by the CPU renderer (one of the page that holds a backdrop filter, which works on the
 * pixels drawn before it; a masked group; one whose picture cannot be had) and puts it, on the page or in a
 * picture, as an image over the group's rectangle.  A backdrop item (start is end) is staged the same way: the
 * page up to it drawn again by the CPU renderer inside its rectangle, filtered, as an opaque image.  So is a group of
 * the page (on_page) that only masks a backdrop filter: the page up to and with it.  The same pixels as an earlier
 * frame's get the same serial, so the atlas keeps them, and a group whose key is that of a picture the GPU still holds
 * is not drawn again.
 */
static int
gpu_stage_group(
	struct paint_gpu *gpu,
	struct gpu_level *level,
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	size_t start,
	size_t end,
	VkExtent2D extent,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	int on_page,
	int *skipped)
{
	const struct paint_item *group;
	struct paint_group_picture picture;
	struct paint_video_state inner;
	struct paint_group_picture place;
	struct paint_gpu_group *known;
	struct paint_gpu_group entry;
	struct img_bitmap image;
	size_t refused;
	layout_unit group_scroll;
	uint32_t unread;
	uint64_t key;
	uint64_t hash;
	int64_t started;
	size_t index;
	int masks_backdrop;
	int held;
	int status;

	/* The time of the whole staging of the group is counted. */
	started = wb_stats_now_us();
	memset(&image, 0, sizeof(image));

	/* The group's items see the same video pictures as the page does; there is no layer hole in a group. */
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	*skipped = 0;
	group = wb_vector_at(&list->items, start);

	/* A group inside a picture has no page under it: only one of the page draws the page again under its backdrop. */
	masks_backdrop = 0;
	if (on_page)
		masks_backdrop = paint_group_masks_backdrop(list, start, end);

	/* The url() programs it runs are decided in the frame's budget, first those of the page below one that paints the page again under it. */
	if ((group->kind == PAINT_BACKDROP || group->blend != 0 || masks_backdrop) && list->budget != NULL && start > list->budget->counted) {
		paint_budget_decide(list, list->budget->counted, start);
		list->budget->counted = start;
	}

	/*
	 * A picture of the same key that the GPU still holds is staged as it is: its pixels are not drawn or read again,
	 * and its filters cost nothing, so the frame's budget goes to the groups not drawn yet.  Another group is decided;
	 * one it refuses has the key of a picture without its filter, which the GPU may hold.  (A blend or a
	 * backdrop reads what is under it, so its key names nothing.)
	 */
	group_scroll = paint_item_scroll(scroll, group);
	held = gpu_group_find(gpu, list, start, end, scroll, extent, clip, &place, &key, &unread, &image);
	if (!held) {
		refused = list->budget != NULL ? list->budget->refused : 0U;
		paint_budget_decide(list, start, end + 1U);
		if (list->budget != NULL && list->budget->refused > refused)
			held = gpu_group_find(gpu, list, start, end, scroll, extent, clip, &place, &key, &unread, &image);
	}
	if (held) {
		status = gpu_stage_picture(gpu, level, &image, place.x, place.y, group_scroll, extent, clip);
		wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);
		return status;
	}

	/* Otherwise the CPU draws it. */
	if (group->kind == PAINT_BACKDROP)
		status = paint_software_backdrop(list, text, start, scroll, (int)extent.width, (int)extent.height, clip, &inner, &picture);
	else if (masks_backdrop)
		status = paint_software_page(list, text, start, end, scroll, (int)extent.width, (int)extent.height, clip, &inner, &picture);
	else if (group->blend != 0)
		status = paint_software_blended(list, text, start, end, scroll, (int)extent.width, (int)extent.height, clip, &inner, &picture);
	else
		status = paint_software_group(list, text, start, end, scroll, (int)extent.width, (int)extent.height, clip, &inner, &picture);
	if (status == ENOMEM) {
		/* No memory to draw it apart: the caller stages its items as they are (a backdrop is left out). */
		*skipped = 1;
		wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);
		return 0;
	}
	if (status != 0)
		return status;
	if (picture.width == 0) {
		wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);
		return 0;
	}

	/* A key made for another place than the one the CPU drew names nothing. */
	if (place.x != picture.x ||
	    place.y != picture.y ||
	    place.width != picture.width ||
	    place.height != picture.height)
		key = 0U;

	/* A picture the CPU drew is counted, with its pixels. */
	wb_stats_add(WB_STAT_GPU_GROUP_COUNT, 1);
	wb_stats_add(WB_STAT_GPU_GROUP_PIXELS, (int64_t)picture.width * (int64_t)picture.height);

	/* Its serial: the one of the same pixels in an earlier frame, or a new one. */
	hash = gpu_group_hash(picture.pixels, (size_t)picture.width * (size_t)picture.height);
	memset(&image, 0, sizeof(image));
	for (index = 0; index < gpu->groups.count; index++) {
		known = wb_vector_at(&gpu->groups, index);
		if (known->hash == hash && known->width == picture.width && known->height == picture.height) {
			image.serial = known->serial;
			known->key = key;
			break;
		}
	}
	if (index == gpu->groups.count) {
		if (gpu->groups.count >= GPU_GROUPS_MAX)
			wb_vector_clear(&gpu->groups);
		img_bitmap_renew(&image);
		entry.key = key;
		entry.hash = hash;
		entry.width = picture.width;
		entry.height = picture.height;
		entry.serial = image.serial;
		status = wb_vector_push(&gpu->groups, &entry);
		if (status != 0) {
			free(picture.pixels);
			return status;
		}
	}

	/* The picture over the group's rectangle. */
	image.pixels = picture.pixels;
	image.width = picture.width;
	image.height = picture.height;
	status = gpu_stage_picture(gpu, level, &image, picture.x, picture.y, group_scroll, extent, clip);

	/* The atlas holds a copy of the texels already. */
	free(picture.pixels);
	wb_stats_add(WB_STAT_GPU_GROUP_US, wb_stats_now_us() - started);
	return status;
}

/*
 * Stages a group inside a picture that is drawn apart (a masked one, or a turned or filtered one no picture can be had for)
 * as gpu_stage_group does one of the page, from a copy of its items in the picture's coordinates.  The group's
 * blend is taken off the copy: the CPU renderer would compose it with pixels under it that the copy does not have.
 * One that blends because the device cannot draw its filters is not here: the CPU draws the page's group around it
 * whole (gpu_group_holds_blend).
 */
static int
gpu_stage_inside(
	struct gpu_stager *stager,
	size_t start,
	size_t end,
	int *skipped)
{
	struct gpu_level *level;
	struct paint_scroll still;
	struct paint_list shifted;
	struct paint_item item;
	struct paint_video_state *video;
	struct paint_video_planes planes;
	const struct img_bitmap *picture;
	size_t index;
	int given;
	int error;

	/* The group's items from the picture's top left, where nothing scrolls. */
	level = gpu_level_top(stager);
	memset(&still, 0, sizeof(still));
	memset(&shifted, 0, sizeof(shifted));
	wb_vector_init(&shifted.items, sizeof(struct paint_item));
	shifted.budget = stager->list->budget;
	error = 0;
	for (index = start; index <= end && error == 0; index++) {
		item = *(const struct paint_item *)wb_vector_at(&stager->list->items, index);
		if (index == start)
			item.blend = 0;
		item.x -= level->shift_x;
		item.y -= level->shift_y;
		if (item.kind == PAINT_GROUP) {
			item.map_x -= level->shift_x;
			item.map_y -= level->shift_y;
		}

		/* A video the planes give but the CPU has no picture of is drawn black: this frame's pictures are not kept. */
		video = level->video;
		if (item.kind == PAINT_VIDEO && item.layer != 0U && video != NULL && video->planes != NULL) {
			given = video->planes(video->picture_context, item.layer, &planes);
			picture = NULL;
			if (given)
				picture = paint_video_picture(&item, 0, video);
			if (given && picture == NULL)
				stager->gpu->image_missing = 1;
		}
		error = wb_vector_push(&shifted.items, &item);
	}

	/* Drawn by the CPU, cut by the clips open in the picture. */
	if (error == 0)
		error = gpu_stage_group(stager->gpu, level, &shifted, stager->text, &still, 0, end - start, level->extent, paint_clips_top(&level->clips), level->video, 0, skipped);
	wb_vector_release(&shifted.items);
	if (error != 0)
		return error;

	/* Succeeded: the group is staged, or skipped when there was no memory to draw it apart. */
	return 0;
}

/* Stages the picture of a group the CPU drew at a place of the target, as an image (the place is scrolled already, so the group's scroll goes back in; the edges and corners of its clips are cut into it already). */
static int
gpu_stage_picture(
	struct paint_gpu *gpu,
	struct gpu_level *level,
	const struct img_bitmap *image,
	int x,
	int y,
	layout_unit group_scroll,
	VkExtent2D extent,
	const struct paint_clip *clip)
{
	struct paint_clip plain;
	struct paint_item shown;
	int error;

	/* An opaque image item over the place, scrolled back since staging takes the scroll off. */
	memset(&shown, 0, sizeof(shown));
	shown.kind = PAINT_IMAGE;
	shown.x = layout_from_px((float)x);
	shown.y = layout_from_px((float)y) + group_scroll;
	shown.width = layout_from_px((float)image->width);
	shown.height = layout_from_px((float)image->height);
	shown.color = 0xff000000U;
	shown.image = image;

	/* Only the place cuts it: the clips' edges and corners are in its pixels already. */
	plain = *clip;
	plain.round_count = 0;
	plain.left = (float)x;
	plain.top = (float)y;
	plain.right = (float)(x + image->width);
	plain.bottom = (float)(y + image->height);

	/* Stages the image. */
	error = gpu_stage_image(gpu, level, &shown, group_scroll, extent, &plain);
	if (error != 0)
		return error;

	/* Succeeded: the picture is staged. */
	return 0;
}

/*
 * Stages a video: a hole where a layer shows it; else the picture the CPU
 * holds, drawn from its planes by the GPU where the layer gives them and as an
 * image where not; a black rectangle where there is none.
 */
static int
gpu_stage_video(
	struct paint_gpu *gpu,
	struct gpu_level *level,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	struct paint_video_state *video;
	VkExtent2D extent;
	const struct img_bitmap *picture;
	struct gpu_instance instance;
	struct paint_item black;
	struct paint_item shown;
	size_t index;
	int first_x;
	int first_y;
	int last_x;
	int last_y;
	int planes;
	int error;

	/* The level the video is in: its size, and the layers it may show. */
	video = level->video;
	extent = level->extent;

	/* No layer: the picture the CPU holds from its planes or as an image, or the video's rectangle in black. */
	if (!paint_video_hole(item, scroll_y, clip, video, &first_x, &first_y, &last_x, &last_y)) {
		error = gpu_stage_planes(gpu, level, item, scroll_y, clip, &planes);
		if (error != 0)
			return error;
		if (planes == GPU_PLANES_DONE)
			return 0;
		picture = paint_video_picture(item, scroll_y, video);
		if (picture != NULL) {
			shown = *item;
			shown.kind = PAINT_IMAGE;
			shown.image = picture;
			return gpu_stage_image(gpu, level, &shown, scroll_y, extent, clip);
		}

		/* Black where there were planes: a picture of a group must not keep it, since the next frame may draw them. */
		if (planes == GPU_PLANES_REFUSED)
			gpu->image_missing = 1;
		black = *item;
		black.kind = PAINT_RECT;
		black.color = item->color & 0xff000000U;
		return gpu_stage_rect(gpu, &black, scroll_y, extent, clip);
	}

	/* The hole: its whole pixels, a rectangle of the video's opacity cut by the clip's rounded corners that clears what it covers. */
	memset(&instance, 0, sizeof(instance));
	instance.rect[0] = (float)first_x;
	instance.rect[1] = (float)first_y;
	instance.rect[2] = (float)last_x;
	instance.rect[3] = (float)last_y;
	instance.color[3] = (float)(item->color >> 24) / 255.0f;
	instance.atlas[2] = GPU_KIND_RECT;
	gpu_round(&instance, clip);
	index = gpu->staged.count;
	error = wb_vector_push(&gpu->staged, &instance);
	if (error != 0)
		return error;
	error = gpu_level_hole(level, index);
	if (error != 0)
		return error;

	/* Succeeded: the hole is staged. */
	return 0;
}

/*
 * Stages a video whose layer gives the planes of its picture, to be drawn from
 * them by the GPU: *outcome is GPU_PLANES_NONE when the layer gives none (its
 * picture is asked for), GPU_PLANES_REFUSED when they cannot be drawn (the
 * picture is drawn instead), and GPU_PLANES_DONE when the video is staged or
 * nothing of it is seen.  Returns 0, or ENOMEM.
 */
static int
gpu_stage_planes(
	struct paint_gpu *gpu,
	struct gpu_level *level,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	int *outcome)
{
	struct paint_video_state *video;
	struct paint_video_planes planes;
	struct paint_video_quad quad;
	struct gpu_instance instance;
	struct gpu_image_box box;
	size_t entry;
	size_t number;
	size_t index;
	uint32_t shown_width;
	uint32_t shown_height;
	int rounded;
	int corner;
	int given;
	int visible;
	int taken;
	int error;

	/* Only a layer whose state gives planes, unless measuring draws videos as images. */
	*outcome = GPU_PLANES_NONE;
	video = level->video;
	if (video == NULL || video->planes == NULL || item->layer == 0U || gpu->draw_mode == PAINT_DRAW_VIDEO_RGB)
		return 0;

	/* Asks for the planes; a member the layer does not know is 0 (not turned). */
	memset(&planes, 0, sizeof(planes));
	given = video->planes(video->picture_context, item->layer, &planes);
	if (!given)
		return 0;

	/* The size the picture is shown at: its sides exchanged by a quarter turn or three. */
	shown_width = planes.width;
	shown_height = planes.height;
	if ((planes.turn & 1U) != 0U) {
		shown_width = planes.height;
		shown_height = planes.width;
	}

	/* Where the picture is drawn, as an image would be; a video outside its clip or the target draws nothing. */
	*outcome = GPU_PLANES_DONE;
	visible = gpu_image_box(item, scroll_y, level->extent, clip, (int)shown_width, (int)shown_height, &box);
	if (!visible)
		return 0;

	/* Its instance: the box, the texels, the opacity and the rounded clip that cuts it. */
	memset(&instance, 0, sizeof(instance));
	memcpy(instance.rect, box.rect, sizeof(instance.rect));
	memcpy(instance.source, box.source, sizeof(instance.source));
	instance.texels[0] = (float)planes.width;
	instance.texels[1] = (float)planes.height;
	instance.color[3] = (float)(item->color >> 24) / 255.0f;
	instance.atlas[2] = GPU_KIND_IMAGE;
	rounded = gpu_round(&instance, clip);

	/* The video shaders cut circular corners only. */
	for (corner = 0; corner < 4; corner++) {
		if (instance.radius_x[corner] != instance.radius_y[corner]) {
			*outcome = GPU_PLANES_REFUSED;
			return 0;
		}
	}

	/* The layer's textures, with this picture in them. */
	taken = video_gpu_take(gpu, item->layer, &planes, rounded, &entry);
	if (!taken) {
		*outcome = GPU_PLANES_REFUSED;
		return 0;
	}

	/* The quad that draws them. */
	memset(&quad, 0, sizeof(quad));
	quad.entry = entry;
	memcpy(quad.rect, instance.rect, sizeof(quad.rect));
	memcpy(quad.source, instance.source, sizeof(quad.source));
	memcpy(quad.clip, instance.clip, sizeof(quad.clip));
	memcpy(quad.radius, instance.radius_x, sizeof(quad.radius));
	quad.opacity = instance.color[3];
	quad.round = rounded;
	gpu_turn_quad(&planes, &box, &quad);
	error = video_gpu_quad(gpu, &quad, &number);
	if (error != 0)
		return error;

	/* The instance joins the frame's, in a command that draws the quad in its place. */
	index = gpu->staged.count;
	error = wb_vector_push(&gpu->staged, &instance);
	if (error != 0)
		return error;
	error = gpu_level_video(level, index, number);
	if (error != 0)
		return error;

	/* Succeeded: the video is staged. */
	return 0;
}

/*
 * Turns a video's quad so that the shader reads its planes, stored as the
 * stream has them, as the picture is shown.  box is the shown picture's: its
 * uncut left and top with its texels to a pixel.  The quad's source then says
 * where the stored picture's first texel is in the target and its texels to a
 * pixel along each stored axis, negative where that axis runs backwards.
 */
static void
gpu_turn_quad(
	const struct paint_video_planes *planes,
	const struct gpu_image_box *box,
	struct paint_video_quad *quad)
{
	float left;
	float top;
	float right;
	float bottom;
	float across;
	float down;

	/* A picture that is not turned is read as the box says. */
	if (planes->turn == 0U)
		return;

	/* The shown picture's edges in the target and its texels to a pixel. */
	left = box->source[0];
	top = box->source[1];
	across = box->source[2];
	down = box->source[3];
	if ((planes->turn & 1U) != 0U) {
		right = left + (float)planes->height / across;
		bottom = top + (float)planes->width / down;
	} else {
		right = left + (float)planes->width / across;
		bottom = top + (float)planes->height / down;
	}

	/* The shown corner of the stored picture's first texel, and the directions its rows and columns run from it. */
	switch (planes->turn) {
	case 1U:
		/* From the top right: the stored rows run down, one after another to the left. */
		quad->source[0] = top;
		quad->source[1] = right;
		quad->source[2] = down;
		quad->source[3] = -across;
		quad->swapped = 1;
		break;
	case 2U:
		/* From the bottom right: both run backwards. */
		quad->source[0] = right;
		quad->source[1] = bottom;
		quad->source[2] = -across;
		quad->source[3] = -down;
		break;
	default:
		/* From the bottom left: the stored rows run up, one after another to the right. */
		quad->source[0] = bottom;
		quad->source[1] = left;
		quad->source[2] = -down;
		quad->source[3] = across;
		quad->swapped = 1;
		break;
	}
}

/* Stages a rectangle, unless it is outside the target. */
static int
gpu_stage_rect(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip)
{
	struct gpu_instance instance;
	struct vec_rrect shadow;
	int corner;
	int error;

	/* The rectangle in pixels, scrolled, as the CPU renderer measures it. */
	memset(&instance, 0, sizeof(instance));
	instance.rect[0] = floorf(layout_to_px(item->x) + 0.5f);
	instance.rect[1] = floorf(layout_to_px(item->y - scroll_y) + 0.5f);
	instance.rect[2] = floorf(layout_to_px(item->x + item->width) + 0.5f);
	instance.rect[3] = floorf(layout_to_px(item->y - scroll_y + item->height) + 0.5f);

	/* A piece of a blurred shadow keeps the shadow's shape (not on whole pixels) and its deviation for the shader. */
	if (item->shadow != NULL) {
		paint_shadow_shape(item, scroll_y, &shadow);
		instance.shape[0] = shadow.rect.left;
		instance.shape[1] = shadow.rect.top;
		instance.shape[2] = shadow.rect.right;
		instance.shape[3] = shadow.rect.bottom;
		for (corner = 0; corner < 4; corner++) {
			instance.source[corner] = shadow.radii[corner][0];
			instance.texels[corner] = shadow.radii[corner][1];
		}
		instance.atlas[0] = layout_to_px(item->shadow->deviation);
		instance.atlas[3] = item->shadow->inset ? 1.0f : 0.0f;
	} else if (item->rounded) {
		/* A rounded one keeps its whole rectangle and its radii for the shader, which the cut to the clip below must not move. */
		for (corner = 0; corner < 4; corner++) {
			instance.shape[corner] = instance.rect[corner];
			instance.source[corner] = layout_to_px(item->radius[corner][0]);
			instance.texels[corner] = layout_to_px(item->radius[corner][1]);
		}

		/* A ring keeps its width in whole pixels, which the shader cuts from the shape. */
		instance.atlas[0] = paint_ring_pixels(item, instance.rect[2] - instance.rect[0], instance.rect[3] - instance.rect[1]);
	}

	/* Cut to the clip; a rectangle outside it draws nothing. */
	if (instance.rect[0] < clip->left)
		instance.rect[0] = clip->left;
	if (instance.rect[1] < clip->top)
		instance.rect[1] = clip->top;
	if (instance.rect[2] > clip->right)
		instance.rect[2] = clip->right;
	if (instance.rect[3] > clip->bottom)
		instance.rect[3] = clip->bottom;
	if (instance.rect[2] <= instance.rect[0] || instance.rect[3] <= instance.rect[1])
		return 0;

	/* A rectangle above or below the target draws nothing. */
	if (instance.rect[3] <= 0.0f || instance.rect[1] >= (float)extent.height)
		return 0;

	/* Its color, kind and rounded clip. */
	gpu_color(item->color, instance.color);
	instance.atlas[2] = item->shadow != NULL ? GPU_KIND_SHADOW : item->rounded ? GPU_KIND_ROUND_RECT : GPU_KIND_RECT;
	gpu_round(&instance, clip);

	/* Adds it: a rounded rectangle in pieces when that lets its middle take the short way. */
	if (instance.atlas[2] == GPU_KIND_ROUND_RECT && gpu->draw_mode != PAINT_DRAW_LONG)
		error = gpu_stage_rounded(gpu, &instance, clip);
	else
		error = wb_vector_push(&gpu->staged, &instance);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is staged. */
	return 0;
}

/*
 * Stages a rounded rectangle already cut to its clip and on whole pixels: a large one as seven pieces that do not
 * overlap, its middle band and the parts above and below between the corners as plain rectangles, and the four
 * corners as rounded ones with the whole shape and radii.  A ring, of any size, is its four straight bars as plain
 * rectangles and its four corners as rounded ones, and nothing of its hole.  The pixels of the plain pieces lie
 * outside every corner's box, where the rounded shader would cover them whole, and each piece is cut by the corners
 * of the clips around it that cut its own pixels.  Any other is staged whole.
 */
static int
gpu_stage_rounded(
	struct paint_gpu *gpu,
	const struct gpu_instance *whole,
	const struct paint_clip *clip)
{
	struct gpu_instance piece;
	float boxes[GPU_SPLIT_PIECES][4];
	float cut[GPU_RING_PIECES][4];
	float radius_x[4];
	float radius_y[4];
	float area;
	float ring;
	int corner;
	int count;
	int plain;
	int edge;
	int index;
	int error;
	int fits;
	int middle;

	/* Only a ring or a large one on whole pixels is worth its pieces. */
	ring = whole->atlas[0];
	area = (whole->rect[2] - whole->rect[0]) * (whole->rect[3] - whole->rect[1]);
	fits = 0;
	if (area >= GPU_SPLIT_AREA_MIN || ring > 0.0f)
		fits = 1;
	for (edge = 0; edge < 4; edge++) {
		if (whole->rect[edge] != floorf(whole->rect[edge]))
			fits = 0;
	}

	/* The corners' boxes reach as far as their radii and a ring's width. */
	for (corner = 0; corner < 4; corner++) {
		radius_x[corner] = fmaxf(whole->source[corner], ring);
		radius_y[corner] = fmaxf(whole->texels[corner], ring);
	}

	/* The middle and the corners of one worth splitting. */
	middle = 0;
	if (fits)
		middle = gpu_round_boxes(whole->rect, whole->shape, radius_x, radius_y, boxes);

	/* One without a middle, or not worth splitting, is staged whole. */
	if (!middle) {
		error = wb_vector_push(&gpu->staged, whole);
		if (error != 0)
			return error;

		/* Succeeded: staged whole. */
		return 0;
	}

	/* A ring's bars and corners, or the bands and corners. */
	if (ring > 0.0f) {
		gpu_ring_boxes(whole->shape, ring, (const float (*)[4])boxes, cut);
		count = GPU_RING_PIECES;
		plain = GPU_RING_BARS;
	} else {
		memcpy(cut, boxes, sizeof(boxes));
		count = GPU_SPLIT_PIECES;
		plain = GPU_SPLIT_BANDS;
	}

	/* Each box cut to the rectangle, in this order; an empty one is left out. */
	for (index = 0; index < count; index++) {
		piece = *whole;
		if (cut[index][0] > piece.rect[0])
			piece.rect[0] = cut[index][0];
		if (cut[index][1] > piece.rect[1])
			piece.rect[1] = cut[index][1];
		if (cut[index][2] < piece.rect[2])
			piece.rect[2] = cut[index][2];
		if (cut[index][3] < piece.rect[3])
			piece.rect[3] = cut[index][3];

		/* A box outside the rectangle makes no piece. */
		if (piece.rect[0] >= piece.rect[2] || piece.rect[1] >= piece.rect[3])
			continue;

		/* The bands and bars are plain rectangles, without the shape. */
		if (index < plain) {
			piece.atlas[0] = 0.0f;
			piece.atlas[2] = GPU_KIND_RECT;
			memset(piece.source, 0, sizeof(piece.source));
			memset(piece.texels, 0, sizeof(piece.texels));
			memset(piece.shape, 0, sizeof(piece.shape));
		}

		/* The clips' corners that cut this piece, not those that cut the whole. */
		gpu_round(&piece, clip);

		/* Adds it. */
		error = wb_vector_push(&gpu->staged, &piece);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pieces are staged. */
	return 0;
}

/* Stages each glyph of a text run on whole pixels, copying new glyphs into the atlas. */
static int
gpu_stage_text(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	struct text_system *text,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip)
{
	struct gpu_instance instance;
	struct text_glyph glyph;
	int64_t started;
	uint32_t code_point;
	uint32_t atlas_x;
	uint32_t atlas_y;
	int turned;
	int baseline;
	int pixel;
	int64_t pen;
	int origin_x;
	int origin_y;
	int left;
	int top;
	int right;
	int bottom;
	int origin[2];
	int cut[4];
	size_t index;
	int placed;
	int error;

	/* The baseline on a whole pixel, as the CPU renderer puts it. */
	baseline = (int)floorf(layout_to_px(item->y - scroll_y) + 0.5f);

	/* A run whose line is far outside the target draws nothing. */
	if (!item->vertical && baseline + paint_item_glyph_pixels(item) * 2 < 0)
		return 0;
	if (!item->vertical && baseline - paint_item_glyph_pixels(item) * 2 > (int)extent.height)
		return 0;

	/* Each glyph with ink, filled with the color or the image (which the atlas has to hold first). */
	memset(&instance, 0, sizeof(instance));
	gpu_color(item->color, instance.color);
	instance.atlas[2] = item->vertical == 2 ? GPU_KIND_UP_GLYPH : item->vertical ? GPU_KIND_VERTICAL_GLYPH : GPU_KIND_GLYPH;
	if (item->image != NULL && !gpu_stage_fill(gpu, item, scroll_y, &instance))
		return 0;
	for (index = 0; index < item->glyph_count; index++) {
		/* A horizontal run's glyph is placed by its pen (on quarters of a pixel when the text system asks). */
		pen = (int64_t)item->x + (int64_t)item->glyphs[index].x;
		if (!item->vertical)
			error = text_glyph_at(text, &item->font, item->glyphs[index].code_point, pen, 0, &glyph, &pixel);
		else
			error = text_glyph(text, &item->font, item->glyphs[index].code_point, 0, &glyph);
		if (error != 0) {
			error = paint_glyph_failed(item, item->glyphs[index].code_point, error);
			if (error != 0)
				return error;
			continue;
		}

		/* A glyph without ink (a space) draws nothing. */
		if (glyph.width <= 0 || glyph.height <= 0)
			continue;

		/*
		 * The box's top left, from the pen and the baseline, on whole pixels.  A vertical
		 * run's pen is added to the run's start before it is rounded, once, as a horizontal
		 * run's is and as the CPU renderer puts it.  An upright glyph of a vertical run is
		 * drawn as a horizontal run's is, centred on the em box's middle.
		 */
		code_point = item->glyphs[index].code_point;
		turned = item->vertical == 2 || (item->vertical == 1 &&
		    !TEXT_GLYPH_STANDS(code_point));
		instance.atlas[2] = !turned ? GPU_KIND_GLYPH : item->vertical == 2 ? GPU_KIND_UP_GLYPH : GPU_KIND_VERTICAL_GLYPH;
		if (item->vertical == 1 && !turned) {
			origin_x = (int)floorf(layout_to_px(item->x + item->middle - glyph.advance_units / 2) + 0.5f) + glyph.left;
			origin_y = (int)floorf(layout_to_px(item->y - scroll_y + item->glyphs[index].x +
			    (glyph.advance_units - (layout_unit)(text_face_size(text, glyph.face, &item->font) * 64.0f + 0.5f)) / 2 +
			    text_upright_top(text, &item->font, glyph.face)) + 0.5f) - glyph.top;
		} else if (item->vertical == 2) {
			origin_x = (int)floorf(layout_to_px(item->x) + 0.5f) - glyph.top;
			origin_y = (int)floorf(layout_to_px(item->y - scroll_y - item->glyphs[index].x) + 0.5f) -
			    glyph.left - glyph.width;
		} else if (item->vertical) {
			origin_x = (int)floorf(layout_to_px(item->x) + 0.5f) + glyph.top - glyph.height;
			origin_y = (int)floorf(layout_to_px(item->y - scroll_y + item->glyphs[index].x) + 0.5f) +
			    glyph.left;
		} else {
			origin_x = pixel + glyph.left;
			origin_y = baseline - glyph.top;
		}

		/* The glyph's pixels inside the clip (on whole pixels); none inside draws nothing. */
		left = origin_x;
		top = origin_y;
		right = origin_x + (turned ? glyph.height : glyph.width);
		bottom = origin_y + (turned ? glyph.width : glyph.height);
		if (left < clip->pixel_left)
			left = clip->pixel_left;
		if (top < clip->pixel_top)
			top = clip->pixel_top;
		if (right > clip->pixel_right)
			right = clip->pixel_right;
		if (bottom > clip->pixel_bottom)
			bottom = clip->pixel_bottom;
		if (right <= left || bottom <= top)
			continue;

		/* Its bitmap, only for a glyph inside the clip, drawn the first time it is wanted (one drawn before came with it above). */
		if (glyph.bitmap == NULL) {
			started = wb_stats_now_us();
			if (!item->vertical)
				error = text_glyph_at(text, &item->font, code_point, pen, 1, &glyph, &pixel);
			else
				error = text_glyph(text, &item->font, code_point, 1, &glyph);
			wb_stats_add(WB_STAT_GPU_GLYPH_US, wb_stats_now_us() - started);
			if (error != 0) {
				error = paint_glyph_failed(item, code_point, error);
				if (error != 0)
					return error;
				continue;
			}
			if (glyph.bitmap == NULL)
				continue;
		}

		/* A colour glyph the item draws in its own colours is an image's instance, not a glyph's. */
		if (item->colored && glyph.colored) {
			origin[0] = origin_x;
			origin[1] = origin_y;
			cut[0] = left;
			cut[1] = top;
			cut[2] = right;
			cut[3] = bottom;
			error = gpu_stage_color_glyph(gpu, item, &glyph, turned, origin, cut, clip);
			if (error != 0)
				return error;
			continue;
		}

		/* Its place in the atlas; a glyph the full atlas cannot take is left out of this frame. */
		placed = gpu_place(gpu, &glyph, 0, &atlas_x, &atlas_y);
		if (!placed)
			continue;

		/* The cut rectangle; sideways glyphs retain the uncut origin for rotation. */
		instance.rect[0] = (float)left;
		instance.rect[1] = (float)top;
		instance.rect[2] = (float)right;
		instance.rect[3] = (float)bottom;
		gpu_round(&instance, clip);
		if (turned) {
			instance.atlas[0] = (float)atlas_x;
			instance.atlas[1] = (float)atlas_y;
			instance.source[0] = (float)origin_x;
			instance.source[1] = (float)origin_y;
			instance.source[2] = (float)(item->vertical == 2 ? glyph.width : glyph.height);
		} else {
			instance.atlas[0] = (float)(atlas_x + (uint32_t)(left - origin_x));
			instance.atlas[1] = (float)(atlas_y + (uint32_t)(top - origin_y));

			/* An upright glyph after a turned one is staged as a horizontal run's is. */
			instance.source[0] = 0.0f;
			instance.source[1] = 0.0f;
			instance.source[2] = 0.0f;
		}
		error = wb_vector_push(&gpu->staged, &instance);
		if (error != 0)
			return error;
	}

	/* Succeeded: the run's glyphs are staged. */
	return 0;
}

/*
 * Sets up the instance of a text item's glyphs that show an image: the
 * image's place in the atlas (every step-th texel of a large one), its size
 * there, and the tile's top left on whole pixels with the texels to a pixel,
 * as the CPU renderer finds them.  0 when the image has no pixels or the
 * atlas no room (the glyphs are left out of this frame); at the coarsest the
 * glyphs take the image's middle color instead.
 */
static int
gpu_stage_fill(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	layout_unit scroll_y,
	struct gpu_instance *instance)
{
	struct paint_gpu_image part;
	const struct img_bitmap *image;
	uint32_t atlas_x;
	uint32_t atlas_y;
	float left;
	float top;
	float period_x;
	float period_y;
	int stepped;
	int placed;

	/* The stand-in of a video has no pixels. */
	image = item->image;
	if (image->pixels == NULL || image->width <= 0 || image->height <= 0)
		return 0;

	/* The tile on whole pixels, and its texels to a pixel. */
	left = floorf(layout_to_px(item->x + item->fill_x) + 0.5f);
	top = floorf(layout_to_px(item->y - scroll_y + item->fill_y) + 0.5f);
	period_x = layout_to_px(item->fill_width);
	period_y = layout_to_px(item->fill_height);
	instance->shape[2] = left;
	instance->shape[3] = top;
	instance->texels[0] = (float)image->width;
	instance->texels[1] = (float)image->height;
	instance->texels[2] = period_x > 0.0f ? (float)image->width / period_x : 0.0f;
	instance->texels[3] = period_y > 0.0f ? (float)image->height / period_y : 0.0f;

	/* Its pixels in the atlas: a small image whole, another (or any of a frame that does not fit) every step-th texel of the whole of it. */
	stepped = gpu_image_stepped(gpu, image);
	if (stepped) {
		gpu_whole_part(gpu, image, gpu_step(instance->texels[2], instance->texels[3]) << gpu->coarse, &part);
		placed = gpu_place_part(gpu, image, &part, &atlas_x, &atlas_y);
		instance->texels[0] = (float)part.crop_width;
		instance->texels[1] = (float)part.crop_height;
		instance->texels[2] = period_x > 0.0f ? (float)part.crop_width / period_x : 0.0f;
		instance->texels[3] = period_y > 0.0f ? (float)part.crop_height / period_y : 0.0f;
	} else {
		placed = gpu_place_image(gpu, image, &atlas_x, &atlas_y);
	}

	/* No room even at the coarsest: the glyphs take the color of the image's middle texel. */
	if (!placed) {
		if (gpu->coarse != GPU_COARSE_MAX)
			return 0;
		gpu_color(image->pixels[(size_t)(image->height / 2) * (size_t)image->width + (size_t)(image->width / 2)], instance->color);
		return 1;
	}
	instance->shape[0] = (float)atlas_x;
	instance->shape[1] = (float)atlas_y;
	instance->atlas[3] = 1.0f;
	return 1;
}

/*
 * Finds a glyph's place in the atlas, copying its bitmap there the first
 * time; zero when the atlas has no room (it starts over next frame).
 */
static int
gpu_place(
	struct paint_gpu *gpu,
	const struct text_glyph *glyph,
	int turn,
	uint32_t *x,
	uint32_t *y)
{
	struct paint_gpu_slot *slot;
	const uint8_t *source;
	uint32_t *target;
	uint32_t width;
	uint32_t height;
	uint32_t left;
	uint32_t top;
	uint32_t row;
	uint32_t column;
	int64_t started;
	int placed;
	int error;

	/* Grows the table when adding would fill more than half of it. */
	if ((gpu->slot_count + 1U) * 2U > gpu->slot_capacity) {
		error = gpu_slots_grow(gpu);
		if (error != 0)
			return 0;
	}

	/*
	 * A glyph placed before is where it was put.  A turned copy of a colour
	 * glyph has a key of its own: its bitmap holds four bytes a pixel, so
	 * the two bytes past its first are no other glyph's bitmap.
	 */
	slot = gpu_slot(gpu, glyph->bitmap + turn);
	if (slot->bitmap != NULL) {
		*x = slot->x;
		*y = slot->y;
		return 1;
	}

	/* A new glyph: the time of putting it in the atlas is counted. */
	started = wb_stats_now_us();

	/* Room on the shelves; a glyph that does not fit waits for the atlas to start over.  A turned glyph lies on its side. */
	width = (uint32_t)glyph->width;
	height = (uint32_t)glyph->height;
	if (turn != 0) {
		width = (uint32_t)glyph->height;
		height = (uint32_t)glyph->width;
	}
	placed = gpu_shelf(gpu, width, height, &left, &top);
	if (!placed)
		return 0;

	/* Copies the coverage into every channel of the texels, or a colour glyph's words as they are. */
	wb_stats_add(WB_STAT_GPU_ATLAS_UPLOAD_BYTES, (int64_t)width * (int64_t)height * 4);
	if (glyph->colored) {
		gpu_place_colored(gpu, glyph, turn, left, top, width, height);
	} else {
		for (row = 0U; row < height; row++) {
			source = glyph->bitmap + (size_t)row * width;
			target = (uint32_t *)(void *)(gpu->atlas_map + (size_t)(top + row) * gpu->atlas_pitch + (size_t)left * 4U);
			for (column = 0U; column < width; column++)
				target[column] = (uint32_t)source[column] * 0x01010101U;
		}
	}

	/* Records the place. */
	slot->bitmap = glyph->bitmap + turn;
	slot->x = left;
	slot->y = top;
	gpu->slot_count++;
	wb_stats_add(WB_STAT_GPU_GLYPH_US, wb_stats_now_us() - started);

	/* Succeeded: the glyph is in the atlas. */
	*x = slot->x;
	*y = slot->y;
	return 1;
}

/*
 * Copies a colour glyph's premultiplied words into its atlas rectangle (left,
 * top, width by height, the rectangle's own size): as they are (turn 0), turned
 * clockwise (1) or counterclockwise (2), as the sideways glyphs' kinds find
 * their texels.
 */
static void
gpu_place_colored(
	struct paint_gpu *gpu,
	const struct text_glyph *glyph,
	int turn,
	uint32_t left,
	uint32_t top,
	uint32_t width,
	uint32_t height)
{
	const uint32_t *words;
	uint32_t *target;
	uint32_t row;
	uint32_t column;

	/* The glyph's words, rows of its own width. */
	words = (const uint32_t *)(const void *)glyph->bitmap;

	/* Each row of the rectangle. */
	for (row = 0U; row < height; row++) {
		target = (uint32_t *)(void *)(gpu->atlas_map + (size_t)(top + row) * gpu->atlas_pitch + (size_t)left * 4U);
		if (turn == 0) {
			memcpy(target, words + (size_t)row * width, (size_t)width * 4U);
		} else if (turn == 1) {
			for (column = 0U; column < width; column++)
				target[column] = words[(size_t)((uint32_t)glyph->height - 1U - column) * (size_t)glyph->width + row];
		} else {
			for (column = 0U; column < width; column++)
				target[column] = words[(size_t)column * (size_t)glyph->width + ((uint32_t)glyph->width - 1U - row)];
		}
	}
}

/*
 * Stages a colour glyph in its own colours as an image's instance from the
 * atlas: origin is the box's top left before the cut and cut the rectangle
 * (left, top, right, bottom) inside the clip.  A glyph the full atlas cannot
 * take is left out of this frame, as a coverage glyph is.
 */
static int
gpu_stage_color_glyph(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	const struct text_glyph *glyph,
	int turned,
	const int *origin,
	const int *cut,
	const struct paint_clip *clip)
{
	struct gpu_instance instance;
	uint32_t atlas_x;
	uint32_t atlas_y;
	int width;
	int height;
	int turn;
	int placed;
	int error;

	/* Which way the copy in the atlas is turned (a horizontal or an upright glyph's is not). */
	turn = 0;
	if (turned && item->vertical == 2) {
		turn = 2;
	} else if (turned) {
		turn = 1;
	}

	/* The picture's place in the atlas, copied there the first time. */
	placed = gpu_place(gpu, glyph, turn, &atlas_x, &atlas_y);
	if (!placed)
		return 0;

	/* The box's size as it is drawn. */
	width = glyph->width;
	height = glyph->height;
	if (turn != 0) {
		width = glyph->height;
		height = glyph->width;
	}

	/* An image instance that reads the texel under each pixel's centre, faded by the item's alpha. */
	memset(&instance, 0, sizeof(instance));
	instance.rect[0] = (float)cut[0];
	instance.rect[1] = (float)cut[1];
	instance.rect[2] = (float)cut[2];
	instance.rect[3] = (float)cut[3];
	instance.atlas[0] = (float)atlas_x;
	instance.atlas[1] = (float)atlas_y;
	instance.atlas[2] = GPU_KIND_IMAGE;
	instance.source[0] = (float)origin[0];
	instance.source[1] = (float)origin[1];
	instance.source[2] = 1.0f;
	instance.source[3] = 1.0f;
	instance.texels[0] = (float)width;
	instance.texels[1] = (float)height;
	instance.shape[0] = 1.0f;
	instance.color[3] = (float)(item->color >> 24) / 255.0f;
	gpu_round(&instance, clip);

	/* The instance joins the frame's. */
	error = wb_vector_push(&gpu->staged, &instance);
	if (error != 0)
		return error;

	/* Succeeded: the glyph is staged. */
	return 0;
}

/*
 * Stages an image item as one instance: its rectangle cut to the clip,
 * its place in the atlas, and the unclipped rectangle's top left with the
 * image's texels to a pixel, from which the shader finds the texel under
 * each pixel as the CPU renderer does.
 */
static int
gpu_stage_image(
	struct paint_gpu *gpu,
	struct gpu_level *level,
	const struct paint_item *item,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip)
{
	struct gpu_instance instance;
	size_t texture;
	int drawn;
	int error;

	/* Its instance, if it draws anything. */
	drawn = gpu_image_instance(gpu, item, scroll_y, extent, clip, &instance, &texture);
	if (drawn == GPU_IMAGE_NONE)
		return 0;
	error = wb_vector_push(&gpu->staged, &instance);
	if (error != 0)
		return error;

	/* One drawn from a texture of its own is a command of its own. */
	if (drawn == GPU_IMAGE_TEXTURE)
		return gpu_level_texture(level, gpu->staged.count - 1U, texture);

	/* Succeeded: the image is staged. */
	return 0;
}

/*
 * Measures where an image item whose texels are texel_width by texel_height
 * is drawn in a target: its rectangle in pixels, scrolled, as the CPU
 * renderer measures it, cut to the clip, and the uncut left and top with the
 * texels to a pixel.  Reports whether any of it is drawn (0: none).
 */
static int
gpu_image_box(
	const struct paint_item *item,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip,
	int texel_width,
	int texel_height,
	struct gpu_image_box *box)
{
	/* The rectangle in pixels, scrolled, as the CPU renderer measures it. */
	box->rect[0] = floorf(layout_to_px(item->x) + 0.5f);
	box->rect[1] = floorf(layout_to_px(item->y - scroll_y) + 0.5f);
	box->rect[2] = floorf(layout_to_px(item->x + item->width) + 0.5f);
	box->rect[3] = floorf(layout_to_px(item->y - scroll_y + item->height) + 0.5f);

	/* Where the image starts and its texels to a pixel, before the cut. */
	box->source[0] = box->rect[0];
	box->source[1] = box->rect[1];
	box->source[2] = box->rect[2] > box->rect[0] ? (float)texel_width / (box->rect[2] - box->rect[0]) : 0.0f;
	box->source[3] = box->rect[3] > box->rect[1] ? (float)texel_height / (box->rect[3] - box->rect[1]) : 0.0f;

	/* Cut to the clip; an image outside it draws nothing. */
	if (box->rect[0] < clip->left)
		box->rect[0] = clip->left;
	if (box->rect[1] < clip->top)
		box->rect[1] = clip->top;
	if (box->rect[2] > clip->right)
		box->rect[2] = clip->right;
	if (box->rect[3] > clip->bottom)
		box->rect[3] = clip->bottom;
	if (box->rect[2] <= box->rect[0] || box->rect[3] <= box->rect[1])
		return 0;

	/* An image above or below the target draws nothing. */
	if (box->rect[3] <= 0.0f || box->rect[1] >= (float)extent.height)
		return 0;

	/* Succeeded: the image is drawn in the box. */
	return 1;
}

/*
 * Makes the instance of an image item (an image shown smaller than it is is
 * drawn from a texture of the shown texels at fewer texels, a large image, or a
 * smooth one shrunk by two or more, without a texture of its own is placed in
 * the atlas as a texel for every step of it, or of the part it shows):
 * GPU_IMAGE_NONE when it draws nothing (or does not fit the atlas),
 * GPU_IMAGE_ATLAS when it reads the atlas (or, when even the coarsest staging
 * has no room for it, is a rectangle of its middle color), GPU_IMAGE_TEXTURE
 * when it reads the texture at *texture.
 */
static int
gpu_image_instance(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip,
	struct gpu_instance *out,
	size_t *texture)
{
	struct gpu_instance instance;
	struct gpu_image_box box;
	struct paint_item shown_item;
	struct img_bitmap shown;
	uint32_t atlas_x;
	uint32_t atlas_y;
	uint32_t texel_x;
	uint32_t texel_y;
	uint32_t texture_width;
	uint32_t texture_height;
	uint32_t step;
	uint32_t held;
	int rect[4];
	int texel_width;
	int texel_height;
	int stepped;
	int placed;
	int drawn;
	int taken;
	int textured;
	int wanted;
	int visible;
	int error;
	uint32_t dropped;

	/* The stand-in of a video has no pixels for the atlas. */
	drawn = img_bitmap_drawn(item->image);
	if (!drawn)
		return GPU_IMAGE_NONE;

	/* A gradient's ramp is read by its geometry, not stretched over the item. */
	if (item->image->ramp.kind != IMG_RAMP_NONE) {
		drawn = gpu_ramp_instance(gpu, item, scroll_y, extent, clip, out, texture);
		return drawn;
	}

	/* The texels stretched over the item: the whole image, or the rectangle of it the item names. */
	texel_x = 0U;
	texel_y = 0U;
	texel_width = item->image->width;
	texel_height = item->image->height;
	if (paint_item_texels(item)) {
		texel_x = (uint32_t)item->texel_x;
		texel_y = (uint32_t)item->texel_y;
		texel_width = item->texel_width;
		texel_height = item->texel_height;
	}

	/* Where the image is drawn; one outside its clip or the target draws nothing. */
	visible = gpu_image_box(item, scroll_y, extent, clip, texel_width, texel_height, &box);
	if (!visible)
		return GPU_IMAGE_NONE;

	/* The instance's rectangle, its start and step, and the texels it stretches. */
	memset(&instance, 0, sizeof(instance));
	memcpy(instance.rect, box.rect, sizeof(instance.rect));
	memcpy(instance.source, box.source, sizeof(instance.source));
	instance.texels[0] = (float)texel_width;
	instance.texels[1] = (float)texel_height;

	/*
	 * A canvas that keeps a record is drawn from a texture the GPU draws from it, its frame taken first so that the
	 * picture shows all that was drawn.  A canvas that cannot have one is drawn into pixels on the CPU, and the
	 * whole of it counts as changed, since the pixels around a changed rectangle may differ from the GPU's.
	 */
	taken = 0;
	if (item->image->shared != NULL) {
		taken = shared_image_take(gpu, item->image, texture);
		if (!taken)
			return GPU_IMAGE_NONE;
	} else if (item->image->record != NULL || item->image->drawn != NULL) {
		error = canvas_present(item->image);
		if (error != 0) {
			/* The next frame tries again, rather than repeat this one without the picture. */
			gpu->replay_blocked = 1;
			gpu->image_missing = 1;
			return GPU_IMAGE_NONE;
		}
		taken = canvas_target_take(gpu, item->image, texture);
		if (!taken) {
			error = canvas_shown(item->image, &shown);
			if (error != 0) {
				/* The pixels could not be made either: the frame is drawn without the canvas, and the next tries again. */
				gpu->replay_blocked = 1;
				gpu->image_missing = 1;
				return GPU_IMAGE_NONE;
			}
			shown.changed_since = 0U;

			/* The item, with those pixels. */
			shown_item = *item;
			shown_item.image = &shown;
			item = &shown_item;
		}
	}

	/* A canvas's picture or a large image is drawn from a texture of its own: the shader reads the rectangle of texels from its first, in a texture of the size it is told. */
	textured = taken;
	held = 1U;
	if (!textured) {
		rect[0] = (int)texel_x;
		rect[1] = (int)texel_y;
		rect[2] = (int)texel_x + texel_width;
		rect[3] = (int)texel_y + texel_height;
		step = gpu_texture_step(gpu, item, instance.source[2], instance.source[3]);
		wanted = texture_wanted(gpu, item->image, rect, step);
		if (wanted)
			textured = texture_take(gpu, item->image, rect, step, item->nearest, texture, &held);
	}
	if (textured) {
		texture_size(gpu, *texture, &texture_width, &texture_height);
		instance.atlas[0] = (float)texel_x;
		instance.atlas[1] = (float)texel_y;
		instance.texels[2] = (float)texture_width;
		instance.texels[3] = (float)texture_height;

		/* A shrunk copy starts at the shown texels' first and holds one texel for every held of them on a side. */
		if (held > 1U) {
			instance.atlas[0] = 0.0f;
			instance.atlas[1] = 0.0f;
			instance.source[2] /= (float)held;
			instance.source[3] /= (float)held;
			instance.texels[0] = (float)(((uint32_t)texel_width + held - 1U) / held);
			instance.texels[1] = (float)(((uint32_t)texel_height + held - 1U) / held);
		}
		gpu_image_finish(&instance, item, clip);
		*out = instance;
		return GPU_IMAGE_TEXTURE;
	}

	/*
	 * Its pixels in the atlas (the shader reads the rectangle of texels from
	 * its first): a small image goes there as it is, another (or any of a
	 * frame that does not fit) as a texel for every step of its texels.  So
	 * does a smooth image shrunk by two or more, whose texels are then the
	 * means of the steps.
	 */
	dropped = gpu->dropped;
	stepped = gpu_image_stepped(gpu, item->image);
	step = gpu_step(instance.source[2], instance.source[3]);
	if (!item->nearest && step > 1U)
		stepped = 1;
	if (stepped) {
		placed = gpu_stage_part(gpu, item, extent, &instance, texel_x, texel_y, &atlas_x, &atlas_y);
	} else {
		placed = gpu_place_image(gpu, item->image, &atlas_x, &atlas_y);
		atlas_x += texel_x;
		atlas_y += texel_y;
	}

	/* No room even at the coarsest: the image is a rectangle of its color, rather than nothing. */
	if (!placed) {
		if (gpu->coarse != GPU_COARSE_MAX || gpu->dropped == dropped)
			return GPU_IMAGE_NONE;
		gpu_image_flat(item, extent, clip, texel_x, texel_y, &instance);
		*out = instance;
		return GPU_IMAGE_ATLAS;
	}
	instance.atlas[0] = (float)atlas_x;
	instance.atlas[1] = (float)atlas_y;
	gpu_image_finish(&instance, item, clip);
	*out = instance;
	return GPU_IMAGE_ATLAS;
}

/*
 * Makes the instance of a gradient's ramp item, as gpu_image_instance does an image's: the item's rectangle cut to the
 * clip, what places the ramp on its uncut whole pixels, and the ramp's texels, whole in a texture of their own when it
 * is large enough for one and as they are in the atlas else.  GPU_IMAGE_NONE when it draws nothing or does not fit.
 */
static int
gpu_ramp_instance(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	layout_unit scroll_y,
	VkExtent2D extent,
	const struct paint_clip *clip,
	struct gpu_instance *out,
	size_t *texture)
{
	const struct img_bitmap *image;
	struct gpu_instance instance;
	struct gpu_image_box box;
	uint32_t atlas_x;
	uint32_t atlas_y;
	uint32_t texture_width;
	uint32_t texture_height;
	uint32_t held;
	float width;
	float height;
	int rect[4];
	int visible;
	int wanted;
	int textured;
	int placed;

	/* Where the item is drawn; one outside its clip or the target draws nothing. */
	image = item->image;
	visible = gpu_image_box(item, scroll_y, extent, clip, image->width, image->height, &box);
	if (!visible)
		return GPU_IMAGE_NONE;

	/* The instance's rectangle, and what places the ramp on the uncut one, as the CPU renderer measures it. */
	memset(&instance, 0, sizeof(instance));
	memcpy(instance.rect, box.rect, sizeof(instance.rect));
	width = floorf(layout_to_px(item->x + item->width) + 0.5f) - box.source[0];
	height = floorf(layout_to_px(item->y - scroll_y + item->height) + 0.5f) - box.source[1];
	img_ramp_place(&image->ramp, box.source[0], box.source[1], width, height, instance.source);
	instance.texels[0] = image->ramp.factor;
	instance.texels[1] = image->ramp.bias;
	instance.shape[2] = (float)image->ramp.rows;
	instance.shape[3] = image->ramp.turn;
	instance.atlas[0] = (float)image->ramp.kind;
	instance.atlas[1] = image->ramp.repeating ? 1.0f : 0.0f;
	instance.atlas[2] = GPU_KIND_RAMP;
	instance.color[3] = (float)(item->color >> 24) / 255.0f;
	gpu_round(&instance, clip);

	/* The ramp's texels, never shrunk (its shader reads them by their places): a texture of their own, else the atlas. */
	rect[0] = 0;
	rect[1] = 0;
	rect[2] = image->width;
	rect[3] = image->height;
	textured = 0;
	held = 1U;
	wanted = texture_wanted(gpu, image, rect, 1U);
	if (wanted)
		textured = texture_take(gpu, image, rect, 1U, 1, texture, &held);
	if (textured) {
		texture_size(gpu, *texture, &texture_width, &texture_height);
		instance.texels[2] = (float)texture_width;
		instance.texels[3] = (float)texture_height;
		*out = instance;
		return GPU_IMAGE_TEXTURE;
	}
	placed = gpu_place_image(gpu, image, &atlas_x, &atlas_y);
	if (!placed)
		return GPU_IMAGE_NONE;
	instance.shape[0] = (float)atlas_x;
	instance.shape[1] = (float)atlas_y;
	*out = instance;
	return GPU_IMAGE_ATLAS;
}

/* Completes an image's instance (its place and texels are set) with its kind, alpha, tint and rounded clip. */
static void
gpu_image_finish(
	struct gpu_instance *instance,
	const struct paint_item *item,
	const struct paint_clip *clip)
{
	instance->atlas[2] = GPU_KIND_IMAGE;

	/* An image scaled by its nearest texels reads the texel under each pixel's centre, the first of two when the centre is on their edge. */
	if (item->nearest) {
		instance->shape[0] = 1.0f;
		if (instance->source[2] > 0.0f)
			instance->source[0] += PAINT_NEAREST_TIE / instance->source[2];
		if (instance->source[3] > 0.0f)
			instance->source[1] += PAINT_NEAREST_TIE / instance->source[3];
	}

	/* The image's alpha scales its texels'; a mask's texels cover the item's color. */
	instance->color[3] = (float)(item->color >> 24) / 255.0f;
	if (item->tint) {
		gpu_color(item->color, instance->color);
		instance->atlas[3] = 1.0f;
	}
	gpu_round(instance, clip);
}

/*
 * Places a texel for every step of an image's texels (their mean, or the one in
 * their middle for a picture shown by its nearest texels), the step being the
 * texels a pixel shows (a power of two, doubled for a frame that does not fit),
 * of the rectangle of texels from (texel_x, texel_y) the instance reads: all of
 * it when that is small, otherwise the part an instance's cut rectangle shows,
 * widened to a grid.  Moves the instance's origin, scale and texel count to
 * what is placed, so that the shader finds the same texels in it.  0 when it
 * does not fit.
 *
 * gpu_group_held tells what this placed for a picture shown whole at a texel
 * a pixel (the step of the frame, gpu_whole_part): the two agree, or a
 * picture staged without its pixels is copied from where they are not.
 */
static int
gpu_stage_part(
	struct paint_gpu *gpu,
	const struct paint_item *item,
	VkExtent2D extent,
	struct gpu_instance *instance,
	uint32_t texel_x,
	uint32_t texel_y,
	uint32_t *x,
	uint32_t *y)
{
	struct paint_gpu_image part;
	float top;
	float bottom;
	float first_x;
	float first_y;
	float last_x;
	float last_y;
	uint32_t width;
	uint32_t height;

	/* No scale, no texels. */
	if (instance->source[2] <= 0.0f || instance->source[3] <= 0.0f)
		return 0;

	/* The texels under the first and the last pixel the cut shows (within the target), as the shader finds them. */
	top = instance->rect[1] < 0.0f ? 0.0f : instance->rect[1];
	bottom = instance->rect[3] > (float)extent.height ? (float)extent.height : instance->rect[3];
	first_x = floorf((instance->rect[0] + 0.5f - instance->source[0]) * instance->source[2]);
	first_y = floorf((top + 0.5f - instance->source[1]) * instance->source[3]);
	last_x = floorf((instance->rect[2] - 0.5f - instance->source[0]) * instance->source[2]);
	last_y = floorf((bottom - 0.5f - instance->source[1]) * instance->source[3]);
	if (first_x < 0.0f)
		first_x = 0.0f;
	if (first_y < 0.0f)
		first_y = 0.0f;
	if (last_x > instance->texels[0] - 1.0f)
		last_x = instance->texels[0] - 1.0f;
	if (last_y > instance->texels[1] - 1.0f)
		last_y = instance->texels[1] - 1.0f;
	if (last_x < first_x || last_y < first_y)
		return 0;

	/* A texel for each pixel at least, fewer when the frame's images do not fit. */
	memset(&part, 0, sizeof(part));
	part.step = gpu_step(instance->source[2], instance->source[3]) << gpu->coarse;

	/* A rectangle small at that step is placed whole, for a scroll to find it as it is. */
	if (instance->texels[0] <= (float)(part.step * (gpu->atlas_size / 2U)) && instance->texels[1] <= (float)(part.step * (gpu->atlas_size / 2U))) {
		first_x = 0.0f;
		first_y = 0.0f;
		last_x = instance->texels[0] - 1.0f;
		last_y = instance->texels[1] - 1.0f;
	}

	/* Fewer texels while what the cut shows, from a step's first texel, is larger than the atlas. */
	while (last_x - floorf(first_x / (float)part.step) * (float)part.step >= (float)(part.step * gpu->atlas_size) ||
	       last_y - floorf(first_y / (float)part.step) * (float)part.step >= (float)(part.step * gpu->atlas_size))
		part.step *= 2U;

	/* The part's edges go out to the grid, or to whole steps where the grid does not fit. */
	gpu_part_range(instance->texels[0], part.step, gpu->atlas_size, &first_x, &last_x);
	gpu_part_range(instance->texels[1], part.step, gpu->atlas_size, &first_y, &last_y);

	/* What the part holds. */
	width = (uint32_t)(last_x - first_x) + 1U;
	height = (uint32_t)(last_y - first_y) + 1U;
	part.serial = item->image->serial;
	part.mean = !item->nearest;
	part.crop_x = texel_x + (uint32_t)first_x;
	part.crop_y = texel_y + (uint32_t)first_y;
	part.crop_width = (width + part.step - 1U) / part.step;
	part.crop_height = (height + part.step - 1U) / part.step;
	part.end_x = part.crop_x + width;
	part.end_y = part.crop_y + height;
	if (!gpu_place_part(gpu, item->image, &part, x, y))
		return 0;

	/* The instance reads the part: its origin moved by the part's first texel, its scale and count in the part's texels. */
	instance->source[0] += first_x / instance->source[2];
	instance->source[1] += first_y / instance->source[3];
	instance->source[2] /= (float)part.step;
	instance->source[3] /= (float)part.step;
	instance->texels[0] = (float)part.crop_width;
	instance->texels[1] = (float)part.crop_height;
	return 1;
}

/*
 * The texels of an image that one texel in the atlas stands for: the largest
 * power of two that is no more than a pixel shows on either axis (1 for an
 * image shown larger).
 */
static uint32_t
gpu_step(
	float across,
	float down)
{
	float texels;
	uint32_t step;

	/* The axis with fewer texels to a pixel. */
	texels = down;
	if (across < down)
		texels = across;

	/* Doubles while the pixel still shows that many. */
	step = 1U;
	while (step < GPU_STEP_MAX && (float)(step * 2U) <= texels)
		step *= 2U;

	/* Succeeded: the step. */
	return step;
}

/*
 * The step of the texture of its own an image item shown with across and down
 * texels to a pixel is drawn from: the same as in the atlas, but 1 for a
 * picture drawn again that fits whole, and 1 for a pixelated picture, which is
 * not averaged.
 */
static uint32_t
gpu_texture_step(
	const struct paint_gpu *gpu,
	const struct paint_item *item,
	float across,
	float down)
{
	uint32_t step;

	/* A pixelated picture keeps every texel, for each pixel to show the one under its centre. */
	if (item->nearest)
		return 1U;

	/* A texel for each pixel at least. */
	step = gpu_step(across, down);
	step = texture_step(gpu, item->image, step);

	/* Succeeded: the step. */
	return step;
}

/*
 * Whether an image the atlas holds is placed as a texel for every step of its
 * texels (or of a part's) rather than as it is: one of as many texels as a
 * texture is made for, one longer than the atlas on a side, and any of a frame
 * that does not fit.  The staging of image items, that of the glyphs that show
 * an image and the check of a group's picture all ask here, so that they look
 * for the same place (an image item also places so a smooth image it shrinks
 * by two or more).
 */
static int
gpu_image_stepped(
	const struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	uint64_t texels;

	/* A frame that does not fit halves the texels of every image. */
	if (gpu->coarse != 0U)
		return 1;

	/* A large one. */
	texels = (uint64_t)image->width * (uint64_t)image->height;
	if (texels >= PAINT_GPU_TEXTURE_TEXELS_MIN)
		return 1;

	/* A thin one the atlas cannot hold as it is. */
	if ((uint32_t)image->width > gpu->atlas_size || (uint32_t)image->height > gpu->atlas_size)
		return 1;

	/* A small one goes as it is. */
	return 0;
}

/* Sets up the part that is the whole of an image at a step, the step doubled until the part fits the atlas. */
static void
gpu_whole_part(
	const struct paint_gpu *gpu,
	const struct img_bitmap *image,
	uint32_t step,
	struct paint_gpu_image *part)
{
	uint32_t width;
	uint32_t height;

	/* Fewer texels while the image is longer than the atlas on a side. */
	width = (uint32_t)image->width;
	height = (uint32_t)image->height;
	while (width > step * gpu->atlas_size || height > step * gpu->atlas_size)
		step *= 2U;

	/* The whole rectangle of the image's texels. */
	memset(part, 0, sizeof(*part));
	part->serial = image->serial;
	part->step = step;
	part->crop_width = (width + step - 1U) / step;
	part->crop_height = (height + step - 1U) / step;
	part->end_x = width;
	part->end_y = height;
}

/* The texel in the middle of the step that starts at a texel, before the end. */
static uint32_t
gpu_middle(
	uint32_t first,
	uint32_t step,
	uint32_t end)
{
	/* The last step may be short: its middle is past the end. */
	if (first + step / 2U >= end)
		return end - 1U;

	/* Succeeded: the middle texel. */
	return first + step / 2U;
}

/*
 * Widens the texels a cut shows on one axis (first to last, of texels) out to
 * the grid of parts, or only to a step's first texel when the grid's part
 * would be larger than the atlas.
 */
static void
gpu_part_range(
	float texels,
	uint32_t step,
	uint32_t atlas_size,
	float *first,
	float *last)
{
	float grid;
	float low;
	float high;

	/* The grid's edges around the shown texels, cut to the image. */
	grid = (float)(GPU_PART_GRID * step);
	low = floorf(*first / grid) * grid;
	high = floorf(*last / grid) * grid + grid - 1.0f;
	if (high > texels - 1.0f)
		high = texels - 1.0f;
	if (high - low < (float)(step * atlas_size)) {
		*first = low;
		*last = high;
		return;
	}

	/* Too large: from the step's first texel, so that a scroll samples the same ones. */
	*first = floorf(*first / (float)step) * (float)step;
}

/*
 * Turns the cut instance of an image item into a plain rectangle of the color
 * of the middle texel of what it shows, with the item's alpha (a mask covers
 * the item's color by the texel's).
 */
static void
gpu_image_flat(
	const struct paint_item *item,
	VkExtent2D extent,
	const struct paint_clip *clip,
	uint32_t texel_x,
	uint32_t texel_y,
	struct gpu_instance *instance)
{
	struct gpu_instance flat;
	float top;
	float bottom;
	float across;
	float down;
	float alpha;
	uint32_t pixel;

	/* The texel under the middle of the shown pixels, within the rectangle of texels. */
	top = instance->rect[1];
	if (top < 0.0f)
		top = 0.0f;
	bottom = instance->rect[3];
	if (bottom > (float)extent.height)
		bottom = (float)extent.height;
	across = floorf(((instance->rect[0] + instance->rect[2]) * 0.5f - instance->source[0]) * instance->source[2]);
	down = floorf(((top + bottom) * 0.5f - instance->source[1]) * instance->source[3]);
	across = fminf(fmaxf(across, 0.0f), instance->texels[0] - 1.0f);
	down = fminf(fmaxf(down, 0.0f), instance->texels[1] - 1.0f);
	pixel = item->image->pixels[(size_t)(texel_y + (uint32_t)down) * (size_t)item->image->width + (size_t)(texel_x + (uint32_t)across)];

	/* The rectangle of that color. */
	memset(&flat, 0, sizeof(flat));
	memcpy(flat.rect, instance->rect, sizeof(flat.rect));
	gpu_color(pixel, flat.color);
	alpha = flat.color[3];

	/* A mask covers the item's color by the texel's alpha; any other picture keeps the texel's color with the item's alpha. */
	if (item->tint)
		gpu_color(item->color, flat.color);
	else
		flat.color[3] = (float)(item->color >> 24) / 255.0f;
	flat.color[3] *= alpha;
	flat.atlas[2] = GPU_KIND_RECT;
	gpu_round(&flat, clip);
	*instance = flat;
}

/*
 * Finds the place in the atlas of a part of an image (a part placed before
 * in this round is where it was put), copying its texels there the first
 * time; 0 when it does not fit.  The next frame of a moving picture goes
 * where its last one was (gpu_place_again).
 */
static int
gpu_place_part(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const struct paint_gpu_image *part,
	uint32_t *x,
	uint32_t *y)
{
	struct paint_gpu_image *known;
	struct paint_gpu_image place;
	const uint32_t *row_pixels;
	uint32_t *out;
	uint32_t row;
	uint32_t column;
	uint32_t source_row;
	uint32_t source_column;
	size_t index;
	int region[4];
	int placed;
	int error;

	/* The same part placed before. */
	for (index = 0; index < gpu->images.count; index++) {
		known = wb_vector_at(&gpu->images, index);
		if (known->serial == part->serial && known->step == part->step && known->crop_x == part->crop_x &&
		    known->crop_y == part->crop_y && known->crop_width == part->crop_width && known->crop_height == part->crop_height &&
		    known->end_x == part->end_x && known->end_y == part->end_y && known->mean == part->mean) {
			known->used = gpu->frame;
			*x = known->x;
			*y = known->y;
			return 1;
		}
	}

	/* The place the part takes, of this frame and of a moving picture's lineage. */
	place = *part;
	if (image->moving != 0)
		place.lineage = image->lineage;
	place.used = gpu->frame;

	/* A moving picture's next frame is written over its last one, or takes room of its own on the shelves. */
	known = gpu_place_again(gpu, image, &place);
	if (known != NULL) {
		place.x = known->x;
		place.y = known->y;
	} else {
		placed = gpu_shelf(gpu, part->crop_width, part->crop_height, &place.x, &place.y);
		if (!placed) {
			gpu->image_refused = 1;
			return 0;
		}
	}

	/* Its texels, one for every step of the image's from its first: their mean, or the one in their middle. */
	wb_stats_add(WB_STAT_GPU_ATLAS_UPLOAD_BYTES, (int64_t)part->crop_width * (int64_t)part->crop_height * 4);
	if (part->mean) {
		region[0] = (int)part->crop_x;
		region[1] = (int)part->crop_y;
		region[2] = (int)part->end_x;
		region[3] = (int)part->end_y;
		texture_shrink(gpu->atlas_map + (size_t)place.y * gpu->atlas_pitch + (size_t)place.x * 4U, gpu->atlas_pitch, image, region, part->step);
	} else {
		for (row = 0U; row < part->crop_height; row++) {
			source_row = gpu_middle(part->crop_y + row * part->step, part->step, part->end_y);
			row_pixels = image->pixels + (size_t)source_row * (size_t)image->width;
			out = (uint32_t *)(void *)(gpu->atlas_map + (size_t)(place.y + row) * gpu->atlas_pitch + (size_t)place.x * 4U);
			for (column = 0U; column < part->crop_width; column++) {
				source_column = gpu_middle(part->crop_x + column * part->step, part->step, part->end_x);
				paint_gpu_premultiply_row(&out[column], &row_pixels[source_column], 1U);
			}
		}
	}

	/* Records the place: over the last frame's, or a new one. */
	if (known != NULL) {
		*known = place;
	} else {
		error = wb_vector_push(&gpu->images, &place);
		if (error != 0)
			return 0;
	}

	/* Succeeded: the part is in the atlas. */
	*x = place.x;
	*y = place.y;
	return 1;
}

/*
 * Finds an image's place in the atlas, copying its pixels there the first
 * time; 0 when it does not fit (the atlas then starts over before the next
 * frame, unless the image is larger than the atlas).  The next frame of a
 * moving picture goes where its last one was (gpu_place_again).
 */
static int
gpu_place_image(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	uint32_t *x,
	uint32_t *y)
{
	struct paint_gpu_image *known;
	struct paint_gpu_image place;
	uint32_t width;
	uint32_t height;
	uint32_t row;
	size_t index;
	int placed;
	int error;

	/* An image placed before is where it was put. */
	for (index = 0; index < gpu->images.count; index++) {
		known = wb_vector_at(&gpu->images, index);
		if (known->serial == image->serial && known->step == 0U) {
			known->used = gpu->frame;
			*x = known->x;
			*y = known->y;
			return 1;
		}
	}

	/* An image larger than the atlas never fits (drawing it is left for later). */
	width = (uint32_t)image->width;
	height = (uint32_t)image->height;
	if (width > gpu->atlas_size || height > gpu->atlas_size)
		return 0;

	/* The place its pixels take (a whole image: step 0), of this frame and of a moving picture's lineage. */
	memset(&place, 0, sizeof(place));
	place.serial = image->serial;
	place.crop_width = width;
	place.crop_height = height;
	if (image->moving != 0)
		place.lineage = image->lineage;
	place.used = gpu->frame;

	/* A moving picture's next frame is written over its last one, or takes room of its own on the shelves. */
	known = gpu_place_again(gpu, image, &place);
	if (known != NULL) {
		place.x = known->x;
		place.y = known->y;
	} else {
		placed = gpu_shelf(gpu, width, height, &place.x, &place.y);
		if (!placed) {
			gpu->image_refused = 1;
			return 0;
		}
	}

	/* Its pixels, 0xAARRGGBB, become the atlas's B8G8R8A8 texels (their colors premultiplied by their alpha) as they lie in a little-endian memory (amd64). */
	wb_stats_add(WB_STAT_GPU_ATLAS_UPLOAD_BYTES, (int64_t)width * (int64_t)height * 4);
	for (row = 0U; row < height; row++)
		paint_gpu_premultiply_row((uint32_t *)(void *)(gpu->atlas_map + (size_t)(place.y + row) * gpu->atlas_pitch + (size_t)place.x * 4U), image->pixels + (size_t)row * width, width);

	/* Records the place: over the last frame's, or a new one. */
	if (known != NULL) {
		*known = place;
	} else {
		error = wb_vector_push(&gpu->images, &place);
		if (error != 0)
			return 0;
	}

	/* Succeeded: the image is in the atlas. */
	*x = place.x;
	*y = place.y;
	return 1;
}

/*
 * Gives the place of an earlier frame of a moving picture that the next
 * frame may be written over: one of the same lineage and the same texels of
 * the image as place, that the frame being staged does not draw from.  NULL
 * when there is none, or the picture does not move.
 */
static struct paint_gpu_image *
gpu_place_again(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const struct paint_gpu_image *place)
{
	struct paint_gpu_image *known;
	size_t index;

	/* Only a moving picture's frames take one another's room. */
	if (image->moving == 0 || image->lineage == 0U)
		return NULL;

	/* The places of the atlas. */
	for (index = 0; index < gpu->images.count; index++) {
		known = wb_vector_at(&gpu->images, index);

		/* Another picture's place, or one this frame draws from. */
		if (known->lineage != image->lineage || known->used >= gpu->frame)
			continue;

		/* One of other texels, whose room may not fit them. */
		if (known->step != place->step || known->mean != place->mean)
			continue;
		if (known->crop_x != place->crop_x || known->crop_y != place->crop_y)
			continue;
		if (known->crop_width != place->crop_width || known->crop_height != place->crop_height)
			continue;
		if (known->end_x != place->end_x || known->end_y != place->end_y)
			continue;

		/* It may be written over. */
		return known;
	}

	/* None: the frame takes room of its own. */
	return NULL;
}

/*
 * Takes a rectangle of the atlas on its shelves: left to right on the
 * current shelf, or on a new shelf below; 0 when the atlas is full (it
 * starts over before the next frame).
 */
static int
gpu_shelf(
	struct paint_gpu *gpu,
	uint32_t width,
	uint32_t height,
	uint32_t *x,
	uint32_t *y)
{
	/* Nothing larger than the atlas ever fits. */
	if (width > gpu->atlas_size || height > gpu->atlas_size)
		return 0;

	/* A rectangle past the shelf's end starts the next shelf. */
	if (gpu->shelf_x + width > gpu->atlas_size) {
		gpu->shelf_y += gpu->shelf_height;
		gpu->shelf_x = 0U;
		gpu->shelf_height = 0U;
	}

	/* A rectangle below the last shelf does not fit until the atlas starts over. */
	if (gpu->shelf_y + height > gpu->atlas_size) {
		gpu->full = 1;
		gpu->dropped++;
		return 0;
	}

	/* The place, and the shelf moves along it. */
	*x = gpu->shelf_x;
	*y = gpu->shelf_y;
	gpu->shelf_x += width;
	if (height > gpu->shelf_height)
		gpu->shelf_height = height;

	/* Succeeded: the rectangle is taken. */
	return 1;
}

/* Finds the table's slot of a bitmap: the one holding it, or the empty one where it goes. */
static struct paint_gpu_slot *
gpu_slot(
	struct paint_gpu *gpu,
	const uint8_t *bitmap)
{
	uintptr_t key;
	size_t slot;

	/* Probes linearly from the pointer's hash. */
	key = (uintptr_t)bitmap;
	slot = (size_t)(((uint64_t)key * 0x9e3779b97f4a7c15ULL) >> 20) & (gpu->slot_capacity - 1U);
	while (gpu->slots[slot].bitmap != NULL) {
		/* The bitmap's own slot. */
		if (gpu->slots[slot].bitmap == bitmap)
			return &gpu->slots[slot];

		/* The next slot of the probe. */
		slot = (slot + 1U) & (gpu->slot_capacity - 1U);
	}

	/* The empty slot where the bitmap goes. */
	return &gpu->slots[slot];
}

/* Doubles the table of placed glyphs and moves every entry. */
static int
gpu_slots_grow(
	struct paint_gpu *gpu)
{
	struct paint_gpu_slot *old;
	struct paint_gpu_slot *slot;
	size_t old_capacity;
	size_t index;

	/* Takes the larger, empty table. */
	old = gpu->slots;
	old_capacity = gpu->slot_capacity;
	gpu->slot_capacity = old_capacity * 2U;
	if (gpu->slot_capacity < GPU_SLOTS_MIN)
		gpu->slot_capacity = GPU_SLOTS_MIN;
	gpu->slots = calloc(gpu->slot_capacity, sizeof(*gpu->slots));
	if (gpu->slots == NULL) {
		gpu->slots = old;
		gpu->slot_capacity = old_capacity;
		return ENOMEM;
	}

	/* Moves the entries. */
	for (index = 0; index < old_capacity; index++) {
		if (old[index].bitmap == NULL)
			continue;

		/* Into the slot its bitmap probes to. */
		slot = gpu_slot(gpu, old[index].bitmap);
		*slot = old[index];
	}

	/* The old table is no longer needed. */
	free(old);

	/* Succeeded: the table has room. */
	return 0;
}

/* Starts the atlas over: no glyph is placed and the shelves are empty. */
static void
gpu_atlas_reset(
	struct paint_gpu *gpu)
{
	/* Forgets every place (the texels are written again as glyphs and images come back). */
	if (gpu->slots != NULL)
		memset(gpu->slots, 0, gpu->slot_capacity * sizeof(*gpu->slots));
	gpu->slot_count = 0;
	wb_vector_clear(&gpu->images);
	gpu->shelf_x = 0U;
	gpu->shelf_y = 0U;
	gpu->shelf_height = 0U;
	gpu->full = 0;
	gpu->image_refused = 0;
	gpu->atlas_generation++;
	wb_stats_add(WB_STAT_GPU_ATLAS_RESETS_COUNT, 1);
}

/* Tells whether the atlas holds nothing: no glyph or image is placed. */
static int
gpu_atlas_empty(
	const struct paint_gpu *gpu)
{
	return gpu->slot_count == 0 && gpu->images.count == 0 && gpu->shelf_x == 0U && gpu->shelf_y == 0U;
}

/*
 * Gives an instance the one rounded box the fragment shader cuts it by, made
 * of the corners of the clips around it that cut its pixels: each corner of
 * the box is that of the clip that cuts deepest there, so that clips one
 * inside another cut together.  Two neighbouring corners share an edge of the
 * box, so a corner of a clip that has that edge elsewhere is not taken, and
 * where two clips cut the same corner the deeper alone does.  An edge no
 * corner needs is the instance's own, outward to whole pixels.  Returns 1
 * when a corner cuts the instance, 0 (the box and the radii all 0) when none
 * does.
 */
static int
gpu_round(
	struct gpu_instance *instance,
	const struct paint_clip *clip)
{
	float depth[PAINT_CLIP_ROUNDS][4];
	float seen[4];
	int given[4];
	int index;
	int corner;
	int taken;
	int cut;

	/* None by default. */
	memset(instance->clip, 0, sizeof(instance->clip));
	memset(instance->radius_x, 0, sizeof(instance->radius_x));
	memset(instance->radius_y, 0, sizeof(instance->radius_y));
	if (clip->round_count == 0)
		return 0;

	/* The part of the instance inside the clips' rectangle: a corner cuts nothing that shows outside it. */
	seen[0] = fmaxf(instance->rect[0], clip->left);
	seen[1] = fmaxf(instance->rect[1], clip->top);
	seen[2] = fminf(instance->rect[2], clip->right);
	seen[3] = fminf(instance->rect[3], clip->bottom);
	if (seen[0] >= seen[2] || seen[1] >= seen[3])
		return 0;

	/* How deep each corner of each clip cuts that part. */
	for (index = 0; index < clip->round_count; index++) {
		for (corner = 0; corner < 4; corner++)
			depth[index][corner] = gpu_round_depth(seen, &clip->round[index], corner);
	}

	/* The box starts as the part's own whole pixels; each corner taken brings its two edges. */
	gpu_box(instance->clip, floorf(seen[0]), floorf(seen[1]), ceilf(seen[2]), ceilf(seen[3]));
	memset(given, 0, sizeof(given));

	/* Takes corners, the deepest first, until the box can have no other (at most four). */
	cut = 0;
	for (;;) {
		taken = gpu_round_take(instance, clip, depth, given);
		if (!taken)
			break;
		cut = 1;
	}

	/* No corner cuts it: no box. */
	if (!cut) {
		memset(instance->clip, 0, sizeof(instance->clip));
		return 0;
	}

	/* Succeeded: a corner cuts it. */
	return 1;
}

/*
 * Puts into an instance's rounded box the clips' corner that cuts deepest of
 * those it can still have: one at a corner the box has not taken, whose two
 * edges are the box's where another corner gave them (given, by edge); of
 * equals the innermost clip's.  Returns 0 when there is none.
 */
static int
gpu_round_take(
	struct gpu_instance *instance,
	const struct paint_clip *clip,
	float depth[PAINT_CLIP_ROUNDS][4],
	int *given)
{
	const struct paint_clip_round *round;
	float edges[4];
	float deepest;
	int across;
	int down;
	int best;
	int best_corner;
	int index;
	int corner;

	/* The deepest corner that fits the box, the innermost clip's first. */
	best = -1;
	best_corner = 0;
	deepest = 0.0f;
	for (index = clip->round_count - 1; index >= 0; index--) {
		round = &clip->round[index];
		gpu_box(edges, round->left, round->top, round->right, round->bottom);
		for (corner = 0; corner < 4; corner++) {
			/* One whose corner of the box is taken, or that cuts no deeper. */
			if (instance->radius_x[corner] > 0.0f || depth[index][corner] <= deepest)
				continue;

			/* Its two edges must be the ones other corners gave the box. */
			gpu_round_sides(corner, &across, &down);
			if (given[across] && instance->clip[across] != edges[across])
				continue;
			if (given[down] && instance->clip[down] != edges[down])
				continue;

			/* The best so far. */
			best = index;
			best_corner = corner;
			deepest = depth[index][corner];
		}
	}
	if (best < 0)
		return 0;

	/* Its two edges are the box's. */
	round = &clip->round[best];
	gpu_box(edges, round->left, round->top, round->right, round->bottom);
	gpu_round_sides(best_corner, &across, &down);
	instance->clip[across] = edges[across];
	instance->clip[down] = edges[down];
	given[across] = 1;
	given[down] = 1;

	/* And its radii that corner's. */
	instance->radius_x[best_corner] = round->radius[best_corner][0];
	instance->radius_y[best_corner] = round->radius[best_corner][1];

	/* Succeeded: a corner is taken. */
	return 1;
}

/*
 * Tells how deep a corner of a rounded clip cuts a rectangle (left, top,
 * right, bottom), in pixels: how far past the start of the shader's ramp
 * (half a pixel inside the curve) the centre of the rectangle's pixel nearest
 * that corner lies, by the distance the fragment shader computes.  0 when the
 * corner leaves that pixel, and so every pixel of the rectangle, whole.
 */
static float
gpu_round_depth(
	const float *rect,
	const struct paint_clip_round *round,
	int corner)
{
	float radius_x;
	float radius_y;
	float out_x;
	float out_y;
	float u;
	float v;
	float length;
	float depth;
	int across;
	int down;

	/* A square corner cuts nothing. */
	radius_x = round->radius[corner][0];
	radius_y = round->radius[corner][1];
	if (!(radius_x > 0.0f) || !(radius_y > 0.0f))
		return 0.0f;
	gpu_round_sides(corner, &across, &down);

	/* How far the pixel's centre is outwards of the ellipse's centre; a corner's box is only on that side. */
	if (across == 0) {
		out_x = round->left + radius_x - (floorf(rect[0]) + 0.5f);
		if (out_x <= 0.0f)
			return 0.0f;
	} else {
		out_x = ceilf(rect[2]) - 0.5f - (round->right - radius_x);
		if (out_x < 0.0f)
			return 0.0f;
	}

	/* The same downwards or upwards. */
	if (down == 1) {
		out_y = round->top + radius_y - (floorf(rect[1]) + 0.5f);
		if (out_y <= 0.0f)
			return 0.0f;
	} else {
		out_y = ceilf(rect[3]) - 0.5f - (round->bottom - radius_y);
		if (out_y < 0.0f)
			return 0.0f;
	}

	/* The gradient's length there; at the ellipse's very centre nothing is cut. */
	u = out_x / radius_x;
	v = out_y / radius_y;
	length = sqrtf(u * u / (radius_x * radius_x) + v * v / (radius_y * radius_y));
	if (!(length > 0.0f))
		return 0.0f;

	/* The distance past the curve, counted from where the ramp starts. */
	depth = (u * u + v * v - 1.0f) / (2.0f * length) + 0.5f;
	if (depth <= 0.0f)
		return 0.0f;

	/* Succeeded: how deep the corner cuts. */
	return depth;
}

/* Tells which edges of a box (left 0, top 1, right 2, bottom 3) one of its corners lies on. */
static void
gpu_round_sides(
	int corner,
	int *across,
	int *down)
{
	/* The left corners are on the left edge, the others on the right. */
	*across = 2;
	if (corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT)
		*across = 0;

	/* The top corners are on the top edge, the others on the bottom. */
	*down = 3;
	if (corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT)
		*down = 1;
}

/*
 * Reports the sum of the areas of a rounded clip's corner squares that a
 * rectangle (left, top, right, bottom) reaches: 0 when the clip's corners do
 * not cut it.
 */
static float
gpu_round_reach(
	const float *rect,
	const struct paint_clip_round *round)
{
	float corner_left;
	float corner_top;
	float area;
	int corner;

	/* Each rounded corner whose square the rectangle overlaps. */
	area = 0.0f;
	for (corner = 0; corner < 4; corner++) {
		if (round->radius[corner][0] <= 0.0f || round->radius[corner][1] <= 0.0f)
			continue;
		corner_left = corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? round->left : round->right - round->radius[corner][0];
		corner_top = corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? round->top : round->bottom - round->radius[corner][1];
		if (rect[0] < corner_left + round->radius[corner][0] && rect[2] > corner_left &&
		    rect[1] < corner_top + round->radius[corner][1] && rect[3] > corner_top)
			area += round->radius[corner][0] * round->radius[corner][1];
	}

	/* Succeeded: the area reached. */
	return area;
}

/* Converts a 0xAARRGGBB color to red, green, blue and alpha from 0 to 1. */
static void
gpu_color(
	uint32_t color,
	float *out)
{
	/* Each channel over 255. */
	out[0] = (float)((color >> 16) & 0xffU) / 255.0f;
	out[1] = (float)((color >> 8) & 0xffU) / 255.0f;
	out[2] = (float)(color & 0xffU) / 255.0f;
	out[3] = (float)(color >> 24) / 255.0f;
}

/* Binds what the instances are drawn with: the pipeline, the atlas, the buffer and the target's size. */
static void
gpu_bind(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkExtent2D extent)
{
	VkBuffer buffers[2];
	VkDeviceSize offsets[2];
	float size[4];

	/* The target's size is what the vertex shader divides by; the atlas's side is what the fragment shader does. */
	size[0] = (float)extent.width;
	size[1] = (float)extent.height;
	size[2] = (float)gpu->atlas_size;
	size[3] = 0.0f;
	buffers[0] = gpu->instances;
	buffers[1] = gpu->instances;
	offsets[0] = 0U;
	offsets[1] = (VkDeviceSize)GPU_CORNER_BYTES;
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->pipeline);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->layout, 0U, 1U, &gpu->set, 0U, NULL);
	vkCmdBindVertexBuffers(commands, 0U, 2U, buffers, offsets);
	vkCmdPushConstants(commands, gpu->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, sizeof(size), size);
}

/*
 * Records the commands of a drawing of an extent into a render pass that is begun, in order: the instances between
 * the holes are blended, each hole is written as it is, a video is drawn from its planes, and a picture is composed (which leaves the renderer's
 * pipeline unbound, so it is bound again after), from the command at first up to the next backdrop filter or group
 * that blends with the drawing so far, which the caller draws (a backdrop divides the page's frame; the pictures' own
 * drawings hold none).  Returns the index of that command, or the number of commands when it ran to the end.
 */
size_t
paint_gpu_commands_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct wb_vector *list,
	size_t first,
	VkExtent2D extent)
{
	return gpu_commands_run(gpu, commands, list, first, extent);
}

/*
 * Records the commands of a list from the one at first up to the next backdrop filter (a command that divides the
 * frame) or the end, into a render pass that is begun.  Returns the index of the backdrop's command, or the number of
 * commands when it ran to the end.
 */
static size_t
gpu_commands_run(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct wb_vector *list,
	size_t first,
	VkExtent2D extent)
{
	const struct paint_gpu_command *command;
	VkDescriptorSet set;
	VkPipeline pipeline;
	struct gpu_image_pieces pieces;
	unsigned switches;
	size_t index;
	int switched;
	int split;
	int way;

	/* Nothing to draw. */
	if (first >= list->count)
		return list->count;

	/* Each command in the order the walk over the items made them, counting the changes of pipeline they make. */
	switches = 0U;
	gpu_bind(gpu, commands, extent);
	for (index = first; index < list->count; index++) {
		command = wb_vector_at(list, index);

		/* The measuring modes that draw nothing, or only the rectangles of the ranges, leave the other commands out. */
		if (gpu->draw_mode == PAINT_DRAW_NONE)
			continue;
		if (gpu->draw_mode == PAINT_DRAW_RECTS && command->kind != GPU_COMMAND_RANGE)
			continue;

		if (command->kind == GPU_COMMAND_BACKDROP || command->kind == GPU_COMMAND_BLEND)
			return index;
		if (command->kind == GPU_COMMAND_RANGE) {
			gpu_range_draw(gpu, commands, command, &switches);
		} else if (command->kind == GPU_COMMAND_HOLE) {
			vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->hole_pipeline);
			vkCmdDraw(commands, GPU_CORNERS, 1U, 0U, (uint32_t)command->first);
			vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->pipeline);
			paint_diagnose_draw(gpu, 1);
		} else if (command->kind == GPU_COMMAND_IMAGE) {
			set = texture_set(gpu, command->texture);
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->layout, 0U, 1U, &set, 0U, NULL);

			/* The image (always one item) is split when it is a large one a rounded clip or an edge between pixels keeps from the short way, else takes it when it can. */
			split = gpu_image_splits(gpu, command->first, extent, switches, &pieces);
			if (split) {
				gpu_split_draw(gpu, commands, command->first, &pieces, extent);
				switches += 2U;
			} else {
				switched = 0;
				way = gpu_range_way(gpu, command->first, command->first + command->count, GPU_WAY_LONG, switches);
				if (way == GPU_WAY_IMAGE || way == GPU_WAY_GRADIENT) {
					pipeline = gpu_way_pipeline(gpu, way);
					vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
					switches++;
					switched = 1;
				}
				vkCmdDraw(commands, GPU_CORNERS, (uint32_t)command->count, 0U, (uint32_t)command->first);
				if (switched)
					vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->pipeline);
				paint_diagnose_draw(gpu, switched);
			}
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->layout, 0U, 1U, &gpu->set, 0U, NULL);
		} else if (command->kind == GPU_COMMAND_VIDEO) {
			/* The video's pipeline has a layout of its own, so everything is bound again after. */
			video_gpu_draw(gpu, commands, command->texture, extent);
			gpu_bind(gpu, commands, extent);
		} else {
			layer_record_composite(gpu, commands, command->first, extent);
			gpu_bind(gpu, commands, extent);
		}
	}
	return list->count;
}

/*
 * Tells whether an image's item, which only its rounded clip or an edge
 * between two pixels keeps from the short way, is drawn in pieces, and gives
 * them.  A large one is, when the pipelines may be changed and the target's
 * pixels are the item's (a picture drawn shrunk has others, which the scissor
 * is in); past GPU_SWITCHES_MAX changes (switches made so far) only a very
 * large one is.
 */
static int
gpu_image_splits(
	const struct paint_gpu *gpu,
	size_t index,
	VkExtent2D extent,
	unsigned switches,
	struct gpu_image_pieces *pieces)
{
	const struct gpu_instance *instance;
	float area;
	int image;
	int whole;
	int cut;

	/* An image the short way draws, though not as it is. */
	instance = wb_vector_at(&gpu->staged, index);
	image = gpu_instance_image_plain(instance);
	if (!image)
		return 0;
	whole = gpu_rect_whole(instance->rect);
	if (whole && instance->clip[2] <= instance->clip[0])
		return 0;

	/* The short way may be taken now. */
	if (gpu->image_pipeline == VK_NULL_HANDLE || gpu->draw_mode == PAINT_DRAW_LONG || gpu->long_only)
		return 0;
	if (gpu->layers != NULL && gpu->layers->target_scale != 1U)
		return 0;

	/* A large one, and after too many changes a very large one. */
	area = (instance->rect[2] - instance->rect[0]) * (instance->rect[3] - instance->rect[1]);
	if (area < GPU_SPLIT_AREA_MIN)
		return 0;
	if (area < GPU_IMAGE_UNCAPPED_AREA_MIN && switches >= GPU_SWITCHES_MAX)
		return 0;

	/* Its pieces, when the short way has any. */
	cut = gpu_image_cut(instance, extent.width, extent.height, pieces);
	return cut;
}

/*
 * Sets the scissor of the pass being recorded to a rectangle counted from its drawing's top, below the rows above it
 * (the page's passes have them, a picture's own do not).
 */
void
paint_gpu_scissor(
	const struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const VkRect2D *scissor)
{
	VkRect2D placed;

	placed = *scissor;
	placed.offset.y += (int32_t)gpu->pass_origin_y;
	vkCmdSetScissor(commands, 0U, 1U, &placed);
}

/*
 * Draws an image's item piece by piece (gpu_image_cut), the scissor set to
 * each: the whole pixels clear of the clip's corners by the short way, then
 * the rest by the long shader, which stays bound.  The item's texture's set is
 * bound already; the scissor is the whole target again at the end.
 */
static void
gpu_split_draw(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t index,
	const struct gpu_image_pieces *pieces,
	VkExtent2D extent)
{
	VkRect2D scissor;
	int piece;
	int switched;

	/* The pieces of the short way first. */
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->image_pipeline);
	switched = 1;
	for (piece = 0; piece < pieces->brief; piece++) {
		gpu_box_draw(gpu, commands, index, pieces->boxes[piece], switched);
		switched = 0;
	}

	/* Then the rest, by the long shader. */
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->pipeline);
	switched = 1;
	for (piece = pieces->brief; piece < pieces->count; piece++) {
		gpu_box_draw(gpu, commands, index, pieces->boxes[piece], switched);
		switched = 0;
	}

	/* What follows draws the whole target again. */
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent = extent;
	paint_gpu_scissor(gpu, commands, &scissor);
}

/* Draws an item within a box of whole pixels (left, top, right, bottom) of the target, with the pipeline bound. */
static void
gpu_box_draw(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t index,
	const int32_t *box,
	int switched)
{
	VkRect2D scissor;

	scissor.offset.x = box[0];
	scissor.offset.y = box[1];
	scissor.extent.width = (uint32_t)(box[2] - box[0]);
	scissor.extent.height = (uint32_t)(box[3] - box[1]);
	paint_gpu_scissor(gpu, commands, &scissor);
	vkCmdDraw(commands, GPU_CORNERS, 1U, 0U, (uint32_t)index);
	paint_diagnose_draw(gpu, switched);
}

/*
 * Draws a range's instances, run by run of the instances drawn the same way, in their order (the order of painting
 * is kept): the short way takes its pipeline, and the long one is bound again after the range.
 */
static void
gpu_range_draw(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct paint_gpu_command *command,
	unsigned *switches)
{
	size_t first;
	size_t next;
	size_t end;
	VkPipeline pipeline;
	int bound;
	int switched;
	int way;
	int other;

	/* Each run, from the long shader, which is bound when a range starts. */
	bound = GPU_WAY_LONG;
	end = command->first + command->count;
	for (first = command->first; first < end; first = next) {
		way = gpu_range_way(gpu, first, end, bound, *switches);
		for (next = first + 1U; next < end; next++) {
			other = gpu_range_way(gpu, next, end, way, *switches);
			if (other != way)
				break;
		}

		/* A run left out draws nothing. */
		if (way == GPU_WAY_SKIP)
			continue;

		/* The run's pipeline, when the one bound is another. */
		switched = 0;
		if (way != bound) {
			pipeline = gpu_way_pipeline(gpu, way);
			vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			bound = way;
			switched = 1;
			(*switches)++;
		}
		vkCmdDraw(commands, GPU_CORNERS, (uint32_t)(next - first), 0U, (uint32_t)first);
		paint_diagnose_draw(gpu, switched);
	}

	/* What follows the range draws with the long shader. */
	if (bound != GPU_WAY_LONG)
		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu->pipeline);
}

/* Tells the pipeline a way of drawing an instance binds. */
static VkPipeline
gpu_way_pipeline(
	const struct paint_gpu *gpu,
	int way)
{
	/* The short way's pipelines and the shaders of their own; the long one for the rest. */
	switch (way) {
	case GPU_WAY_FLAT:
		return gpu->flat_pipeline;
	case GPU_WAY_TINT:
		return gpu->tint_pipeline;
	case GPU_WAY_SHADOW:
		return gpu->shadow_pipeline;
	case GPU_WAY_TILE:
		return gpu->tile_pipeline;
	case GPU_WAY_GRADIENT:
		return gpu->gradient_pipeline;
	case GPU_WAY_GLYPH:
		return gpu->glyph_pipeline;
	case GPU_WAY_IMAGE:
		return gpu->image_pipeline;
	default:
		break;
	}

	/* The long shader's. */
	return gpu->pipeline;
}

/*
 * Tells how the instance at an index of the staged ones, before end of its command, is drawn after a run drawn the
 * previous way, the run of commands having changed pipeline switches times.
 */
static int
gpu_range_way(
	const struct paint_gpu *gpu,
	size_t index,
	size_t end,
	int previous,
	unsigned switches)
{
	const struct gpu_instance *instance;
	VkPipeline pipeline;
	float area;
	int skipped;
	int blurred;
	int tiled;
	int ramped;
	int plain;
	int glyph;
	int image;
	int whole;
	int run;
	int way;

	/* The rectangles mode leaves every other instance out. */
	instance = wb_vector_at(&gpu->staged, index);
	if (gpu->draw_mode == PAINT_DRAW_RECTS) {
		skipped = paint_diagnose_skips(instance);
		if (skipped)
			return GPU_WAY_SKIP;
	}

	/*
	 * A blurred shadow, a glyph that shows an image and a gradient's ramp have shaders of their own, which the long one
	 * does not stand in for, whatever the mode or the count of changes.
	 */
	blurred = gpu_instance_blurred(instance);
	if (blurred)
		return GPU_WAY_SHADOW;
	tiled = gpu_instance_tiled(instance);
	if (tiled)
		return GPU_WAY_TILE;
	ramped = gpu_instance_ramp(instance);
	if (ramped)
		return GPU_WAY_GRADIENT;

	/* Everything else takes the long shader in the measuring mode and the check's second drawing. */
	if (gpu->draw_mode == PAINT_DRAW_LONG || gpu->long_only)
		return GPU_WAY_LONG;

	/*
	 * An image with no rounded clip on whole pixels takes its short way as a rectangle does, by its size, and a
	 * very large one however many changes of pipeline were made.
	 */
	image = gpu_instance_image_plain(instance);
	if (image) {
		whole = gpu_rect_whole(instance->rect);
		if (!whole || instance->clip[2] > instance->clip[0] || gpu->image_pipeline == VK_NULL_HANDLE)
			return GPU_WAY_LONG;
		area = (instance->rect[2] - instance->rect[0]) * (instance->rect[3] - instance->rect[1]);
		if (area >= GPU_IMAGE_UNCAPPED_AREA_MIN)
			return GPU_WAY_IMAGE;
		if (switches < GPU_SWITCHES_MAX && (area >= GPU_FLAT_AREA_MIN || previous == GPU_WAY_IMAGE))
			return GPU_WAY_IMAGE;

		/* Succeeded: it stays with the long shader. */
		return GPU_WAY_LONG;
	}

	/* The rest takes the long shader after too many changes. */
	if (switches >= GPU_SWITCHES_MAX)
		return GPU_WAY_LONG;

	/* A plain rectangle's short way is chosen by its color. */
	plain = gpu_instance_plain(instance);
	if (plain) {
		way = GPU_WAY_FLAT;
		pipeline = gpu->flat_pipeline;
		if (instance->color[3] < 1.0f) {
			way = GPU_WAY_TINT;
			pipeline = gpu->tint_pipeline;
		}

		/* A way whose pipeline could not be made is not taken. */
		if (pipeline == VK_NULL_HANDLE)
			return GPU_WAY_LONG;

		/* A large one starts a run of the short way; a small one joins one, and otherwise stays with the long shader. */
		area = (instance->rect[2] - instance->rect[0]) * (instance->rect[3] - instance->rect[1]);
		if (area >= GPU_FLAT_AREA_MIN || previous == way)
			return way;

		/* Succeeded: it stays with the long shader. */
		return GPU_WAY_LONG;
	}

	/* A glyph joins a run of the short way, or starts one when enough of them follow. */
	glyph = gpu_instance_glyph_plain(instance);
	if (glyph && gpu->glyph_pipeline != VK_NULL_HANDLE) {
		if (previous == GPU_WAY_GLYPH)
			return GPU_WAY_GLYPH;
		run = gpu_glyph_run(gpu, index, end);
		if (run)
			return GPU_WAY_GLYPH;

		/* Succeeded: too few to leave the long shader for. */
		return GPU_WAY_LONG;
	}

	/* Succeeded: the long shader draws the rest. */
	return GPU_WAY_LONG;
}

/* Tells whether the instances from an index, before end, start a run of at least GPU_GLYPH_RUN_MIN glyphs of the short way. */
static int
gpu_glyph_run(
	const struct paint_gpu *gpu,
	size_t index,
	size_t end)
{
	const struct gpu_instance *instance;
	size_t next;
	int glyph;

	/* Too few instances are left for one. */
	if (end - index < GPU_GLYPH_RUN_MIN)
		return 0;

	/* Each of the first few must be such a glyph. */
	for (next = index; next < index + GPU_GLYPH_RUN_MIN; next++) {
		instance = wb_vector_at(&gpu->staged, next);
		glyph = gpu_instance_glyph_plain(instance);
		if (!glyph)
			return 0;
	}

	/* Succeeded: a run of glyphs long enough. */
	return 1;
}

/*
 * Tells whether an instance is a plain rectangle: not rounded, not a shadow, with no rounded clip, on whole pixels
 * (so that its color fills every pixel its quad touches, whole).
 */
static int
gpu_instance_plain(
	const struct gpu_instance *instance)
{
	int edge;

	/* A plain rectangle. */
	if (instance->atlas[2] != GPU_KIND_RECT)
		return 0;

	/* Without a rounded clip. */
	if (instance->clip[2] > instance->clip[0])
		return 0;

	/* On whole pixels (the clip's straight edges may cut it between two). */
	for (edge = 0; edge < 4; edge++) {
		if (instance->rect[edge] != floorf(instance->rect[edge]))
			return 0;
	}

	/* Succeeded: a plain rectangle. */
	return 1;
}

/* Records a frame into a command buffer the caller began: the atlas made visible to the shader, the pictures of groups drawn, then the pass with every instance. */
static void
gpu_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkFramebuffer framebuffer,
	VkExtent2D extent,
	uint32_t canvas)
{
	VkImageMemoryBarrier barrier;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	size_t backdrops;
	size_t segment;
	size_t index;
	size_t job;

	/* The host's writes to the atlas before the shader reads it. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = gpu->atlas;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The pictures made before the page are drawn from their own top. */
	gpu->pass_origin_y = 0U;

	/* The same for the textures of large images, which the pictures of groups read too. */
	texture_record(gpu, commands);

	/* The videos' new planes, before any pass samples them. */
	video_gpu_record(gpu, commands);

	/* The canvases' pictures, drawn before the passes that sample them (in every way of drawing: a picture is kept for the frames that follow). */
	canvas_targets_record(gpu, commands);

	/* The pictures of the groups that are drawn again, each in a pass of its own, before the page reads them (none in the measuring modes that draw no picture). */
	if (gpu->draw_mode != PAINT_DRAW_NONE && gpu->draw_mode != PAINT_DRAW_RECTS)
		layer_record(gpu, commands);

	/* The pass, cleared to the canvas pixel (exact in an 8-bit target). */
	memset(&clear, 0, sizeof(clear));
	clear.color.float32[0] = (float)((canvas >> 16) & 0xffU) / 255.0f;
	clear.color.float32[1] = (float)((canvas >> 8) & 0xffU) / 255.0f;
	clear.color.float32[2] = (float)(canvas & 0xffU) / 255.0f;
	clear.color.float32[3] = 1.0f;

	/* The page's rows of the target are the viewport (all of them but those above the page). */
	gpu->pass_origin_y = gpu->origin_y;
	memset(&viewport, 0, sizeof(viewport));
	viewport.y = (float)gpu->origin_y;
	viewport.width = (float)extent.width;
	viewport.height = (float)extent.height;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent = extent;

	/* A backdrop filter divides the frame: one pass up to it, and another from it (after its pixels are copied out and filtered). */
	backdrops = 0;
	for (index = 0; index < gpu->commands.count; index++) {
		if (((const struct paint_gpu_command *)wb_vector_at(&gpu->commands, index))->kind == GPU_COMMAND_BACKDROP ||
		    ((const struct paint_gpu_command *)wb_vector_at(&gpu->commands, index))->kind == GPU_COMMAND_BLEND)
			backdrops++;
	}

	/* The measuring modes that draw no picture leave the frame whole. */
	if (gpu->draw_mode == PAINT_DRAW_NONE || gpu->draw_mode == PAINT_DRAW_RECTS)
		backdrops = 0;
	index = 0;
	segment = 0;
	job = 0;
	for (;;) {
		memset(&pass, 0, sizeof(pass));
		pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		pass.renderPass = gpu->pass;
		if (backdrops > 0 && segment == 0)
			pass.renderPass = gpu->split_first;
		else if (segment > 0)
			pass.renderPass = segment == backdrops ? gpu->split_last : gpu->split_middle;
		pass.framebuffer = framebuffer;

		/* The whole target, so that the rows above the page are cleared with the page's background too. */
		pass.renderArea.extent.width = extent.width;
		pass.renderArea.extent.height = extent.height + gpu->origin_y;
		pass.clearValueCount = 1U;
		pass.pClearValues = &clear;
		vkCmdBeginRenderPass(commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdSetViewport(commands, 0U, 1U, &viewport);
		paint_gpu_scissor(gpu, commands, &scissor);

		/* The filtered pixels are drawn over the page first, then the commands up to the next backdrop. */
		if (segment > 0)
			layer_record_composite(gpu, commands, job, extent);
		index = gpu_commands_run(gpu, commands, &gpu->commands, index, extent);

		/* The pass ends with the image in the layout the next one starts in (the final layout after the last). */
		vkCmdEndRenderPass(commands);
		if (index >= gpu->commands.count)
			break;

		/* The pixels drawn so far are copied out and filtered. */
		job = ((const struct paint_gpu_command *)wb_vector_at(&gpu->commands, index))->first;
		layer_record_backdrop(gpu, commands, job);
		index++;
		segment++;
	}
}

/* Submits a command buffer after wait, signalling signal, and waits for its fence; *submitted (unless NULL) says the submission was made, whatever the wait gave. */
static VkResult
gpu_submit_commands(
	VkDevice device,
	VkQueue queue,
	VkCommandBuffer command,
	VkFence fence,
	VkSemaphore wait,
	VkSemaphore signal,
	int *submitted,
	const char **operation)
{
	VkSubmitInfo submit;
	VkPipelineStageFlags stage;
	VkResult error;

	/* Nothing is submitted yet. */
	if (submitted != NULL)
		*submitted = 0;

	/* The fence starts unsignalled. */
	*operation = "vkResetFences";
	error = vkResetFences(device, 1U, &fence);
	if (error != VK_SUCCESS)
		return error;

	/* The submission, with the semaphores that were given. */
	stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	if (wait != VK_NULL_HANDLE) {
		submit.waitSemaphoreCount = 1U;
		submit.pWaitSemaphores = &wait;
		submit.pWaitDstStageMask = &stage;
	}

	/* The one command buffer. */
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;

	/* The semaphore the end signals, when one was given. */
	if (signal != VK_NULL_HANDLE) {
		submit.signalSemaphoreCount = 1U;
		submit.pSignalSemaphores = &signal;
	}

	/* Submits it. */
	*operation = "vkQueueSubmit";
	error = vkQueueSubmit(queue, 1U, &submit, fence);
	if (error != VK_SUCCESS)
		return error;
	if (submitted != NULL)
		*submitted = 1;

	/* Waits for it, so the host may write again. */
	*operation = "vkWaitForFences";
	error = vkWaitForFences(device, 1U, &fence, VK_TRUE, GPU_TIMEOUT);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the commands ran. */
	return VK_SUCCESS;
}

#ifdef _WIN32

/* The system's Vulkan loader, which a program imports late: the first Vulkan call ends the process when it is missing. */
static const char *const offscreen_loader_names[] = { "vulkan-1.dll", NULL };

#endif

/* Makes an instance without surfaces, and a device with one queue of the first family of any device that draws. */
static VkResult
offscreen_device(
	struct paint_offscreen *offscreen)
{
#ifdef _WIN32
	struct wb_os_library *loader;
#endif
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_info;
	VkPhysicalDevice devices[8];
	VkQueueFamilyProperties families[16];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	uint32_t count;
	uint32_t family_count;
	uint32_t index;
	uint32_t family;
	float priority;
	int shares;
	VkResult error;

#ifdef _WIN32
	/* A system without the loader has no Vulkan: it fails here, before the first Vulkan call. */
	offscreen->operation = "loading vulkan-1.dll";
	if (wb_os_library_open(offscreen_loader_names, &loader) != 0)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Only the check: the late import loads the loader again. */
	wb_os_library_close(loader);
#endif

	/* The instance, without any surface extension, and with those of shared images where the system has them. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "browser";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance_info, 0, sizeof(instance_info));
	instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_info.pApplicationInfo = &application;
	shares = gpu_share_instance_offered();
	if (shares) {
		instance_info.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
		instance_info.ppEnabledExtensionNames = gpu_share_instance_extensions;
	}
	offscreen->operation = "vkCreateInstance";
	error = vkCreateInstance(&instance_info, NULL, &offscreen->instance);
	if (error != VK_SUCCESS)
		return error;

	/* The physical devices (the first eight are enough). */
	count = 8U;
	offscreen->operation = "vkEnumeratePhysicalDevices";
	error = vkEnumeratePhysicalDevices(offscreen->instance, &count, devices);
	if (error != VK_SUCCESS && error != VK_INCOMPLETE)
		return error;

	/* The first family of any device that draws. */
	for (index = 0U; index < count && offscreen->physical == VK_NULL_HANDLE; index++) {
		family_count = 16U;
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, families);
		for (family = 0U; family < family_count; family++) {
			/* A family that draws and has a queue. */
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U)
				continue;
			if (families[family].queueCount == 0U)
				continue;

			/* This family of this device draws the page. */
			offscreen->physical = devices[index];
			offscreen->family = family;
			break;
		}
	}

	/* No device can draw. */
	if (offscreen->physical == VK_NULL_HANDLE) {
		offscreen->operation = "finding a device that draws";
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* One queue of that family. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = offscreen->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	if (shares)
		shares = gpu_share_usable(offscreen->instance, offscreen->physical);
	if (shares) {
		create.enabledExtensionCount = GPU_SHARE_EXTENSIONS;
		create.ppEnabledExtensionNames = gpu_share_extensions;
	}
	offscreen->operation = "vkCreateDevice";
	error = vkCreateDevice(offscreen->physical, &create, NULL, &offscreen->device);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the device and its queue. */
	offscreen->shared_images = shares;
	vkGetDeviceQueue(offscreen->device, offscreen->family, 0U, &offscreen->queue);
	return VK_SUCCESS;
}

/* Makes the image drawn into and copied out of, its memory and the view a framebuffer draws through. */
static VkResult
offscreen_image(
	struct paint_offscreen *offscreen)
{
	VkImageCreateInfo image_info;
	VkImageViewCreateInfo view_info;
	VkMemoryRequirements requirements;
	VkResult error;

	/* The image: drawn into, then copied out. */
	memset(&image_info, 0, sizeof(image_info));
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	image_info.format = offscreen->format;
	image_info.extent.width = offscreen->extent.width;
	image_info.extent.height = offscreen->extent.height;
	image_info.extent.depth = 1U;
	image_info.mipLevels = 1U;
	image_info.arrayLayers = 1U;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	offscreen->operation = "vkCreateImage";
	error = vkCreateImage(offscreen->device, &image_info, NULL, &offscreen->image);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory, of any type the image takes. */
	vkGetImageMemoryRequirements(offscreen->device, offscreen->image, &requirements);
	error = paint_gpu_memory(offscreen->physical, offscreen->device, &requirements, 0U, &offscreen->memory, &offscreen->operation);
	if (error != VK_SUCCESS)
		return error;
	offscreen->memory_bytes = (size_t)requirements.size;

	/* Binds the memory to the image. */
	offscreen->operation = "vkBindImageMemory";
	error = vkBindImageMemory(offscreen->device, offscreen->image, offscreen->memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* The view a framebuffer draws through. */
	memset(&view_info, 0, sizeof(view_info));
	view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_info.image = offscreen->image;
	view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_info.format = offscreen->format;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.subresourceRange.levelCount = 1U;
	view_info.subresourceRange.layerCount = 1U;
	offscreen->operation = "vkCreateImageView";
	error = vkCreateImageView(offscreen->device, &view_info, NULL, &offscreen->view);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the image can be drawn into and read back. */
	return VK_SUCCESS;
}

/* Makes the command pool and buffer and the fence the read back uses. */
static VkResult
offscreen_commands(
	struct paint_offscreen *offscreen)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo command;
	VkFenceCreateInfo fence;
	VkResult error;

	/* A pool whose one buffer is reset for each read. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = offscreen->family;
	offscreen->operation = "vkCreateCommandPool";
	error = vkCreateCommandPool(offscreen->device, &pool, NULL, &offscreen->pool);
	if (error != VK_SUCCESS)
		return error;

	/* The buffer. */
	memset(&command, 0, sizeof(command));
	command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	command.commandPool = offscreen->pool;
	command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.commandBufferCount = 1U;
	offscreen->operation = "vkAllocateCommandBuffers";
	error = vkAllocateCommandBuffers(offscreen->device, &command, &offscreen->command);
	if (error != VK_SUCCESS)
		return error;

	/* The fence the copy's end signals. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	offscreen->operation = "vkCreateFence";
	error = vkCreateFence(offscreen->device, &fence, NULL, &offscreen->fence);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the image can be read back. */
	return VK_SUCCESS;
}
