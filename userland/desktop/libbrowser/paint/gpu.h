/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU renderer: a display list drawn with
 * Vulkan, one instanced quad per rectangle or glyph, into a framebuffer of
 * the caller's image (the view's target, <browser/browser.h>).  It either submits
 * the drawing itself and waits for it (paint_gpu_draw), or records it into
 * the caller's command buffer (paint_gpu_prepare, then paint_gpu_record).
 * The offscreen image (paint_offscreen) is a device and an image of the
 * renderer's own that a drawing is read back from (the headless
 * --render-gpu mode and the tests).
 *
 * It follows the CPU reference renderer's coverage rules (paint.h), so the
 * two pictures can be compared pixel by pixel.  Glyph bitmaps are copied
 * into an atlas image the first time they are drawn.
 */

#ifndef KEILAND_BROWSER_PAINT_GPU_H
#define KEILAND_BROWSER_PAINT_GPU_H

#include "paint/paint.h"

#include <vulkan/vulkan.h>

/* The atlas's width and height to begin with, in texels (glyphs and images share it). */
#define PAINT_GPU_ATLAS_SIZE	2048U

/* The largest side the atlas grows to, when a frame alone needs more and the device takes an image of that size. */
#define PAINT_GPU_ATLAS_MAX	4096U

/*
 * The most groups drawn as pictures in one frame, nested or not (more are drawn by the CPU renderer, or flat when they
 * only fade).  The memory of the pictures is bounded by their budget, not by this: an icon's picture takes 16 KB, and a
 * page may turn one in every row.
 */
#define PAINT_GPU_LAYERS_FRAME	128U

/* The most keys of backdrops kept from one frame to the next. */
#define PAINT_GPU_BACKDROP_SEEN	8U

/* The deepest nesting of groups drawn as pictures (deeper ones are drawn as those past PAINT_GPU_LAYERS_FRAME are). */
#define PAINT_GPU_LAYER_DEPTH	8U

/* The largest side of a group's picture in texels (a larger group is cut by its parent's clip). */
#define PAINT_GPU_LAYER_EDGE	4096U

/* The largest side of a picture that holds a whole group, in texels: a larger group's holds only the part that is seen, so that a few long groups do not take the pictures' memory. */
#define PAINT_GPU_LAYER_WHOLE	2048U

/* The most bytes of group pictures kept: for a machine short of memory, and otherwise. */
#define PAINT_GPU_LAYER_BUDGET_SMALL	((size_t)32U * 1024U * 1024U)
#define PAINT_GPU_LAYER_BUDGET_DEFAULT	((size_t)64U * 1024U * 1024U)

/* An image whose texture would hold at least this many texels is drawn from a texture of its own (a smaller one, or a glyph's fill, goes into the atlas). */
#define PAINT_GPU_TEXTURE_TEXELS_MIN	(128U * 128U)

/* The most textures of images kept at once (and so the most descriptor sets their pool makes). */
#define PAINT_GPU_TEXTURES_MAX		128U

/* The most shared images the renderer keeps imported (shared-image.h), beside the textures of images. */
#define PAINT_GPU_SHARED_MAX		64U

/* A texture's sides are rounded up to a multiple of this many texels, and are at most PAINT_GPU_TEXTURE_EDGE. */
#define PAINT_GPU_TEXTURE_STEP		16U
#define PAINT_GPU_TEXTURE_EDGE		4096U

/*
 * The bytes of textures kept between frames: four times those of the target's pixels, at least PAINT_GPU_TEXTURE_BUDGET
 * (all a small machine keeps) and at most PAINT_GPU_TEXTURE_BUDGET_MAX (a frame that draws more may hold up to twice
 * as many).
 */
#define PAINT_GPU_TEXTURE_BUDGET	((size_t)32U * 1024U * 1024U)
#define PAINT_GPU_TEXTURE_BUDGET_MAX	((size_t)128U * 1024U * 1024U)

struct paint_gpu_slot;
struct paint_gpu_image;
struct paint_gpu_group;
struct paint_gpu_layers;
struct paint_gpu_textures;
struct paint_canvases;
struct paint_videos;
struct paint_diagnose;
struct gpu_instance;

/*
 * The Vulkan objects of the GPU renderer.
 *
 * The instance, the device and its queue are the caller's.  One frame is
 * drawn at a time: a draw waits for its fence, and the caller of a
 * recorded frame waits for its own before the next one, so the host may
 * write the atlas and the instances between frames.
 */
struct paint_gpu {
	/* The device the renderer draws with. */
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;

	/* The pass (its color format and the layout it leaves the image in), the pipeline and what it binds. */
	VkFormat format;
	VkImageLayout final_layout;
	VkRenderPass pass;
	/*
	 * The passes the frame is drawn in when a backdrop filter divides it (the pixels it reads are copied out of the
	 * image between two): the first clears and ends in the transfer source layout, a middle one starts and ends in
	 * it, the last starts in it and ends in the final layout.  None when they could not be made.
	 */
	VkRenderPass split_first;
	VkRenderPass split_middle;
	VkRenderPass split_last;
	/* The image the frame is drawn into and whether it can be copied out of (the caller says, before the frame is staged): the backdrop filters are drawn apart by the CPU when it cannot. */
	VkImage target_image;
	int target_copy;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	/* The pipeline of the holes of video layers: it writes its color as it is (no blending). */
	VkPipeline hole_pipeline;
	/*
	 * The short way for the plain rectangles: a shader that writes the item's color, premultiplied, which draws the
	 * same pixels as the pipeline above for far less work; flat_pipeline does not blend (opaque ones), tint_pipeline
	 * blends as the pipeline above (see-through ones).  Either is none when it could not be made (those items are
	 * then drawn by the pipeline above).
	 */
	VkPipeline flat_pipeline;
	VkPipeline tint_pipeline;
	/*
	 * The short ways of the glyphs (upright, in their own color, with no rounded clip) and the images (with their own
	 * colors, on whole pixels; a large one that a rounded clip cuts, between its corners), which draw the same
	 * pixels as the pipeline above; either is none when it could not be made.
	 */
	VkPipeline glyph_pipeline;
	VkPipeline image_pipeline;
	/*
	 * The items the pipeline above does not draw, each with a shader of its own (the V3D's registers do not hold
	 * them beside the rest): a piece of a blurred shadow, and a glyph that shows an image.  Both are made with the
	 * pipeline above, and the renderer does not open without them.
	 */
	VkPipeline shadow_pipeline;
	VkPipeline tile_pipeline;
	VkPipeline gradient_pipeline;
	VkDescriptorPool descriptor_pool;
	VkDescriptorSet set;
	VkSampler sampler;

	/* The unit square's corners, then the frame's items (one instance each), host-visible and mapped, with room for capacity of them. */
	VkBuffer instances;
	VkDeviceMemory instance_memory;
	/* The bytes of each memory counted as the process's GPU memory (given back when it is freed). */
	size_t instance_memory_bytes;
	void *instance_map;
	size_t instance_capacity;
	struct wb_vector staged;
	/* The frame's drawing, in order: ranges of staged, holes and compositions of pictures (struct paint_gpu_command, layer.h). */
	struct wb_vector commands;
	/* The frame's pictures to draw, a group's after the groups inside it (struct paint_gpu_job, layer.h). */
	struct wb_vector jobs;
	/* The state the frame's staging keeps for the groups drawn as pictures (vulkan.c), made when the first is met. */
	void *levels;

	/* The atlas: a linear, host-written image, mapped for good, and whether it is still in the layout it was made in (the prepare of the frame that made it moves it to the general one before it returns). */
	VkImage atlas;
	VkDeviceMemory atlas_memory;
	size_t atlas_memory_bytes;
	VkImageView atlas_view;
	unsigned char *atlas_map;
	size_t atlas_pitch;
	int atlas_fresh;
	/* The atlas's side now, in texels. */
	uint32_t atlas_size;
	/* How many places the frame being staged was refused for lack of room (counted into the statistics when the frame is ready). */
	uint32_t dropped;
	/* How many times the texels of an image in the atlas are halved for the frame's images to fit it (0: a texel a pixel or more). */
	uint32_t coarse;
	/* Whether an image was refused a place for lack of room since the atlas last started over. */
	int image_refused;

	/*
	 * The atlas's packing: glyphs go left to right on shelves as tall as
	 * their tallest glyph.  The table maps a glyph's bitmap (which the text
	 * system keeps for its life) to its place; full says a glyph did not fit:
	 * the frame is staged again over an empty atlas, unless it started from
	 * one (then what did not fit is left out and the atlas starts over before
	 * the next frame).  Images go on the same
	 * shelves; their places are a list by the image's serial (an image's
	 * pixels may be freed and their memory used again, a serial never).
	 */
	uint32_t shelf_x;
	uint32_t shelf_y;
	uint32_t shelf_height;
	struct paint_gpu_slot *slots;
	size_t slot_capacity;
	size_t slot_count;
	struct wb_vector images;
	/* The serial given to each group picture drawn by the CPU, by its pixels' hash and size. */
	struct wb_vector groups;
	int full;

	/* The pictures of groups, kept between frames (layer.h); NULL until the renderer is open. */
	struct paint_gpu_layers *layers;
	/* The textures of the large images, kept between frames (texture.h); NULL until the renderer is open. */
	struct paint_gpu_textures *textures;
	/* The pictures of canvases drawn from their records (canvas-gpu.h); NULL until the first is met. */
	struct paint_canvases *canvases;
	/* The textures of videos drawn from their planes (video-gpu.h); NULL until the first is met. */
	struct paint_videos *videos;
	/* The number of the frame being staged, which the pictures' least-recently-used order counts in. */
	uint64_t frame;
	/* How many times the atlas was made or started over: the places of glyphs and images hold only while it stays. */
	uint64_t atlas_generation;
	/* The keys of the backdrops the last frame staged and the frame being staged: a backdrop is kept only when the last frame had it. */
	uint64_t backdrop_seen[PAINT_GPU_BACKDROP_SEEN];
	size_t backdrop_seen_count;
	uint64_t backdrop_now[PAINT_GPU_BACKDROP_SEEN];
	size_t backdrop_now_count;
	/*
	 * What the last frame staged, for a frame of a list of the same lineage at the same scroll and extent over the
	 * same atlas to draw again with only the pictures of its live items staged anew (vulkan.c): whether it may be,
	 * the lineage, scroll, extent and atlas it was staged with, whether something in it cannot be drawn again
	 * (pictures drawn by it, backdrops, groups drawn apart, videos), the images of the page drawn from textures and
	 * the live items (struct gpu_replay_image), the instances a frame drawn again changed, whether the frame being
	 * prepared is drawn again, and whether the buffer holds the instances as they were staged last.
	 */
	int replay_valid;
	uint64_t replay_lineage;
	struct paint_scroll replay_scroll;
	VkExtent2D replay_extent;
	uint64_t replay_generation;
	int replay_blocked;
	/* Whether the frame staged last left a canvas out for want of memory: its group pictures are not kept. */
	int image_missing;
	/*
	 * Shared images (shared-image.c): whether the device reads images of other devices, the images the last frame
	 * staged holds until it has finished, and those that could not be read.
	 */
	int shared_images;
	struct wb_vector shared_held;
	struct wb_vector shared_failures;
	struct wb_vector replay_images;
	/* What the frame's url() programs cost on the CPU, for the groups it draws there (paint_budget). */
	struct paint_budget budget;
	/*
	 * The url() programs the frame staged last left out because the GPU had no room for their pictures and the CPU no
	 * budget (a later frame may draw them), and whether the group being staged found no room.
	 */
	size_t filters_left;
	int layer_short;
	struct wb_vector replay_dirty;
	int replayed;
	int vertices_current;
	/* The scroll the last frame was staged at, the list it drew and the way it moved (1 up, 0 down: the way the textures of the next screen are made ahead of). */
	layout_unit prefetch_y;
	int prefetch_up;
	const struct paint_list *prefetch_list;

	/* One command buffer and the fence its submission signals. */
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;

	/*
	 * The measuring and checking modes the environment asks for (diagnose.h): the state of the counters and the check
	 * (NULL when neither is on) and the way the frame is drawn (PAINT_DRAW_*).  long_only is set while the check
	 * records its second drawing, which takes no short way (the shadows' and the images' glyphs keep their shaders).
	 */
	struct paint_diagnose *diagnose;
	int draw_mode;
	int long_only;

	/* Whether the list of the frame is the page's turned about the target (the caller sets it; such a frame is not compared with the one before). */
	int turned;

	/*
	 * The rows of the target above the page (0 when the page fills it), which the caller sets before the frame is
	 * recorded; and the row the drawing of the pass being recorded starts at: that number for the page's passes, 0 for
	 * a picture's own (paint_gpu_scissor adds it).  What the renderer draws is otherwise counted from the page's top.
	 */
	uint32_t origin_y;
	uint32_t pass_origin_y;

	/*
	 * The rectangle drawn over the page, which is not in its list (paint_gpu_over; over_set 0: none), and how many
	 * instances of the frame staged last are its own, after the list's (the command that draws them is the last one).
	 */
	struct paint_item over;
	int over_set;
	size_t over_staged;

	/* The Vulkan call that failed last, for the error line. */
	const char *operation;
};

/*
 * A device and an image of the renderer's own, for drawing without a
 * window: the instance, the device with its queue, the image (color
 * attachment and transfer source, in format) with its memory and view,
 * its extent, and the command buffer and fence of the copy that reads it
 * back.  operation names the Vulkan call that failed last.  shared_images
 * says that the device was made with the extensions that read images of
 * other devices (gpu/share.h).
 */
struct paint_offscreen {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkFormat format;
	VkImage image;
	VkDeviceMemory memory;
	size_t memory_bytes;
	VkImageView view;
	VkExtent2D extent;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	int shared_images;
	const char *operation;
};

/* The GPU renderer (vulkan.c). */
VkResult paint_gpu_open(struct paint_gpu *gpu, VkInstance instance, VkPhysicalDevice physical, uint32_t family, VkDevice device, VkFormat format, VkImageLayout final_layout, size_t layer_budget);
VkResult paint_gpu_prepare(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, layout_unit scroll_y, VkExtent2D extent, struct paint_video_state *video);
VkResult paint_gpu_prepare_at(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, VkExtent2D extent, struct paint_video_state *video);
void paint_gpu_over(struct paint_gpu *gpu, const struct paint_item *rect);
void paint_gpu_record(struct paint_gpu *gpu, VkCommandBuffer commands, const struct paint_list *list, VkFramebuffer framebuffer, VkExtent2D extent);
VkResult paint_gpu_draw(struct paint_gpu *gpu, const struct paint_list *list, struct text_system *text, layout_unit scroll_y, VkFramebuffer framebuffer, VkExtent2D extent, VkSemaphore wait, VkSemaphore signal, struct paint_video_state *video);
void paint_gpu_forget_glyphs(struct paint_gpu *gpu);
void paint_gpu_forget_layers(struct paint_gpu *gpu);
size_t paint_gpu_filters_left(const struct paint_gpu *gpu);
void paint_gpu_frame_done(struct paint_gpu *gpu, int submitted);

/* What paint_gpu_frame_done is told when the caller did not say whether the frame was submitted. */
#define PAINT_GPU_UNREPORTED	(-1)
void paint_gpu_close(struct paint_gpu *gpu);

/* Moves the images made since the last frame out of the layout they were made in, in a submission of its own (vulkan.c). */
VkResult paint_gpu_settle(struct paint_gpu *gpu);

/* Whether a staged instance is one the short way draws (vulkan.c). */
int paint_instance_flat(const struct gpu_instance *instance);

/* The offscreen image (vulkan.c). */
VkResult paint_offscreen_open(struct paint_offscreen *offscreen, uint32_t width, uint32_t height);
VkResult paint_offscreen_read(struct paint_offscreen *offscreen, uint32_t *pixels, size_t stride);
void paint_offscreen_close(struct paint_offscreen *offscreen);


/* Writes pixels (0xAARRGGBB, straight alpha) as texels with their colors premultiplied by their alpha: a filter that mixes texels then mixes what they show. */
static inline void
paint_gpu_premultiply_row(
	uint32_t *target,
	const uint32_t *source,
	size_t count)
{
	size_t at;
	uint32_t pixel;
	uint32_t alpha;

	for (at = 0; at < count; at++) {
		pixel = source[at];
		alpha = pixel >> 24;
		if (alpha == 255U)
			target[at] = pixel;
		else if (alpha == 0U)
			target[at] = 0U;
		else
			target[at] = (alpha << 24) | ((((pixel >> 16) & 0xffU) * alpha + 127U) / 255U << 16) |
			    ((((pixel >> 8) & 0xffU) * alpha + 127U) / 255U << 8) | (((pixel & 0xffU) * alpha + 127U) / 255U);
	}
}

#endif
