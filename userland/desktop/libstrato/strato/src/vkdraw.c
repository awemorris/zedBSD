/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vulkan 2D sprite renderer
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Implements the 2D drawing layer over Vulkan: pipeline table, per-frame
 * vertex and staging buffers, descriptor pool management, and texture
 * uploads/retirements.
 */

#include "vkrender-private.h"
#include "vkshaders.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Initial and maximum number of draw commands accepted in a single frame. */
#define VKDRAW_INIT_DRAWS	256U
#define VKDRAW_MAX_DRAWS	65536U

/* Vertices per sprite quad (two triangles) and floats per vertex. */
#define VKDRAW_QUAD_VERTS	6U
#define VKDRAW_VERTEX_FLOATS	7U

/* Initial staging buffer size (4 MiB) and descriptor pool size per batch. */
#define VKDRAW_INIT_STAGING	((VkDeviceSize)4U * 1024U * 1024U)
#define VKDRAW_POOL_SETS	1024U
#define VKDRAW_INIT_COPIES	64U

/* Pipeline indices matching the seven entries of kinds[]. */
enum vkdraw_kind {
	VKDRAW_KIND_NORMAL = 0,
	VKDRAW_KIND_ADD,
	VKDRAW_KIND_SUB,
	VKDRAW_KIND_DIM,
	VKDRAW_KIND_RULE,
	VKDRAW_KIND_MELT,
	VKDRAW_KIND_CROSS,
	VKDRAW_KIND_COUNT
};

/*
 * One row of the pipeline specification table.
 *
 * Captures the fragment SPIR-V and color blend equation for one drawing kind;
 * active indicates whether this kind is built in the current stage.
 */
struct draw_kind {
	const uint32_t *frag_words;
	size_t frag_size;
	VkBlendFactor src_color;
	VkBlendFactor dst_color;
	VkBlendOp color_op;
	int active;
};

/*
 * CPU-side layout of one vertex matching shaders/sprite.vert.
 */
struct vkdraw_vertex {
	float x;
	float y;
	float u1;
	float v1;
	float u2;
	float v2;
	float weight;
};

/*
 * One recorded sprite draw command referencing a descriptor set and vertex slice.
 */
struct vkdraw_cmd {
	uint32_t kind;
	VkDescriptorSet set;
	uint32_t first_vertex;
	uint32_t vertex_count;
	uint64_t tex1_id;
	uint64_t tex1_serial;
	uint64_t tex2_id;
	uint64_t tex2_serial;
};

/*
 * Snapshot of one draw command from the last presented frame for frame skipping.
 */
struct vkdraw_prev_cmd {
	uint32_t kind;
	uint32_t first_vertex;
	uint32_t vertex_count;
	uint64_t tex1_id;
	uint64_t tex1_serial;
	uint64_t tex2_id;
	uint64_t tex2_serial;
};

/*
 * One pending texture upload recorded in the current frame for prepare_copy().
 */
struct vkdraw_copy {
	struct vk_texture *tex;
	VkImage image;
	VkBuffer staging_buf;
	VkDeviceSize staging_offset;
	VkImageLayout old_layout;
	uint32_t width;
	uint32_t height;
	uint64_t serial;
};

/*
 * One descriptor pool and how many sets have been allocated from it this frame.
 */
struct vkdraw_pool {
	VkDescriptorPool pool;
	uint32_t used;
};

/*
 * Per-in-flight frame resources for 2D drawing.
 *
 * Each slot keeps its own CPU draw/vertex arrays, GPU vertex buffer, staging
 * buffer, pending copy list, and descriptor pools so two frames never collide.
 */
struct vkdraw_frame {
	struct vkdraw_cmd *draws;
	uint32_t draw_count;
	uint32_t draw_cap;
	int limit_logged;

	struct vkdraw_vertex *cpu_verts;
	uint32_t vert_count;
	uint32_t vert_cap;

	VkBuffer vertex_buf;
	VkDeviceMemory vertex_mem;
	void *vertex_map;
	VkDeviceSize vertex_bytes;

	VkBuffer staging_buf;
	VkDeviceMemory staging_mem;
	void *staging_map;
	VkDeviceSize staging_cap;
	VkDeviceSize staging_used;

	struct vkdraw_copy *copies;
	uint32_t copy_count;
	uint32_t copy_cap;

	struct vkdraw_pool *pools;
	uint32_t pool_count;
	uint32_t pool_cap;
	uint32_t pool_cursor;
};

/*
 * GPU texture state attached to struct hal_image.texture.
 *
 * Linked into a process-wide doubly linked list so device loss or cleanup can
 * release Vulkan handles without losing track of live hal_image pointers.
 */
struct vk_texture {
	struct hal_image *owner;
	uint64_t texture_id;
	VkImage image;
	VkDeviceMemory mem;
	VkImageView view;
	VkImageLayout layout;
	uint32_t width;
	uint32_t height;
	VkFormat format;
	int context_id;
	uint64_t update_serial;
	uint64_t uploaded_serial;
	uint64_t upload_frame_serial;
	uint64_t drawn_frame_serial;
	uint64_t last_use_serial;
	struct vk_texture *prev;
	struct vk_texture *next;
};

/*
 * Layer-wide Vulkan objects shared across both in-flight frame slots.
 */
struct vkdraw_state {
	VkSampler sampler;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout pipeline_layout;
	VkPipeline pipelines[VKDRAW_KIND_COUNT];
	struct vkdraw_frame frames[VKRENDER_FRAMES];
	struct vk_texture *textures_head;
	uint64_t next_texture_id;
	int prev_valid;
	int prev_screen_w;
	int prev_screen_h;
	int prev_view_x;
	int prev_view_y;
	int prev_view_w;
	int prev_view_h;
	struct vkdraw_prev_cmd *prev_draws;
	uint32_t prev_draw_count;
	uint32_t prev_draw_cap;
	struct vkdraw_vertex *prev_verts;
	uint32_t prev_vert_count;
	uint32_t prev_vert_cap;
	struct vkdraw_stats stats;
};

/* The seven drawing kinds mapped to their fragment shaders and blend equations. */
static const struct draw_kind kinds[VKDRAW_KIND_COUNT] = {
	{
		vkshader_normal_frag,
		sizeof(vkshader_normal_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_OP_ADD,
		1
	},
	{
		vkshader_normal_frag,
		sizeof(vkshader_normal_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE,
		VK_BLEND_OP_ADD,
		1
	},
	{
		vkshader_normal_frag,
		sizeof(vkshader_normal_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE,
		VK_BLEND_OP_REVERSE_SUBTRACT,
		1
	},
	{
		vkshader_dim_frag,
		sizeof(vkshader_dim_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_OP_ADD,
		1
	},
	{
		vkshader_rule_frag,
		sizeof(vkshader_rule_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_OP_ADD,
		1
	},
	{
		vkshader_melt_frag,
		sizeof(vkshader_melt_frag),
		VK_BLEND_FACTOR_SRC_ALPHA,
		VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_OP_ADD,
		1
	},
	{
		vkshader_cross_frag,
		sizeof(vkshader_cross_frag),
		VK_BLEND_FACTOR_ONE,
		VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_OP_ADD,
		1
	}
};

/* Process-wide 2D drawing state owned by vkdraw.c. */
static struct vkdraw_state draw_state;

static int vkdraw_create(struct vkrender_ctx *ctx);
static int vkdraw_resize(struct vkrender_ctx *ctx, uint32_t width, uint32_t height);
static int vkdraw_begin(struct vkrender_ctx *ctx);
static int vkdraw_prepare_copy(struct vkrender_ctx *ctx, VkCommandBuffer cmd);
static void vkdraw_record(struct vkrender_ctx *ctx, VkCommandBuffer cmd);
static void vkdraw_commit(struct vkrender_ctx *ctx, int succeeded);
static void vkdraw_lost(struct vkrender_ctx *ctx);
static void vkdraw_destroy(struct vkrender_ctx *ctx);
static int vkdraw_same(const struct vkrender_ctx *ctx);

static int create_sampler_and_layout(struct vkrender_ctx *ctx);
static int create_pipelines(struct vkrender_ctx *ctx);
static int create_shader_module(VkDevice device, const uint32_t *words, size_t size, VkShaderModule *out);
static void destroy_frame_slot(struct vkrender_ctx *ctx, struct vkdraw_frame *frame);
static void release_all_textures(VkDevice device);
static void retire_image_handles(VkDevice device, uint64_t h1, uint64_t h2, uint64_t h3);
static void retire_buffer_handles(VkDevice device, uint64_t h1, uint64_t h2, uint64_t h3);
static int ensure_staging_space(struct vkrender_ctx *ctx, struct vkdraw_frame *frame, VkDeviceSize needed);
static int ensure_vertex_buffer(struct vkrender_ctx *ctx, struct vkdraw_frame *frame, VkDeviceSize needed);
static int allocate_descriptor_set(struct vkrender_ctx *ctx, struct vkdraw_frame *frame, VkDescriptorSet *out_set);
static int ensure_texture_ready(struct vkrender_ctx *ctx, struct vkdraw_frame *frame, struct hal_image *img);
static int create_texture_image(struct vkrender_ctx *ctx, struct vk_texture *tex, VkFormat format, uint32_t width, uint32_t height);
static void link_texture(struct vk_texture *tex);
static void unlink_texture(struct vk_texture *tex);
static void emit_quad_corners(uint32_t kind, struct hal_image *img1, struct hal_image *img2, const float x[4], const float y[4], const float u1[4], const float v1[4], const float u2[4], const float v2[4], int alpha);
static void emit_quad(uint32_t kind, struct hal_image *img1, struct hal_image *img2, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, float u1_0, float v1_0, float u1_1, float v1_1, float u2_0, float v2_0, float u2_1, float v2_1, int alpha);
static void render_2d(uint32_t kind, int dst_left, int dst_top, int dst_width, int dst_height, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha);
static void render_3d(uint32_t kind, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha);
static void render_transition(uint32_t kind, struct hal_image *src_image, struct hal_image *rule_image, int value);
static void compute_affine_uv(float x1, float y1, float x2, float y2, float x3, float y3, float px, float py, float *out_u, float *out_v);
static int clamp_alpha(int alpha);
static int coords_valid(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4);
static VkFormat current_pixel_format(void);

/* The 2D rendering layer function table registered in vkrender.c. */
const struct vkrender_layer vkdraw_layer = {
	vkdraw_create,
	vkdraw_resize,
	vkdraw_begin,
	vkdraw_prepare_copy,
	vkdraw_record,
	vkdraw_commit,
	vkdraw_lost,
	vkdraw_destroy,
	vkdraw_same
};

/*
 * Chooses the Vulkan texture format matching the pixel byte order and endianness.
 */
VkFormat
vkrender_choose_texture_format(
	int order_rgba,
	int big_endian)
{
	/* RGBA in memory maps directly to R8G8B8A8 on little endian, A8B8G8R8 on big endian. */
	if (order_rgba != 0) {
		if (big_endian != 0)
			return VK_FORMAT_A8B8G8R8_UNORM_PACK32;

		return VK_FORMAT_R8G8B8A8_UNORM;
	}

	/* Big-endian BGRA has no native Vulkan 1.0 PACK32 format. */
	if (big_endian != 0)
		return VK_FORMAT_UNDEFINED;

	/* Little-endian BGRA maps directly to B8G8R8A8_UNORM. */
	return VK_FORMAT_B8G8R8A8_UNORM;
}

/*
 * Returns cumulative texture upload and image creation statistics.
 */
void
vkdraw_get_stats(
	struct vkdraw_stats *stats)
{
	if (stats != NULL)
		*stats = draw_state.stats;
}

/*
 * Tells the renderer that an image's pixels changed.
 */
void
vulkan_notify_image_update(
	struct hal_image *img)
{
	struct vk_texture *tex;

	if (img == NULL)
		return;

	img->need_upload = true;
	tex = (struct vk_texture *)img->texture;
	if (tex != NULL)
		tex->update_serial++;
}

/*
 * Tells the renderer that an image is going away.
 */
void
vulkan_notify_image_free(
	struct hal_image *img)
{
	struct vkrender_ctx *ctx;
	struct vk_texture *tex;
	uint64_t retire_serial;
	uint32_t i;
	uint32_t j;

	if (img == NULL)
		return;

	img->need_upload = false;
	tex = (struct vk_texture *)img->texture;
	if (tex == NULL)
		return;

	ctx = vkrender_context();

	/* Clears any pending copy pointer to tex so commit() never dereferences freed memory. */
	for (i = 0U; i < VKRENDER_FRAMES; i++) {
		for (j = 0U; j < draw_state.frames[i].copy_count; j++) {
			if (draw_state.frames[i].copies[j].tex == tex)
				draw_state.frames[i].copies[j].tex = NULL;
		}
	}

	/* Retires GPU handles once any in-flight or recorded draw using them finishes. */
	if (ctx->device != VK_NULL_HANDLE &&
	    (tex->view != VK_NULL_HANDLE || tex->image != VK_NULL_HANDLE || tex->mem != VK_NULL_HANDLE)) {
		if (ctx->in_frame != 0 && tex->drawn_frame_serial == ctx->frame_serial) {
			retire_serial = ctx->submit_serial + 1U;
		} else {
			retire_serial = tex->last_use_serial;
		}
		(void)vkrender_retire(retire_serial,
				      retire_image_handles,
				      (uint64_t)(uintptr_t)tex->view,
				      (uint64_t)(uintptr_t)tex->image,
				      (uint64_t)(uintptr_t)tex->mem);
	}

	unlink_texture(tex);
	free(tex);
	img->texture = NULL;
}

/*
 * Draws an image blended by its alpha onto an axis-aligned rectangle.
 */
void
vulkan_render_image_normal(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 2D quad helper with the normal pipeline. */
	render_2d(VKDRAW_KIND_NORMAL,
		  dst_left,
		  dst_top,
		  dst_width,
		  dst_height,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image added to the screen onto an axis-aligned rectangle.
 */
void
vulkan_render_image_add(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 2D quad helper with the additive pipeline. */
	render_2d(VKDRAW_KIND_ADD,
		  dst_left,
		  dst_top,
		  dst_width,
		  dst_height,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image subtracted from the screen onto an axis-aligned rectangle.
 */
void
vulkan_render_image_sub(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 2D quad helper with the subtractive pipeline. */
	render_2d(VKDRAW_KIND_SUB,
		  dst_left,
		  dst_top,
		  dst_width,
		  dst_height,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image dimmed by half RGB onto an axis-aligned rectangle.
 */
void
vulkan_render_image_dim(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 2D quad helper with the dim pipeline. */
	render_2d(VKDRAW_KIND_DIM,
		  dst_left,
		  dst_top,
		  dst_width,
		  dst_height,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws a rule transition with 1:1 top-left alignment of the rule image.
 */
void
vulkan_render_image_rule(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int threshold)
{
	/* Delegates to the shared transition helper with the 1-bit rule pipeline. */
	render_transition(VKDRAW_KIND_RULE, src_image, rule_image, threshold);
}

/*
 * Draws a melting transition with 1:1 top-left alignment of the rule image.
 */
void
vulkan_render_image_melt(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int progress)
{
	/* Delegates to the shared transition helper with the 8-bit melt pipeline. */
	render_transition(VKDRAW_KIND_MELT, src_image, rule_image, progress);
}

/*
 * Draws a cross fade of two images positioned at integer screen offsets.
 */
void
vulkan_render_image_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	int src1_left,
	int src1_top,
	int src2_left,
	int src2_top,
	int alpha)
{
	struct vkrender_ctx *ctx;
	float sw1;
	float sh1;
	float sw2;
	float sh2;
	float w;
	float h;

	ctx = vkrender_context();

	/* Ignores invalid images or empty screen dimensions. */
	if (src1_image == NULL ||
	    src2_image == NULL ||
	    src1_image->width <= 0 ||
	    src1_image->height <= 0 ||
	    src2_image->width <= 0 ||
	    src2_image->height <= 0)
		return;
	if (ctx->screen_w <= 0 || ctx->screen_h <= 0)
		return;

	alpha = clamp_alpha(alpha);
	sw1 = (float)src1_image->width;
	sh1 = (float)src1_image->height;
	sw2 = (float)src2_image->width;
	sh2 = (float)src2_image->height;
	w = (float)ctx->screen_w;
	h = (float)ctx->screen_h;

	/* Covers the logical screen; cross.frag discards samples outside [0, 1]. */
	emit_quad(VKDRAW_KIND_CROSS,
		  src1_image,
		  src2_image,
		  0.0f,
		  0.0f,
		  w,
		  0.0f,
		  0.0f,
		  h,
		  w,
		  h,
		  (float)(-src1_left) / sw1,
		  (float)(-src1_top) / sh1,
		  (w - (float)src1_left) / sw1,
		  (h - (float)src1_top) / sh1,
		  (float)(-src2_left) / sw2,
		  (float)(-src2_top) / sh2,
		  (w - (float)src2_left) / sw2,
		  (h - (float)src2_top) / sh2,
		  alpha);
}

/*
 * Draws an image blended by its alpha on four arbitrary corners.
 */
void
vulkan_render_image_3d_normal(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 3D quad helper with the normal pipeline. */
	render_3d(VKDRAW_KIND_NORMAL,
		  x1, y1, x2, y2, x3, y3, x4, y4,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image added to the screen on four arbitrary corners.
 */
void
vulkan_render_image_3d_add(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 3D quad helper with the additive pipeline. */
	render_3d(VKDRAW_KIND_ADD,
		  x1, y1, x2, y2, x3, y3, x4, y4,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image subtracted from the screen on four arbitrary corners.
 */
void
vulkan_render_image_3d_sub(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 3D quad helper with the subtractive pipeline. */
	render_3d(VKDRAW_KIND_SUB,
		  x1, y1, x2, y2, x3, y3, x4, y4,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws an image dimmed by half RGB on four arbitrary corners.
 */
void
vulkan_render_image_3d_dim(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	/* Delegates to the shared 3D quad helper with the dim pipeline. */
	render_3d(VKDRAW_KIND_DIM,
		  x1, y1, x2, y2, x3, y3, x4, y4,
		  src_image,
		  src_left,
		  src_top,
		  src_width,
		  src_height,
		  alpha);
}

/*
 * Draws a cross fade of two images positioned by two sets of four corners.
 *
 * Covers the screen-clipped bounding rectangle of both quads; pixels outside
 * either quad become transparent via cross.frag's UV bounds check.
 */
void
vulkan_render_image_3d_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	float src1_x1,
	float src1_y1,
	float src1_x2,
	float src1_y2,
	float src1_x3,
	float src1_y3,
	float src1_x4,
	float src1_y4,
	float src2_x1,
	float src2_y1,
	float src2_x2,
	float src2_y2,
	float src2_x3,
	float src2_y3,
	float src2_x4,
	float src2_y4,
	int alpha)
{
	struct vkrender_ctx *ctx;
	float xs[8];
	float ys[8];
	float min_x;
	float max_x;
	float min_y;
	float max_y;
	float bx[4];
	float by[4];
	float u1[4];
	float v1[4];
	float u2[4];
	float v2[4];
	int i;

	ctx = vkrender_context();

	/* Ignores invalid images or empty screen dimensions. */
	if (src1_image == NULL ||
	    src2_image == NULL ||
	    src1_image->width <= 0 ||
	    src1_image->height <= 0 ||
	    src2_image->width <= 0 ||
	    src2_image->height <= 0)
		return;
	if (ctx->screen_w <= 0 || ctx->screen_h <= 0)
		return;

	/* Rejects NaN or out-of-range coordinates matching drawimage.h. */
	if (!coords_valid(src1_x1, src1_y1, src1_x2, src1_y2, src1_x3, src1_y3, src1_x4, src1_y4))
		return;
	if (!coords_valid(src2_x1, src2_y1, src2_x2, src2_y2, src2_x3, src2_y3, src2_x4, src2_y4))
		return;

	alpha = clamp_alpha(alpha);

	/* Computes the screen-clamped bounding box of both quads. */
	xs[0] = src1_x1; xs[1] = src1_x2; xs[2] = src1_x3; xs[3] = src1_x4;
	xs[4] = src2_x1; xs[5] = src2_x2; xs[6] = src2_x3; xs[7] = src2_x4;
	ys[0] = src1_y1; ys[1] = src1_y2; ys[2] = src1_y3; ys[3] = src1_y4;
	ys[4] = src2_y1; ys[5] = src2_y2; ys[6] = src2_y3; ys[7] = src2_y4;
	min_x = xs[0];
	max_x = xs[0];
	min_y = ys[0];
	max_y = ys[0];
	for (i = 1; i < 8; i++) {
		if (xs[i] < min_x)
			min_x = xs[i];
		if (xs[i] > max_x)
			max_x = xs[i];
		if (ys[i] < min_y)
			min_y = ys[i];
		if (ys[i] > max_y)
			max_y = ys[i];
	}

	if (min_x < 0.0f)
		min_x = 0.0f;
	if (min_y < 0.0f)
		min_y = 0.0f;
	if (max_x > (float)ctx->screen_w)
		max_x = (float)ctx->screen_w;
	if (max_y > (float)ctx->screen_h)
		max_y = (float)ctx->screen_h;
	if (min_x >= max_x || min_y >= max_y)
		return;

	/* Evaluates affine texture coordinates at the four bounding-box corners. */
	bx[0] = min_x; by[0] = min_y;
	bx[1] = max_x; by[1] = min_y;
	bx[2] = min_x; by[2] = max_y;
	bx[3] = max_x; by[3] = max_y;
	for (i = 0; i < 4; i++) {
		compute_affine_uv(src1_x1,
				  src1_y1,
				  src1_x2,
				  src1_y2,
				  src1_x3,
				  src1_y3,
				  bx[i],
				  by[i],
				  &u1[i],
				  &v1[i]);
		compute_affine_uv(src2_x1,
				  src2_y1,
				  src2_x2,
				  src2_y2,
				  src2_x3,
				  src2_y3,
				  bx[i],
				  by[i],
				  &u2[i],
				  &v2[i]);
	}

	/* Emits one quad covering the combined bounds with per-corner UVs. */
	emit_quad_corners(VKDRAW_KIND_CROSS,
			  src1_image,
			  src2_image,
			  bx,
			  by,
			  u1,
			  v1,
			  u2,
			  v2,
			  alpha);
}

/* Creates the sampler, descriptor layout, pipeline layout, and active pipelines. */
static int
vkdraw_create(
	struct vkrender_ctx *ctx)
{
	struct vk_texture *kept_textures;
	struct vkdraw_stats kept_stats;
	uint64_t kept_next_id;
	int error;

	/* Preserves live texture wrappers, IDs, and stats across device re-initialization. */
	kept_textures = draw_state.textures_head;
	kept_stats = draw_state.stats;
	kept_next_id = draw_state.next_texture_id;
	memset(&draw_state, 0, sizeof(draw_state));
	draw_state.textures_head = kept_textures;
	draw_state.stats = kept_stats;
	draw_state.next_texture_id = kept_next_id;

	error = create_sampler_and_layout(ctx);
	if (error != 0) {
		vkdraw_destroy(ctx);
		return error;
	}

	error = create_pipelines(ctx);
	if (error != 0) {
		vkdraw_destroy(ctx);
		return error;
	}

	/* Succeeded: pipelines and layouts are ready. */
	return 0;
}

/* Handles render target size changes (viewport/scissor are dynamic). */
static int
vkdraw_resize(
	struct vkrender_ctx *ctx,
	uint32_t width,
	uint32_t height)
{
	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);

	return 0;
}

/* Resets the current frame slot's draw array, staging offset, and descriptor pools. */
static int
vkdraw_begin(
	struct vkrender_ctx *ctx)
{
	struct vkdraw_frame *frame;
	uint32_t i;
	VkResult result;

	frame = &draw_state.frames[ctx->frame_index];
	frame->draw_count = 0U;
	frame->vert_count = 0U;
	frame->copy_count = 0U;
	frame->staging_used = 0U;
	frame->limit_logged = 0;
	frame->pool_cursor = 0U;

	/* Resets all descriptor pools owned by this slot so sets can be reused. */
	for (i = 0U; i < frame->pool_count; i++) {
		result = vkResetDescriptorPool(ctx->device, frame->pools[i].pool, 0U);
		if (result != VK_SUCCESS)
			return EIO;
		frame->pools[i].used = 0U;
	}

	/* Succeeded: the frame slot is clean for new draws. */
	return 0;
}

/* Records barriers and staging-to-image copies for textures updated this frame. */
static int
vkdraw_prepare_copy(
	struct vkrender_ctx *ctx,
	VkCommandBuffer cmd)
{
	struct vkdraw_frame *frame;
	struct vkdraw_copy *copy;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy region;
	VkPipelineStageFlags src_stage;
	VkDeviceSize vbytes;
	uint32_t i;

	frame = &draw_state.frames[ctx->frame_index];

	/* Uploads CPU vertices into this slot's host-visible vertex buffer. */
	if (frame->vert_count != 0U) {
		vbytes = (VkDeviceSize)frame->vert_count * sizeof(struct vkdraw_vertex);
		if (ensure_vertex_buffer(ctx, frame, vbytes) != 0)
			return EIO;
		memcpy(frame->vertex_map, frame->cpu_verts, (size_t)vbytes);
	}

	/* Transitions and copies every texture queued during this frame. */
	for (i = 0U; i < frame->copy_count; i++) {
		copy = &frame->copies[i];

		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = copy->image;
		barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier.subresourceRange.levelCount = 1U;
		barrier.subresourceRange.layerCount = 1U;
		barrier.oldLayout = copy->old_layout;
		barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

		if (copy->old_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			src_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		} else {
			barrier.srcAccessMask = 0U;
			src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
		}

		vkCmdPipelineBarrier(cmd,
				     src_stage,
				     VK_PIPELINE_STAGE_TRANSFER_BIT,
				     0U,
				     0U,
				     NULL,
				     0U,
				     NULL,
				     1U,
				     &barrier);

		memset(&region, 0, sizeof(region));
		region.bufferOffset = copy->staging_offset;
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.layerCount = 1U;
		region.imageExtent.width = copy->width;
		region.imageExtent.height = copy->height;
		region.imageExtent.depth = 1U;
		vkCmdCopyBufferToImage(cmd,
				       copy->staging_buf,
				       copy->image,
				       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				       1U,
				       &region);

		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		vkCmdPipelineBarrier(cmd,
				     VK_PIPELINE_STAGE_TRANSFER_BIT,
				     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				     0U,
				     0U,
				     NULL,
				     0U,
				     NULL,
				     1U,
				     &barrier);

		/* Updates the tracked GPU layout now that the transition is recorded. */
		if (copy->tex != NULL && copy->tex->image == copy->image)
			copy->tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		draw_state.stats.copy_count++;
	}

	/* Succeeded: all copies are recorded before the render pass. */
	return 0;
}

/* Records dynamic viewport/scissor and all queued sprite draws inside the render pass. */
static void
vkdraw_record(
	struct vkrender_ctx *ctx,
	VkCommandBuffer cmd)
{
	struct vkdraw_frame *frame;
	VkViewport viewport;
	VkRect2D scissor;
	VkDeviceSize voffset;
	uint32_t last_kind;
	int64_t sx0;
	int64_t sy0;
	int64_t sx1;
	int64_t sy1;
	uint32_t i;

	frame = &draw_state.frames[ctx->frame_index];
	if (frame->draw_count == 0U || frame->vertex_buf == VK_NULL_HANDLE)
		return;
	if (ctx->view_w <= 0 || ctx->view_h <= 0 || ctx->extent.width == 0U || ctx->extent.height == 0U)
		return;

	/* Clamps the scissor rectangle to the target dimensions for Vulkan validity. */
	sx0 = ctx->view_x < 0 ? 0 : ctx->view_x;
	sy0 = ctx->view_y < 0 ? 0 : ctx->view_y;
	sx1 = (int64_t)ctx->view_x + (int64_t)ctx->view_w;
	sy1 = (int64_t)ctx->view_y + (int64_t)ctx->view_h;
	if (sx1 > (int64_t)ctx->extent.width)
		sx1 = (int64_t)ctx->extent.width;
	if (sy1 > (int64_t)ctx->extent.height)
		sy1 = (int64_t)ctx->extent.height;
	if (sx1 <= sx0 || sy1 <= sy0)
		return;

	viewport.x = (float)ctx->view_x;
	viewport.y = (float)ctx->view_y;
	viewport.width = (float)ctx->view_w;
	viewport.height = (float)ctx->view_h;
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(cmd, 0U, 1U, &viewport);

	scissor.offset.x = (int32_t)sx0;
	scissor.offset.y = (int32_t)sy0;
	scissor.extent.width = (uint32_t)(sx1 - sx0);
	scissor.extent.height = (uint32_t)(sy1 - sy0);
	vkCmdSetScissor(cmd, 0U, 1U, &scissor);

	voffset = 0U;
	vkCmdBindVertexBuffers(cmd, 0U, 1U, &frame->vertex_buf, &voffset);

	/* Binds pipelines only when kind changes and draws each sprite quad. */
	last_kind = VKDRAW_KIND_COUNT;
	for (i = 0U; i < frame->draw_count; i++) {
		if (frame->draws[i].kind != last_kind) {
			last_kind = frame->draws[i].kind;
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_state.pipelines[last_kind]);
		}
		vkCmdBindDescriptorSets(cmd,
					VK_PIPELINE_BIND_POINT_GRAPHICS,
					draw_state.pipeline_layout,
					0U,
					1U,
					&frame->draws[i].set,
					0U,
					NULL);
		vkCmdDraw(cmd, frame->draws[i].vertex_count, 1U, frame->draws[i].first_vertex, 0U);
	}
}

/* Clears need_upload on copied textures and snapshots the frame when submission succeeded. */
static void
vkdraw_commit(
	struct vkrender_ctx *ctx,
	int succeeded)
{
	struct vkdraw_frame *frame;
	struct vkdraw_copy *copy;
	struct vkdraw_prev_cmd *grown_draws;
	struct vkdraw_vertex *grown_verts;
	uint32_t i;

	if (succeeded == 0) {
		draw_state.prev_valid = 0;
		return;
	}

	frame = &draw_state.frames[ctx->frame_index == 0U ? VKRENDER_FRAMES - 1U : ctx->frame_index - 1U];

	/* Leaves need_upload set if the image was modified again after its copy was queued. */
	for (i = 0U; i < frame->copy_count; i++) {
		copy = &frame->copies[i];
		if (copy->tex != NULL &&
		    copy->tex->owner != NULL &&
		    copy->tex->update_serial == copy->serial) {
			copy->tex->owner->need_upload = false;
			copy->tex->owner->context = ctx->context_id;
		}
	}

	/* Saves the submitted draws and vertices for identical-frame detection. */
	if (frame->draw_count > draw_state.prev_draw_cap) {
		grown_draws = realloc(draw_state.prev_draws,
				      (size_t)frame->draw_count * sizeof(*grown_draws));
		if (grown_draws == NULL) {
			draw_state.prev_valid = 0;
			return;
		}
		draw_state.prev_draws = grown_draws;
		draw_state.prev_draw_cap = frame->draw_count;
	}

	if (frame->vert_count > draw_state.prev_vert_cap) {
		grown_verts = realloc(draw_state.prev_verts,
				      (size_t)frame->vert_count * sizeof(*grown_verts));
		if (grown_verts == NULL) {
			draw_state.prev_valid = 0;
			return;
		}
		draw_state.prev_verts = grown_verts;
		draw_state.prev_vert_cap = frame->vert_count;
	}

	for (i = 0U; i < frame->draw_count; i++) {
		draw_state.prev_draws[i].kind = frame->draws[i].kind;
		draw_state.prev_draws[i].first_vertex = frame->draws[i].first_vertex;
		draw_state.prev_draws[i].vertex_count = frame->draws[i].vertex_count;
		draw_state.prev_draws[i].tex1_id = frame->draws[i].tex1_id;
		draw_state.prev_draws[i].tex1_serial = frame->draws[i].tex1_serial;
		draw_state.prev_draws[i].tex2_id = frame->draws[i].tex2_id;
		draw_state.prev_draws[i].tex2_serial = frame->draws[i].tex2_serial;
	}

	if (frame->vert_count != 0U) {
		memcpy(draw_state.prev_verts,
		       frame->cpu_verts,
		       (size_t)frame->vert_count * sizeof(*draw_state.prev_verts));
	}

	draw_state.prev_draw_count = frame->draw_count;
	draw_state.prev_vert_count = frame->vert_count;
	draw_state.prev_screen_w = ctx->screen_w;
	draw_state.prev_screen_h = ctx->screen_h;
	draw_state.prev_view_x = ctx->view_x;
	draw_state.prev_view_y = ctx->view_y;
	draw_state.prev_view_w = ctx->view_w;
	draw_state.prev_view_h = ctx->view_h;
	draw_state.prev_valid = 1;
}

/* Releases Vulkan texture handles when the device is lost, keeping hal_image wrappers intact. */
static void
vkdraw_lost(
	struct vkrender_ctx *ctx)
{
	draw_state.prev_valid = 0;
	release_all_textures(ctx->device);
}

/* Destroys all pipelines, layouts, per-frame buffers, and GPU texture handles. */
static void
vkdraw_destroy(
	struct vkrender_ctx *ctx)
{
	uint32_t i;

	draw_state.prev_valid = 0;
	free(draw_state.prev_draws);
	draw_state.prev_draws = NULL;
	draw_state.prev_draw_count = 0U;
	draw_state.prev_draw_cap = 0U;
	free(draw_state.prev_verts);
	draw_state.prev_verts = NULL;
	draw_state.prev_vert_count = 0U;
	draw_state.prev_vert_cap = 0U;

	/* Destroys GPU handles of live textures while leaving struct vk_texture for hal_destroy_image(). */
	if (ctx->device != VK_NULL_HANDLE)
		release_all_textures(ctx->device);

	for (i = 0U; i < VKRENDER_FRAMES; i++)
		destroy_frame_slot(ctx, &draw_state.frames[i]);

	for (i = 0U; i < VKDRAW_KIND_COUNT; i++) {
		if (draw_state.pipelines[i] != VK_NULL_HANDLE) {
			vkDestroyPipeline(ctx->device, draw_state.pipelines[i], NULL);
			draw_state.pipelines[i] = VK_NULL_HANDLE;
		}
	}

	if (draw_state.pipeline_layout != VK_NULL_HANDLE) {
		vkDestroyPipelineLayout(ctx->device, draw_state.pipeline_layout, NULL);
		draw_state.pipeline_layout = VK_NULL_HANDLE;
	}
	if (draw_state.set_layout != VK_NULL_HANDLE) {
		vkDestroyDescriptorSetLayout(ctx->device, draw_state.set_layout, NULL);
		draw_state.set_layout = VK_NULL_HANDLE;
	}
	if (draw_state.sampler != VK_NULL_HANDLE) {
		vkDestroySampler(ctx->device, draw_state.sampler, NULL);
		draw_state.sampler = VK_NULL_HANDLE;
	}
}

/* Reports whether the current frame matches the last cleanly submitted frame. */
static int
vkdraw_same(
	const struct vkrender_ctx *ctx)
{
	const struct vkdraw_frame *frame;
	uint32_t i;

	if (draw_state.prev_valid == 0)
		return 0;

	frame = &draw_state.frames[ctx->frame_index];

	/* Any pending upload in this frame means the GPU work is not identical. */
	if (frame->copy_count != 0U)
		return 0;

	if (frame->draw_count != draw_state.prev_draw_count ||
	    frame->vert_count != draw_state.prev_vert_count)
		return 0;

	if (ctx->screen_w != draw_state.prev_screen_w ||
	    ctx->screen_h != draw_state.prev_screen_h ||
	    ctx->view_x != draw_state.prev_view_x ||
	    ctx->view_y != draw_state.prev_view_y ||
	    ctx->view_w != draw_state.prev_view_w ||
	    ctx->view_h != draw_state.prev_view_h)
		return 0;

	if (frame->vert_count != 0U &&
	    memcmp(frame->cpu_verts,
		   draw_state.prev_verts,
		   (size_t)frame->vert_count * sizeof(*frame->cpu_verts)) != 0)
		return 0;

	for (i = 0U; i < frame->draw_count; i++) {
		if (frame->draws[i].kind != draw_state.prev_draws[i].kind ||
		    frame->draws[i].first_vertex != draw_state.prev_draws[i].first_vertex ||
		    frame->draws[i].vertex_count != draw_state.prev_draws[i].vertex_count ||
		    frame->draws[i].tex1_id != draw_state.prev_draws[i].tex1_id ||
		    frame->draws[i].tex1_serial != draw_state.prev_draws[i].tex1_serial ||
		    frame->draws[i].tex2_id != draw_state.prev_draws[i].tex2_id ||
		    frame->draws[i].tex2_serial != draw_state.prev_draws[i].tex2_serial)
			return 0;
	}

	return 1;
}

/* Creates the shared linear sampler, 2-binding descriptor layout, and pipeline layout. */
static int
create_sampler_and_layout(
	struct vkrender_ctx *ctx)
{
	VkSamplerCreateInfo sampler;
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkPipelineLayoutCreateInfo layout_info;
	VkResult result;

	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_LINEAR;
	sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	result = vkCreateSampler(ctx->device, &sampler, NULL, &draw_state.sampler);
	if (result != VK_SUCCESS)
		return EIO;

	/* Two combined image samplers so 1-texture and 2-texture kinds share one layout. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0U;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[0].descriptorCount = 1U;
	bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[1].binding = 1U;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[1].descriptorCount = 1U;
	bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 2U;
	set_info.pBindings = bindings;
	result = vkCreateDescriptorSetLayout(ctx->device, &set_info, NULL, &draw_state.set_layout);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = 1U;
	layout_info.pSetLayouts = &draw_state.set_layout;
	result = vkCreatePipelineLayout(ctx->device, &layout_info, NULL, &draw_state.pipeline_layout);
	if (result != VK_SUCCESS)
		return EIO;

	return 0;
}

/* Creates the graphics pipeline for every active entry in kinds[]. */
static int
create_pipelines(
	struct vkrender_ctx *ctx)
{
	static const VkDynamicState dynamic_states[2] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	VkShaderModule vert_mod;
	VkShaderModule frag_mod;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription vbind;
	VkVertexInputAttributeDescription vattrs[4];
	VkPipelineVertexInputStateCreateInfo vinput;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState blend_att;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkGraphicsPipelineCreateInfo info;
	VkResult result;
	uint32_t i;
	int error;

	error = create_shader_module(ctx->device, vkshader_sprite_vert, sizeof(vkshader_sprite_vert), &vert_mod);
	if (error != 0)
		return error;

	memset(&vbind, 0, sizeof(vbind));
	vbind.binding = 0U;
	vbind.stride = (uint32_t)sizeof(struct vkdraw_vertex);
	vbind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	memset(vattrs, 0, sizeof(vattrs));
	vattrs[0].location = 0U;
	vattrs[0].binding = 0U;
	vattrs[0].format = VK_FORMAT_R32G32_SFLOAT;
	vattrs[0].offset = 0U;
	vattrs[1].location = 1U;
	vattrs[1].binding = 0U;
	vattrs[1].format = VK_FORMAT_R32G32_SFLOAT;
	vattrs[1].offset = 2U * sizeof(float);
	vattrs[2].location = 2U;
	vattrs[2].binding = 0U;
	vattrs[2].format = VK_FORMAT_R32G32_SFLOAT;
	vattrs[2].offset = 4U * sizeof(float);
	vattrs[3].location = 3U;
	vattrs[3].binding = 0U;
	vattrs[3].format = VK_FORMAT_R32_SFLOAT;
	vattrs[3].offset = 6U * sizeof(float);

	memset(&vinput, 0, sizeof(vinput));
	vinput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vinput.vertexBindingDescriptionCount = 1U;
	vinput.pVertexBindingDescriptions = &vbind;
	vinput.vertexAttributeDescriptionCount = 4U;
	vinput.pVertexAttributeDescriptions = vattrs;

	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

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

	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 2U;
	dynamic.pDynamicStates = dynamic_states;

	/* Builds one graphics pipeline per active row in kinds[]. */
	for (i = 0U; i < VKDRAW_KIND_COUNT; i++) {
		if (kinds[i].active == 0)
			continue;

		error = create_shader_module(ctx->device, kinds[i].frag_words, kinds[i].frag_size, &frag_mod);
		if (error != 0) {
			vkDestroyShaderModule(ctx->device, vert_mod, NULL);
			return error;
		}

		memset(stages, 0, sizeof(stages));
		stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		stages[0].module = vert_mod;
		stages[0].pName = "main";
		stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[1].module = frag_mod;
		stages[1].pName = "main";

		memset(&blend_att, 0, sizeof(blend_att));
		blend_att.blendEnable = VK_TRUE;
		blend_att.srcColorBlendFactor = kinds[i].src_color;
		blend_att.dstColorBlendFactor = kinds[i].dst_color;
		blend_att.colorBlendOp = kinds[i].color_op;
		blend_att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		blend_att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		blend_att.alphaBlendOp = VK_BLEND_OP_ADD;
		blend_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
					   VK_COLOR_COMPONENT_G_BIT |
					   VK_COLOR_COMPONENT_B_BIT |
					   VK_COLOR_COMPONENT_A_BIT;

		memset(&blend, 0, sizeof(blend));
		blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
		blend.attachmentCount = 1U;
		blend.pAttachments = &blend_att;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.stageCount = 2U;
		info.pStages = stages;
		info.pVertexInputState = &vinput;
		info.pInputAssemblyState = &assembly;
		info.pViewportState = &viewport;
		info.pRasterizationState = &raster;
		info.pMultisampleState = &multisample;
		info.pColorBlendState = &blend;
		info.pDynamicState = &dynamic;
		info.layout = draw_state.pipeline_layout;
		info.renderPass = ctx->pass;
		result = vkCreateGraphicsPipelines(ctx->device,
						   VK_NULL_HANDLE,
						   1U,
						   &info,
						   NULL,
						   &draw_state.pipelines[i]);
		vkDestroyShaderModule(ctx->device, frag_mod, NULL);
		if (result != VK_SUCCESS) {
			vkDestroyShaderModule(ctx->device, vert_mod, NULL);
			return EIO;
		}
	}

	vkDestroyShaderModule(ctx->device, vert_mod, NULL);
	return 0;
}

/* Wraps SPIR-V words in a Vulkan shader module. */
static int
create_shader_module(
	VkDevice device,
	const uint32_t *words,
	size_t size,
	VkShaderModule *out)
{
	VkShaderModuleCreateInfo info;
	VkResult result;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = size;
	info.pCode = words;
	result = vkCreateShaderModule(device, &info, NULL, out);
	if (result != VK_SUCCESS)
		return EIO;

	return 0;
}

/* Frees all CPU arrays and GPU buffers/pools owned by one frame slot. */
static void
destroy_frame_slot(
	struct vkrender_ctx *ctx,
	struct vkdraw_frame *frame)
{
	uint32_t i;

	if (ctx->device != VK_NULL_HANDLE) {
		if (frame->vertex_map != NULL) {
			vkUnmapMemory(ctx->device, frame->vertex_mem);
			frame->vertex_map = NULL;
		}
		if (frame->vertex_buf != VK_NULL_HANDLE)
			vkDestroyBuffer(ctx->device, frame->vertex_buf, NULL);
		if (frame->vertex_mem != VK_NULL_HANDLE)
			vkFreeMemory(ctx->device, frame->vertex_mem, NULL);

		if (frame->staging_map != NULL) {
			vkUnmapMemory(ctx->device, frame->staging_mem);
			frame->staging_map = NULL;
		}
		if (frame->staging_buf != VK_NULL_HANDLE)
			vkDestroyBuffer(ctx->device, frame->staging_buf, NULL);
		if (frame->staging_mem != VK_NULL_HANDLE)
			vkFreeMemory(ctx->device, frame->staging_mem, NULL);

		for (i = 0U; i < frame->pool_count; i++) {
			if (frame->pools[i].pool != VK_NULL_HANDLE)
				vkDestroyDescriptorPool(ctx->device, frame->pools[i].pool, NULL);
		}
	}

	free(frame->draws);
	free(frame->cpu_verts);
	free(frame->copies);
	free(frame->pools);
	memset(frame, 0, sizeof(*frame));
}

/* Destroys Vulkan handles of all live textures while preserving the structs for hal_destroy_image(). */
static void
release_all_textures(
	VkDevice device)
{
	struct vk_texture *tex;

	for (tex = draw_state.textures_head; tex != NULL; tex = tex->next) {
		if (tex->view != VK_NULL_HANDLE) {
			vkDestroyImageView(device, tex->view, NULL);
			tex->view = VK_NULL_HANDLE;
		}
		if (tex->image != VK_NULL_HANDLE) {
			vkDestroyImage(device, tex->image, NULL);
			tex->image = VK_NULL_HANDLE;
		}
		if (tex->mem != VK_NULL_HANDLE) {
			vkFreeMemory(device, tex->mem, NULL);
			tex->mem = VK_NULL_HANDLE;
		}
		tex->layout = VK_IMAGE_LAYOUT_UNDEFINED;
		tex->upload_frame_serial = 0U;
		tex->drawn_frame_serial = 0U;
	}
}

/* Retirement callback for image view, image, and device memory. */
static void
retire_image_handles(
	VkDevice device,
	uint64_t h1,
	uint64_t h2,
	uint64_t h3)
{
	VkImageView view;
	VkImage image;
	VkDeviceMemory mem;

	view = (VkImageView)(uintptr_t)h1;
	image = (VkImage)(uintptr_t)h2;
	mem = (VkDeviceMemory)(uintptr_t)h3;

	if (view != VK_NULL_HANDLE)
		vkDestroyImageView(device, view, NULL);
	if (image != VK_NULL_HANDLE)
		vkDestroyImage(device, image, NULL);
	if (mem != VK_NULL_HANDLE)
		vkFreeMemory(device, mem, NULL);
}

/* Retirement callback for staging or vertex buffer and its device memory. */
static void
retire_buffer_handles(
	VkDevice device,
	uint64_t h1,
	uint64_t h2,
	uint64_t h3)
{
	VkBuffer buf;
	VkDeviceMemory mem;

	UNUSED_PARAMETER(h3);

	buf = (VkBuffer)(uintptr_t)h1;
	mem = (VkDeviceMemory)(uintptr_t)h2;

	if (buf != VK_NULL_HANDLE)
		vkDestroyBuffer(device, buf, NULL);
	if (mem != VK_NULL_HANDLE)
		vkFreeMemory(device, mem, NULL);
}

/* Ensures the frame's staging buffer has room for needed bytes, retiring an undersized buffer. */
static int
ensure_staging_space(
	struct vkrender_ctx *ctx,
	struct vkdraw_frame *frame,
	VkDeviceSize needed)
{
	VkBufferCreateInfo buf_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	VkDeviceSize new_cap;
	VkBuffer new_buf;
	VkDeviceMemory new_mem;
	void *new_map;
	uint32_t mem_index;
	VkResult result;
	int error;

	if (frame->staging_buf != VK_NULL_HANDLE &&
	    frame->staging_used + needed <= frame->staging_cap)
		return 0;

	/* Retires the old staging buffer after this frame's submit since earlier copies still point into it. */
	if (frame->staging_buf != VK_NULL_HANDLE) {
		if (frame->staging_map != NULL) {
			vkUnmapMemory(ctx->device, frame->staging_mem);
			frame->staging_map = NULL;
		}
		(void)vkrender_retire(ctx->submit_serial + 1U,
				      retire_buffer_handles,
				      (uint64_t)(uintptr_t)frame->staging_buf,
				      (uint64_t)(uintptr_t)frame->staging_mem,
				      0U);
		frame->staging_buf = VK_NULL_HANDLE;
		frame->staging_mem = VK_NULL_HANDLE;
		frame->staging_cap = 0U;
		frame->staging_used = 0U;
	}

	new_cap = frame->staging_cap == 0U ? VKDRAW_INIT_STAGING : frame->staging_cap;
	while (new_cap < needed)
		new_cap *= 2U;

	memset(&buf_info, 0, sizeof(buf_info));
	buf_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buf_info.size = new_cap;
	buf_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	buf_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(ctx->device, &buf_info, NULL, &new_buf);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetBufferMemoryRequirements(ctx->device, new_buf, &req);
	error = vkrender_find_memory_type(req.memoryTypeBits,
					  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
					  &mem_index);
	if (error != 0) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		return error;
	}

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_index;
	result = vkAllocateMemory(ctx->device, &alloc, NULL, &new_mem);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		return EIO;
	}

	result = vkBindBufferMemory(ctx->device, new_buf, new_mem, 0U);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		vkFreeMemory(ctx->device, new_mem, NULL);
		return EIO;
	}

	result = vkMapMemory(ctx->device, new_mem, 0U, VK_WHOLE_SIZE, 0U, &new_map);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		vkFreeMemory(ctx->device, new_mem, NULL);
		return EIO;
	}

	frame->staging_buf = new_buf;
	frame->staging_mem = new_mem;
	frame->staging_map = new_map;
	frame->staging_cap = new_cap;
	frame->staging_used = 0U;

	return 0;
}

/* Ensures the frame slot's GPU vertex buffer holds at least needed bytes. */
static int
ensure_vertex_buffer(
	struct vkrender_ctx *ctx,
	struct vkdraw_frame *frame,
	VkDeviceSize needed)
{
	VkBufferCreateInfo buf_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	VkDeviceSize new_bytes;
	VkBuffer new_buf;
	VkDeviceMemory new_mem;
	void *new_map;
	uint32_t mem_index;
	VkResult result;
	int error;

	if (frame->vertex_buf != VK_NULL_HANDLE && frame->vertex_bytes >= needed)
		return 0;

	if (frame->vertex_buf != VK_NULL_HANDLE) {
		if (frame->vertex_map != NULL) {
			vkUnmapMemory(ctx->device, frame->vertex_mem);
			frame->vertex_map = NULL;
		}
		vkDestroyBuffer(ctx->device, frame->vertex_buf, NULL);
		vkFreeMemory(ctx->device, frame->vertex_mem, NULL);
		frame->vertex_buf = VK_NULL_HANDLE;
		frame->vertex_mem = VK_NULL_HANDLE;
		frame->vertex_bytes = 0U;
	}

	new_bytes = (VkDeviceSize)VKDRAW_INIT_DRAWS * VKDRAW_QUAD_VERTS * sizeof(struct vkdraw_vertex);
	while (new_bytes < needed)
		new_bytes *= 2U;

	memset(&buf_info, 0, sizeof(buf_info));
	buf_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buf_info.size = new_bytes;
	buf_info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	buf_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(ctx->device, &buf_info, NULL, &new_buf);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetBufferMemoryRequirements(ctx->device, new_buf, &req);
	error = vkrender_find_memory_type(req.memoryTypeBits,
					  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
					  &mem_index);
	if (error != 0) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		return error;
	}

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_index;
	result = vkAllocateMemory(ctx->device, &alloc, NULL, &new_mem);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		return EIO;
	}

	result = vkBindBufferMemory(ctx->device, new_buf, new_mem, 0U);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		vkFreeMemory(ctx->device, new_mem, NULL);
		return EIO;
	}

	result = vkMapMemory(ctx->device, new_mem, 0U, VK_WHOLE_SIZE, 0U, &new_map);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(ctx->device, new_buf, NULL);
		vkFreeMemory(ctx->device, new_mem, NULL);
		return EIO;
	}

	frame->vertex_buf = new_buf;
	frame->vertex_mem = new_mem;
	frame->vertex_map = new_map;
	frame->vertex_bytes = new_bytes;

	return 0;
}

/* Allocates one descriptor set from the current slot's pools, growing pools on demand. */
static int
allocate_descriptor_set(
	struct vkrender_ctx *ctx,
	struct vkdraw_frame *frame,
	VkDescriptorSet *out_set)
{
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool_info;
	struct vkdraw_pool *grown;
	VkDescriptorPool new_pool;
	uint32_t new_cap;
	VkResult result;

	/* Finds an existing pool with remaining capacity without exceeding Vulkan 1.0 limits. */
	while (frame->pool_cursor < frame->pool_count) {
		if (frame->pools[frame->pool_cursor].used < VKDRAW_POOL_SETS) {
			memset(&alloc, 0, sizeof(alloc));
			alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			alloc.descriptorPool = frame->pools[frame->pool_cursor].pool;
			alloc.descriptorSetCount = 1U;
			alloc.pSetLayouts = &draw_state.set_layout;
			result = vkAllocateDescriptorSets(ctx->device, &alloc, out_set);
			if (result != VK_SUCCESS)
				return EIO;

			frame->pools[frame->pool_cursor].used++;
			return 0;
		}
		frame->pool_cursor++;
	}

	/* Appends a fresh pool when existing pools for this frame are full. */
	if (frame->pool_count == frame->pool_cap) {
		new_cap = frame->pool_cap == 0U ? 4U : frame->pool_cap * 2U;
		grown = realloc(frame->pools, (size_t)new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		frame->pools = grown;
		frame->pool_cap = new_cap;
	}

	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = VKDRAW_POOL_SETS * 2U;

	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.maxSets = VKDRAW_POOL_SETS;
	pool_info.poolSizeCount = 1U;
	pool_info.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &new_pool);
	if (result != VK_SUCCESS)
		return EIO;

	frame->pools[frame->pool_count].pool = new_pool;
	frame->pools[frame->pool_count].used = 0U;
	frame->pool_cursor = frame->pool_count;
	frame->pool_count++;

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool = new_pool;
	alloc.descriptorSetCount = 1U;
	alloc.pSetLayouts = &draw_state.set_layout;
	result = vkAllocateDescriptorSets(ctx->device, &alloc, out_set);
	if (result != VK_SUCCESS)
		return EIO;

	frame->pools[frame->pool_cursor].used++;
	return 0;
}

/* Ensures img has an up-to-date VkImage for this frame, queueing a staging copy when needed. */
static int
ensure_texture_ready(
	struct vkrender_ctx *ctx,
	struct vkdraw_frame *frame,
	struct hal_image *img)
{
	struct vk_texture *tex;
	struct vkdraw_copy *grown_copies;
	VkFormat format;
	VkDeviceSize bytes;
	uint32_t new_cap;
	int need_copy;
	int error;

	if (img->pixels == NULL || img->width <= 0 || img->height <= 0)
		return EINVAL;

	if ((uint32_t)img->width > ctx->max_image_dim || (uint32_t)img->height > ctx->max_image_dim) {
		hal_log_warn("Image is too large for device (%dx%d, max %u).",
			     img->width,
			     img->height,
			     ctx->max_image_dim);
		return EINVAL;
	}

	format = current_pixel_format();
	if (format == VK_FORMAT_UNDEFINED)
		return ENOTSUP;

	/* Creates the texture wrapper on first use. */
	tex = (struct vk_texture *)img->texture;
	if (tex == NULL) {
		tex = calloc(1U, sizeof(*tex));
		if (tex == NULL)
			return ENOMEM;

		tex->owner = img;
		tex->texture_id = ++draw_state.next_texture_id;
		tex->update_serial = 1U;
		link_texture(tex);
		img->texture = tex;
	}

	/* Uploads when image content changed, previous upload was dropped, or device epoch changed. */
	need_copy = 0;
	if (tex->image == VK_NULL_HANDLE ||
	    tex->layout == VK_IMAGE_LAYOUT_UNDEFINED ||
	    tex->context_id != ctx->context_id ||
	    img->context != ctx->context_id ||
	    tex->width != (uint32_t)img->width ||
	    tex->height != (uint32_t)img->height ||
	    tex->format != format ||
	    img->need_upload) {
		if (tex->upload_frame_serial != ctx->frame_serial ||
		    tex->uploaded_serial != tex->update_serial ||
		    tex->image == VK_NULL_HANDLE ||
		    tex->context_id != ctx->context_id)
			need_copy = 1;
	}

	if (need_copy == 0)
		return 0;

	/*
	 * If this frame already recorded a draw against the current VkImage,
	 * retire it and allocate a fresh VkImage so earlier draws keep the old pixels.
	 */
	if (tex->image != VK_NULL_HANDLE &&
	    (tex->drawn_frame_serial == ctx->frame_serial ||
	     tex->width != (uint32_t)img->width ||
	     tex->height != (uint32_t)img->height ||
	     tex->format != format ||
	     tex->context_id != ctx->context_id)) {
		uint64_t retire_serial;

		retire_serial = tex->drawn_frame_serial == ctx->frame_serial ?
				(ctx->submit_serial + 1U) : tex->last_use_serial;
		(void)vkrender_retire(retire_serial,
				      retire_image_handles,
				      (uint64_t)(uintptr_t)tex->view,
				      (uint64_t)(uintptr_t)tex->image,
				      (uint64_t)(uintptr_t)tex->mem);
		tex->view = VK_NULL_HANDLE;
		tex->image = VK_NULL_HANDLE;
		tex->mem = VK_NULL_HANDLE;
		tex->layout = VK_IMAGE_LAYOUT_UNDEFINED;
	}

	if (tex->image == VK_NULL_HANDLE) {
		error = create_texture_image(ctx, tex, format, (uint32_t)img->width, (uint32_t)img->height);
		if (error != 0)
			return error;
	}

	bytes = (VkDeviceSize)(uint32_t)img->width * (VkDeviceSize)(uint32_t)img->height * 4U;
	error = ensure_staging_space(ctx, frame, bytes);
	if (error != 0)
		return error;

	/* Copies the host pixel buffer into the aligned staging slice. */
	memcpy((uint8_t *)frame->staging_map + frame->staging_used, img->pixels, (size_t)bytes);

	if (frame->copy_count == frame->copy_cap) {
		new_cap = frame->copy_cap == 0U ? VKDRAW_INIT_COPIES : frame->copy_cap * 2U;
		grown_copies = realloc(frame->copies, (size_t)new_cap * sizeof(*grown_copies));
		if (grown_copies == NULL)
			return ENOMEM;
		frame->copies = grown_copies;
		frame->copy_cap = new_cap;
	}

	frame->copies[frame->copy_count].tex = tex;
	frame->copies[frame->copy_count].image = tex->image;
	frame->copies[frame->copy_count].staging_buf = frame->staging_buf;
	frame->copies[frame->copy_count].staging_offset = frame->staging_used;
	frame->copies[frame->copy_count].old_layout = tex->layout;
	frame->copies[frame->copy_count].width = (uint32_t)img->width;
	frame->copies[frame->copy_count].height = (uint32_t)img->height;
	frame->copies[frame->copy_count].serial = tex->update_serial;
	frame->copy_count++;

	/* Aligns the next staging write to 4 bytes for transfer copies. */
	frame->staging_used += (bytes + 3U) & ~((VkDeviceSize)3U);
	tex->uploaded_serial = tex->update_serial;
	tex->upload_frame_serial = ctx->frame_serial;

	return 0;
}

/* Allocates a device-local VkImage, memory, and image view for tex. */
static int
create_texture_image(
	struct vkrender_ctx *ctx,
	struct vk_texture *tex,
	VkFormat format,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo image_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	VkImageViewCreateInfo view_info;
	uint32_t mem_index;
	VkResult result;
	int error;

	memset(&image_info, 0, sizeof(image_info));
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	image_info.format = format;
	image_info.extent.width = width;
	image_info.extent.height = height;
	image_info.extent.depth = 1U;
	image_info.mipLevels = 1U;
	image_info.arrayLayers = 1U;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(ctx->device, &image_info, NULL, &tex->image);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetImageMemoryRequirements(ctx->device, tex->image, &req);
	error = vkrender_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem_index);
	if (error != 0)
		error = vkrender_find_memory_type(req.memoryTypeBits, 0U, &mem_index);
	if (error != 0) {
		vkDestroyImage(ctx->device, tex->image, NULL);
		tex->image = VK_NULL_HANDLE;
		return error;
	}

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_index;
	result = vkAllocateMemory(ctx->device, &alloc, NULL, &tex->mem);
	if (result != VK_SUCCESS) {
		vkDestroyImage(ctx->device, tex->image, NULL);
		tex->image = VK_NULL_HANDLE;
		return EIO;
	}

	result = vkBindImageMemory(ctx->device, tex->image, tex->mem, 0U);
	if (result != VK_SUCCESS) {
		vkDestroyImage(ctx->device, tex->image, NULL);
		vkFreeMemory(ctx->device, tex->mem, NULL);
		tex->image = VK_NULL_HANDLE;
		tex->mem = VK_NULL_HANDLE;
		return EIO;
	}

	memset(&view_info, 0, sizeof(view_info));
	view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_info.image = tex->image;
	view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_info.format = format;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.subresourceRange.levelCount = 1U;
	view_info.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(ctx->device, &view_info, NULL, &tex->view);
	if (result != VK_SUCCESS) {
		vkDestroyImage(ctx->device, tex->image, NULL);
		vkFreeMemory(ctx->device, tex->mem, NULL);
		tex->image = VK_NULL_HANDLE;
		tex->mem = VK_NULL_HANDLE;
		return EIO;
	}

	tex->layout = VK_IMAGE_LAYOUT_UNDEFINED;
	tex->width = width;
	tex->height = height;
	tex->format = format;
	tex->context_id = ctx->context_id;
	draw_state.stats.image_create_count++;

	return 0;
}

/* Inserts tex at the head of the live texture list. */
static void
link_texture(
	struct vk_texture *tex)
{
	tex->prev = NULL;
	tex->next = draw_state.textures_head;
	if (draw_state.textures_head != NULL)
		draw_state.textures_head->prev = tex;
	draw_state.textures_head = tex;
}

/* Removes tex from the live texture list. */
static void
unlink_texture(
	struct vk_texture *tex)
{
	if (tex->prev != NULL) {
		tex->prev->next = tex->next;
	} else {
		draw_state.textures_head = tex->next;
	}
	if (tex->next != NULL)
		tex->next->prev = tex->prev;
	tex->prev = NULL;
	tex->next = NULL;
}

/* Queues one textured quad draw (6 vertices) from four arbitrary corner UVs. */
static void
emit_quad_corners(
	uint32_t kind,
	struct hal_image *img1,
	struct hal_image *img2,
	const float x[4],
	const float y[4],
	const float u1[4],
	const float v1[4],
	const float u2[4],
	const float v2[4],
	int alpha)
{
	struct vkrender_ctx *ctx;
	struct vkdraw_frame *frame;
	struct vk_texture *tex1;
	struct vk_texture *tex2;
	struct vkdraw_cmd *grown_draws;
	struct vkdraw_vertex *grown_verts;
	struct vkdraw_vertex *v;
	VkDescriptorSet set;
	VkDescriptorImageInfo img_infos[2];
	VkWriteDescriptorSet writes[2];
	uint32_t new_cap;
	float hx;
	float hy;
	float weight;
	float nx[4];
	float ny[4];
	int i;

	ctx = vkrender_context();
	if (ctx->device == VK_NULL_HANDLE || ctx->in_frame == 0)
		return;
	if (ctx->screen_w <= 0 || ctx->screen_h <= 0 || img1 == NULL || img2 == NULL)
		return;

	frame = &draw_state.frames[ctx->frame_index];

	/* Caps draws per frame at VKDRAW_MAX_DRAWS, logging a warning once per frame. */
	if (frame->draw_count >= VKDRAW_MAX_DRAWS) {
		if (frame->limit_logged == 0) {
			frame->limit_logged = 1;
			hal_log_warn("Too many draws in a frame (limit %u); dropping the rest.",
				     VKDRAW_MAX_DRAWS);
		}
		return;
	}

	if (ensure_texture_ready(ctx, frame, img1) != 0)
		return;
	if (img2 != img1 && ensure_texture_ready(ctx, frame, img2) != 0)
		return;

	tex1 = (struct vk_texture *)img1->texture;
	tex2 = (struct vk_texture *)img2->texture;

	/* Grows the CPU draw and vertex arrays when full, doubling from VKDRAW_INIT_DRAWS. */
	if (frame->draw_count == frame->draw_cap) {
		new_cap = frame->draw_cap == 0U ? VKDRAW_INIT_DRAWS : frame->draw_cap * 2U;
		if (new_cap > VKDRAW_MAX_DRAWS)
			new_cap = VKDRAW_MAX_DRAWS;

		grown_draws = realloc(frame->draws, (size_t)new_cap * sizeof(*grown_draws));
		if (grown_draws == NULL)
			return;
		frame->draws = grown_draws;
		frame->draw_cap = new_cap;

		grown_verts = realloc(frame->cpu_verts,
				      (size_t)new_cap * VKDRAW_QUAD_VERTS * sizeof(*grown_verts));
		if (grown_verts == NULL)
			return;
		frame->cpu_verts = grown_verts;
		frame->vert_cap = new_cap * VKDRAW_QUAD_VERTS;
	}

	if (allocate_descriptor_set(ctx, frame, &set) != 0)
		return;

	/* Writes both bindings (binding 1 gets the same texture for 1-texture draws). */
	memset(img_infos, 0, sizeof(img_infos));
	img_infos[0].sampler = draw_state.sampler;
	img_infos[0].imageView = tex1->view;
	img_infos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	img_infos[1].sampler = draw_state.sampler;
	img_infos[1].imageView = tex2->view;
	img_infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	memset(writes, 0, sizeof(writes));
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].dstSet = set;
	writes[0].dstBinding = 0U;
	writes[0].descriptorCount = 1U;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[0].pImageInfo = &img_infos[0];
	writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[1].dstSet = set;
	writes[1].dstBinding = 1U;
	writes[1].descriptorCount = 1U;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[1].pImageInfo = &img_infos[1];
	vkUpdateDescriptorSets(ctx->device, 2U, writes, 0U, NULL);

	/* Converts screen pixels into Vulkan clip coordinates (Y points down). */
	hx = (float)ctx->screen_w * 0.5f;
	hy = (float)ctx->screen_h * 0.5f;
	for (i = 0; i < 4; i++) {
		nx[i] = x[i] / hx - 1.0f;
		ny[i] = y[i] / hy - 1.0f;
	}
	weight = (float)alpha / 255.0f;

	/* Emits two triangles covering (LT, RT, LB) and (RT, RB, LB). */
	v = &frame->cpu_verts[frame->vert_count];
	v[0].x = nx[0]; v[0].y = ny[0]; v[0].u1 = u1[0]; v[0].v1 = v1[0]; v[0].u2 = u2[0]; v[0].v2 = v2[0]; v[0].weight = weight;
	v[1].x = nx[1]; v[1].y = ny[1]; v[1].u1 = u1[1]; v[1].v1 = v1[1]; v[1].u2 = u2[1]; v[1].v2 = v2[1]; v[1].weight = weight;
	v[2].x = nx[2]; v[2].y = ny[2]; v[2].u1 = u1[2]; v[2].v1 = v1[2]; v[2].u2 = u2[2]; v[2].v2 = v2[2]; v[2].weight = weight;
	v[3].x = nx[1]; v[3].y = ny[1]; v[3].u1 = u1[1]; v[3].v1 = v1[1]; v[3].u2 = u2[1]; v[3].v2 = v2[1]; v[3].weight = weight;
	v[4].x = nx[3]; v[4].y = ny[3]; v[4].u1 = u1[3]; v[4].v1 = v1[3]; v[4].u2 = u2[3]; v[4].v2 = v2[3]; v[4].weight = weight;
	v[5].x = nx[2]; v[5].y = ny[2]; v[5].u1 = u1[2]; v[5].v1 = v1[2]; v[5].u2 = u2[2]; v[5].v2 = v2[2]; v[5].weight = weight;

	frame->draws[frame->draw_count].kind = kind;
	frame->draws[frame->draw_count].set = set;
	frame->draws[frame->draw_count].first_vertex = frame->vert_count;
	frame->draws[frame->draw_count].vertex_count = VKDRAW_QUAD_VERTS;
	frame->draws[frame->draw_count].tex1_id = tex1->texture_id;
	frame->draws[frame->draw_count].tex1_serial = tex1->update_serial;
	frame->draws[frame->draw_count].tex2_id = tex2->texture_id;
	frame->draws[frame->draw_count].tex2_serial = tex2->update_serial;
	frame->draw_count++;
	frame->vert_count += VKDRAW_QUAD_VERTS;

	tex1->drawn_frame_serial = ctx->frame_serial;
	tex1->last_use_serial = ctx->submit_serial + 1U;
	tex2->drawn_frame_serial = ctx->frame_serial;
	tex2->last_use_serial = ctx->submit_serial + 1U;
}

/* Queues one textured quad draw (6 vertices) from axis-aligned UV bounds. */
static void
emit_quad(
	uint32_t kind,
	struct hal_image *img1,
	struct hal_image *img2,
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	float u1_0,
	float v1_0,
	float u1_1,
	float v1_1,
	float u2_0,
	float v2_0,
	float u2_1,
	float v2_1,
	int alpha)
{
	float xs[4];
	float ys[4];
	float u1[4];
	float v1[4];
	float u2[4];
	float v2[4];

	/* Packs axis-aligned UV edges into LT, RT, LB, RB corners. */
	xs[0] = x1; ys[0] = y1;
	xs[1] = x2; ys[1] = y2;
	xs[2] = x3; ys[2] = y3;
	xs[3] = x4; ys[3] = y4;
	u1[0] = u1_0; v1[0] = v1_0;
	u1[1] = u1_1; v1[1] = v1_0;
	u1[2] = u1_0; v1[2] = v1_1;
	u1[3] = u1_1; v1[3] = v1_1;
	u2[0] = u2_0; v2[0] = v2_0;
	u2[1] = u2_1; v2[1] = v2_0;
	u2[2] = u2_0; v2[2] = v2_1;
	u2[3] = u2_1; v2[3] = v2_1;

	emit_quad_corners(kind, img1, img2, xs, ys, u1, v1, u2, v2, alpha);
}

/* Renders an axis-aligned 2D quad with the selected single-texture pipeline kind. */
static void
render_2d(
	uint32_t kind,
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	float u0;
	float v0;
	float u1;
	float v1;
	float sw;
	float sh;

	/* Refuses null or empty images. */
	if (src_image == NULL || src_image->width <= 0 || src_image->height <= 0)
		return;

	/* Expands -1 dimensions to the full source image, matching glrender.c. */
	if (dst_width == -1)
		dst_width = src_image->width;
	if (dst_height == -1)
		dst_height = src_image->height;
	if (src_width == -1)
		src_width = src_image->width;
	if (src_height == -1)
		src_height = src_image->height;

	/* Skips fully transparent or empty rectangles. */
	alpha = clamp_alpha(alpha);
	if (alpha == 0 || dst_width <= 0 || dst_height <= 0 || src_width <= 0 || src_height <= 0)
		return;

	sw = (float)src_image->width;
	sh = (float)src_image->height;
	u0 = (float)src_left / sw;
	v0 = (float)src_top / sh;
	u1 = (float)(src_left + src_width) / sw;
	v1 = (float)(src_top + src_height) / sh;

	emit_quad(kind,
		  src_image,
		  src_image,
		  (float)dst_left,
		  (float)dst_top,
		  (float)(dst_left + dst_width),
		  (float)dst_top,
		  (float)dst_left,
		  (float)(dst_top + dst_height),
		  (float)(dst_left + dst_width),
		  (float)(dst_top + dst_height),
		  u0, v0, u1, v1,
		  0.0f, 0.0f, 0.0f, 0.0f,
		  alpha);
}

/* Renders a four-corner 3D quad with the selected single-texture pipeline kind. */
static void
render_3d(
	uint32_t kind,
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	float u0;
	float v0;
	float u1;
	float v1;
	float sw;
	float sh;

	/* Refuses null, empty, or out-of-range quads. */
	if (src_image == NULL || src_image->width <= 0 || src_image->height <= 0)
		return;
	if (!coords_valid(x1, y1, x2, y2, x3, y3, x4, y4))
		return;

	/* Expands -1 dimensions to the full source image. */
	if (src_width == -1)
		src_width = src_image->width;
	if (src_height == -1)
		src_height = src_image->height;

	/* Skips fully transparent or empty source rectangles. */
	alpha = clamp_alpha(alpha);
	if (alpha == 0 || src_width <= 0 || src_height <= 0)
		return;

	sw = (float)src_image->width;
	sh = (float)src_image->height;
	u0 = (float)src_left / sw;
	v0 = (float)src_top / sh;
	u1 = (float)(src_left + src_width) / sw;
	v1 = (float)(src_top + src_height) / sh;

	emit_quad(kind,
		  src_image,
		  src_image,
		  x1, y1, x2, y2, x3, y3, x4, y4,
		  u0, v0, u1, v1,
		  0.0f, 0.0f, 0.0f, 0.0f,
		  alpha);
}

/* Renders a rule or melt transition over the overlap of screen, source, and rule images. */
static void
render_transition(
	uint32_t kind,
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int value)
{
	struct vkrender_ctx *ctx;
	int w;
	int h;

	ctx = vkrender_context();

	/* Refuses null images, empty images, or empty screen dimensions. */
	if (src_image == NULL ||
	    rule_image == NULL ||
	    src_image->width <= 0 ||
	    src_image->height <= 0 ||
	    rule_image->width <= 0 ||
	    rule_image->height <= 0)
		return;
	if (ctx->screen_w <= 0 || ctx->screen_h <= 0)
		return;

	/* Draws only inside the top-left-aligned intersection, matching drawimage.h. */
	value = clamp_alpha(value);
	w = ctx->screen_w;
	if (src_image->width < w)
		w = src_image->width;
	if (rule_image->width < w)
		w = rule_image->width;

	h = ctx->screen_h;
	if (src_image->height < h)
		h = src_image->height;
	if (rule_image->height < h)
		h = rule_image->height;

	if (w <= 0 || h <= 0)
		return;

	/* Keeps 1:1 texel scale on both src_image and rule_image. */
	emit_quad(kind,
		  src_image,
		  rule_image,
		  0.0f,
		  0.0f,
		  (float)w,
		  0.0f,
		  0.0f,
		  (float)h,
		  (float)w,
		  (float)h,
		  0.0f,
		  0.0f,
		  (float)w / (float)src_image->width,
		  (float)h / (float)src_image->height,
		  0.0f,
		  0.0f,
		  (float)w / (float)rule_image->width,
		  (float)h / (float)rule_image->height,
		  value);
}

/* Maps screen point (px, py) back into [0, 1] UV coordinates of the quad (p1, p2, p3). */
static void
compute_affine_uv(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float px,
	float py,
	float *out_u,
	float *out_v)
{
	float dx1;
	float dy1;
	float dx2;
	float dy2;
	float det;
	float rx;
	float ry;

	dx1 = x2 - x1;
	dy1 = y2 - y1;
	dx2 = x3 - x1;
	dy2 = y3 - y1;
	det = dx1 * dy2 - dy1 * dx2;

	/* Leaves degenerate quads outside [0, 1] so cross.frag treats them as transparent. */
	if (det > -1e-9f && det < 1e-9f) {
		*out_u = -1.0f;
		*out_v = -1.0f;
		return;
	}

	rx = px - x1;
	ry = py - y1;
	*out_u = (dy2 * rx - dx2 * ry) / det;
	*out_v = (-dy1 * rx + dx1 * ry) / det;
}

/* Clamps an alpha or threshold argument into [0, 255]. */
static int
clamp_alpha(
	int alpha)
{
	if (alpha < 0)
		return 0;
	if (alpha > 255)
		return 255;

	return alpha;
}

/* Returns non-zero if all four corners are finite and within [-100000, 100000]. */
static int
coords_valid(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4)
{
	if (!(x1 >= -100000.0f && x1 <= 100000.0f && y1 >= -100000.0f && y1 <= 100000.0f &&
	      x2 >= -100000.0f && x2 <= 100000.0f && y2 >= -100000.0f && y2 <= 100000.0f &&
	      x3 >= -100000.0f && x3 <= 100000.0f && y3 >= -100000.0f && y3 <= 100000.0f &&
	      x4 >= -100000.0f && x4 <= 100000.0f && y4 >= -100000.0f && y4 <= 100000.0f))
		return 0;

	return 1;
}

/* Resolves the VkFormat for StratoHAL's compile-time pixel byte order and host endianness. */
static VkFormat
current_pixel_format(void)
{
	uint16_t endian_probe;
	int order_rgba;
	int big_endian;

	endian_probe = 1U;
	order_rgba = (hal_make_pixel(0U, 255U, 0U, 0U) == 255U) ? 1 : 0;
	big_endian = (*((const uint8_t *)&endian_probe) == 0U) ? 1 : 0;

	return vkrender_choose_texture_format(order_rgba, big_endian);
}
