/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorded operations of images, render passes, draws and queries.
 *
 * vk-command.c decodes a command buffer's operations and hands those of
 * this file to drv_xe_gfx_command_graphics().  Every transfer of an image
 * -- a copy between a buffer and an image, between two images, a scaled
 * blit, a clear -- is made of GPU rectangles (vk-blit.c) over the surfaces
 * of the levels and slices it names: a colour image is linear rows, or in
 * Tile4 when it has one level and one layer and no shader stores to it, a
 * depth or stencil plane is in Tile4, a multisampled image in Tile64, and
 * the surface state says which, so no operation here walks a tiled layout
 * on the CPU.
 *
 * A multisampled colour image is filled on every sample at once, copied
 * sample by sample, and resolved (vkCmdResolveImage, a subpass's resolve
 * attachments) by the mean of each pixel's samples, or an integer format's
 * sample 0; the sampler reads the samples.  A multisampled depth or
 * stencil plane interleaves its samples in a Tile64 plane of one sample,
 * so a fill or a copy draws into that larger plane, and its resolve reads
 * sample 0 through the sampler.  A draw goes to vk-draw.c, once for each
 * view of a multiview subpass; a query command to vk-query.c.
 */

#include "vk-command.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-query.h"
#include "vk-session.h"
#include "vk-surface.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The planes of an image an aspect mask names: the colour or depth texels, and the separate stencil plane. */
#define XE_VK_IMAGE_PLANE_MAIN		1U
#define XE_VK_IMAGE_PLANE_STENCIL	2U

/*
 * The widest and tallest window of an interleaved plane a rectangle draws
 * through: what a surface state names, a whole number of tiles either way.
 */
#define XE_VK_PLANE_WINDOW		16384U

/* The bytes of one Tile64 tile, from one tile of a row to the next. */
#define XE_VK_TILE64_BYTES		65536U

static int xe_image_surface(const struct xe_gfx_image *image, uint32_t level, uint32_t slice, struct xe_gfx_surface *surface);
static uint32_t xe_image_planes(const struct xe_gfx_image *image, uint32_t aspects);
static int xe_image_plane_surface(const struct xe_gfx_image *image, uint32_t plane, uint32_t level, uint32_t slice, struct xe_gfx_surface *surface);
static int xe_nv12_plane_surface(const struct xe_gfx_image *image, const VkImageSubresourceLayers *subresource, struct xe_gfx_surface *surface);
static int xe_execute_nv12_copy(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_attachment_surface(const struct xe_gfx_view *view, struct xe_gfx_surface *surface);
static int xe_clear_stencil(struct xe_vk_session *session, const struct xe_gfx_view *view, const struct xe_gfx_rect *area, uint32_t value);
static uint32_t xe_unorm8_float_bits(uint32_t value);
static void xe_depth_words_surface(const struct xe_gfx_image *image, struct xe_gfx_surface *surface);
static int xe_execute_clear(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_clear_layer(struct xe_vk_session *session, const struct xe_gfx_op *op, uint32_t index, const struct xe_gfx_view *view);
static int xe_execute_clear_attachment(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_clear_rect(struct xe_vk_session *session, const struct xe_gfx_op *op, const struct xe_gfx_view *view);
static int xe_execute_buffer_image_copy(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_clear_image(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_image_copy(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_image_copy_plane(struct xe_vk_session *session, const struct xe_gfx_op *op, uint32_t plane);
static int xe_blit_order(int32_t *first, int32_t *second, int mirror);
static int xe_execute_image_blit(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_image_blit_plane(struct xe_vk_session *session, const struct xe_gfx_op *op, uint32_t plane, const struct xe_gfx_rect *src_rect, const struct xe_gfx_rect *dst_rect, int linear);
static int xe_image_blit_depth(struct xe_vk_session *session, const struct xe_gfx_op *op, uint32_t plane, const struct xe_gfx_rect *src_rect, const struct xe_gfx_rect *dst_rect, int linear);
static int xe_draw_refusal_skipped(int error);
static int xe_execute_image_resolve(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_resolve_samples(struct xe_vk_session *session, const struct xe_gfx_image *src, const struct xe_gfx_surface *src_surface, const struct xe_gfx_surface *dst_surface, const struct xe_gfx_rect *src_rect, const struct xe_gfx_rect *dst_rect);
static int xe_execute_color_resolve(struct xe_vk_session *session, const struct xe_gfx_draw_state *state);
static int xe_execute_depth_resolve(struct xe_vk_session *session, const struct xe_gfx_draw_state *state);
static int xe_format_integer(uint32_t format);
static int xe_fill_samples(struct xe_vk_session *session, const struct xe_gfx_image *image, const struct xe_gfx_surface *surface, const struct xe_gfx_rect *rect, const uint32_t words[4]);
static int xe_plane_interleaved(const struct xe_gfx_surface *surface);
static void xe_interleaved_surface(const struct xe_gfx_image *image, struct xe_gfx_surface *surface, struct xe_gfx_rect *rect);
static int xe_execute_draw(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_draw_indirect(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_clear_depth_image(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_views(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_view_op(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static void xe_view_framebuffer(const struct xe_gfx_framebuffer *framebuffer, uint32_t view, struct xe_gfx_framebuffer *copy, struct xe_gfx_view *views);
static int xe_execute_query_views(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static uint32_t xe_view_count(uint32_t view_mask);
static int xe_interleaved_rect(struct xe_vk_session *session, const struct xe_gfx_surface *dst, const struct xe_gfx_rect *dst_rect, const struct xe_gfx_surface *src, const struct xe_gfx_rect *src_rect, const uint32_t words[4]);
static int xe_plane_window(const struct xe_gfx_surface *plane, uint32_t x, uint32_t y, struct xe_gfx_surface *window, uint32_t *left, uint32_t *top);

/*
 * Runs one recorded operation of an image, a render pass, a draw or a
 * query: appends its work to the submission's batch, or runs it.
 *
 * A draw the executor refuses on its own (EINVAL or ENOTSUP before any
 * batch went to the GPU) is left out and the command buffer goes on.
 * Returns the operation's error, or EINVAL for an operation of another
 * kind.
 */
int
drv_xe_gfx_command_graphics(
	struct xe_vk_session *session,
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	int error;

	/* Runs the operation by its kind. */
	switch (op->kind) {
	case XE_GFX_OP_COPY_BUFFER_TO_IMAGE:
	case XE_GFX_OP_COPY_IMAGE_TO_BUFFER:
		error = xe_execute_buffer_image_copy(session, op);
		break;
	case XE_GFX_OP_BEGIN_PASS:
		/* Starts the pass, then clears the attachments that load with a clear. */
		state->pass = op->u.begin.pass;
		state->framebuffer = op->u.begin.framebuffer;
		state->area = op->u.begin.area;
		error = xe_execute_clear(session, op);
		break;
	case XE_GFX_OP_COPY_IMAGE:
		error = xe_execute_image_copy(session, op);
		break;
	case XE_GFX_OP_BLIT_IMAGE:
		error = xe_execute_image_blit(session, op);
		break;
	case XE_GFX_OP_RESOLVE_IMAGE:
		error = xe_execute_image_resolve(session, op);
		break;
	case XE_GFX_OP_CLEAR_IMAGE:
		error = xe_execute_clear_image(session, op);
		break;
	case XE_GFX_OP_END_PASS:
		/* Ends the pass: resolves its attachments, and flushes what it wrote before anything reads it. */
		error = xe_execute_color_resolve(session, state);
		if (error == 0)
			error = xe_execute_depth_resolve(session, state);
		if (error == 0 && session->gfx != NULL)
			drv_xe_gfx_pass_barrier(session->gfx);
		state->pass = NULL;
		state->framebuffer = NULL;
		break;
	case XE_GFX_OP_CLEAR_ATTACHMENT:
		error = xe_execute_views(session, state, op);
		break;
	case XE_GFX_OP_DRAW:
	case XE_GFX_OP_DRAW_INDEXED:
	case XE_GFX_OP_DRAW_INDIRECT:
		/* Draws once for each view; a draw refused on its own is left out. */
		error = xe_execute_views(session, state, op);
		error = xe_draw_refusal_skipped(error);
		break;
	case XE_GFX_OP_QUERY_BEGIN:
	case XE_GFX_OP_QUERY_RESET:
	case XE_GFX_OP_WRITE_TIMESTAMP:
		error = drv_xe_gfx_query_execute(session, op);
		break;
	case XE_GFX_OP_QUERY_END:
		/* Ends the query, and the queries of the other views of a multiview subpass. */
		error = drv_xe_gfx_query_execute(session, op);
		if (error == 0)
			error = xe_execute_query_views(session, state, op);
		break;
	case XE_GFX_OP_COPY_QUERY_RESULTS:
		error = drv_xe_gfx_query_copy(session, op);
		break;
	case XE_GFX_OP_CLEAR_DEPTH_IMAGE:
		error = xe_execute_clear_depth_image(session, op);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports why the operation failed. */
	if (error != 0)
		return error;

	/* Succeeded: the operation is recorded, or has run. */
	return 0;
}

/*
 * Describes one mip level of one slice of an image (an array layer, or a
 * depth of a 3D image) as the surface it is (linear rows or Tile4), in its
 * own format; EINVAL for a level or a slice the image does not have or an
 * image with no storage, with the level and the slice named in the log.
 */
static int
xe_image_surface(
	const struct xe_gfx_image *image,
	uint32_t level,
	uint32_t slice,
	struct xe_gfx_surface *surface)
{
	int error;

	/* Takes the level's address in the slice, its extent, the pitch and the format. */
	error = drv_xe_gfx_image_slice(image, level, slice, surface);
	if (error != 0) {
		kern_logf("xe: vk: level %u slice %u of a %ux%u image of %u levels and %u slices cannot be used: %d\n",
			  level,
			  slice,
			  image->width,
			  image->height,
			  image->levels,
			  drv_xe_gfx_image_slices(image, 0U),
			  error);
		return error;
	}

	/* Succeeded: the surface describes the level. */
	return 0;
}

/*
 * The planes of an image that an aspect mask names: XE_VK_IMAGE_PLANE_MAIN
 * for the colour or depth texels, XE_VK_IMAGE_PLANE_STENCIL for the
 * separate stencil plane.  An image without stencil has only the main
 * plane, whatever the mask; a stencil-only image only the stencil plane.
 */
static uint32_t
xe_image_planes(
	const struct xe_gfx_image *image,
	uint32_t aspects)
{
	uint32_t planes;

	/* An image without stencil is its main plane. */
	if (image->stencil == 0U)
		return XE_VK_IMAGE_PLANE_MAIN;

	/* A stencil-only image is its stencil plane. */
	if (image->format == VK_FORMAT_S8_UINT)
		return XE_VK_IMAGE_PLANE_STENCIL;

	/* The depth aspect (or no aspect at all) names the depth plane. */
	planes = 0U;
	if ((aspects & ~(uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT) != 0U)
		planes |= XE_VK_IMAGE_PLANE_MAIN;
	if (aspects == 0U)
		planes |= XE_VK_IMAGE_PLANE_MAIN;

	/* The stencil aspect names the stencil plane. */
	if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U)
		planes |= XE_VK_IMAGE_PLANE_STENCIL;

	/* Succeeded: the planes the mask names. */
	return planes;
}

/*
 * Describes one slice of one plane of an image as a surface: the main
 * plane as xe_image_surface() does, the stencil plane as its Tile4
 * bytes (VK_FORMAT_S8_UINT, which the surface state names a Tile4
 * R8_UNORM), or the Tile64 bytes of a multisampled image's samples.  The
 * stencil plane has one level; EINVAL for another level, a slice the image
 * does not have or an image with no storage.
 */
static int
xe_image_plane_surface(
	const struct xe_gfx_image *image,
	uint32_t plane,
	uint32_t level,
	uint32_t slice,
	struct xe_gfx_surface *surface)
{
	uint64_t offset;
	int error;

	/* The main plane is the image as it is laid out. */
	if (plane != XE_VK_IMAGE_PLANE_STENCIL) {
		error = xe_image_surface(image, level, slice, surface);
		if (error != 0)
			return error;

		/* Succeeded: the surface describes the main plane's level. */
		return 0;
	}

	/* Refuses a stencil plane the image does not have, and a level or slice outside it. */
	if (image->stencil == 0U || level != 0U)
		return EINVAL;
	if (slice >= drv_xe_gfx_image_slices(image, 0U))
		return EINVAL;

	/* The slice's rows of the stencil plane, which follows the depth plane. */
	offset = image->offset + image->stencil_offset + (uint64_t)slice * image->stencil_pitch * image->stencil_slice_rows;
	surface->va = drv_xe_gfx_memory_va(image->memory, offset);
	surface->width = image->width;
	surface->height = image->height;
	surface->pitch = image->stencil_pitch;
	surface->format = VK_FORMAT_S8_UINT;
	surface->tiled = XE_GFX_SURFACE_TILE4;
	surface->samples = 1U;
	surface->gen = image->gen;
	surface->memory = image->memory;
	if (image->samples > 1U) {
		surface->tiled = XE_GFX_SURFACE_TILE64;
		surface->samples = image->samples;
	}

	/* Refuses an image that is not bound to storage. */
	if (surface->va == 0U)
		return EINVAL;

	/* Succeeded: the surface describes the stencil plane's slice. */
	return 0;
}

/*
 * Describes one plane of an NV12 picture as a surface: the Y plane
 * (VK_IMAGE_ASPECT_PLANE_0_BIT) as one-byte R8_UNORM texels from the
 * picture's start, the CbCr plane (VK_IMAGE_ASPECT_PLANE_1_BIT) as two-byte
 * R8G8_UNORM texels chroma_offset bytes in, half the extent rounded up.
 * Both lie at the picture's pitch, in Tile4 for an optimal picture and in
 * linear rows for a linear one.  EINVAL for another aspect, a level or
 * layer the picture does not have, or a picture that is not bound to
 * storage.
 */
static int
xe_nv12_plane_surface(
	const struct xe_gfx_image *image,
	const VkImageSubresourceLayers *subresource,
	struct xe_gfx_surface *surface)
{
	uint64_t offset;

	/* A picture has one level and one layer. */
	if (subresource->mipLevel != 0U || subresource->baseArrayLayer != 0U)
		return EINVAL;
	if (subresource->layerCount != 1U)
		return EINVAL;

	/* The plane the aspect names: its start, extent and texel format. */
	if (subresource->aspectMask == VK_IMAGE_ASPECT_PLANE_0_BIT) {
		offset = image->offset;
		surface->width = image->width;
		surface->height = image->height;
		surface->format = VK_FORMAT_R8_UNORM;
	} else if (subresource->aspectMask == VK_IMAGE_ASPECT_PLANE_1_BIT) {
		offset = image->offset + image->chroma_offset;
		surface->width = (image->width + 1U) / 2U;
		surface->height = (image->height + 1U) / 2U;
		surface->format = VK_FORMAT_R8G8_UNORM;
	} else {
		/* The colour aspect and any other are not a plane. */
		return EINVAL;
	}

	/* The plane lies at the picture's pitch, in the picture's layout. */
	surface->va = drv_xe_gfx_memory_va(image->memory, offset);
	surface->pitch = image->pitch;
	surface->tiled = XE_GFX_SURFACE_TILE4;
	if (image->linear != 0U)
		surface->tiled = XE_GFX_SURFACE_LINEAR;
	surface->samples = 1U;
	surface->gen = image->gen;
	surface->memory = image->memory;

	/* Refuses a picture that is not bound to storage. */
	if (surface->va == 0U)
		return EINVAL;

	/* Succeeded: the surface describes the plane. */
	return 0;
}

/*
 * Describes the image of a render pass attachment: the level and the layer
 * its view starts at, in the format the view reads the texels as (a clear
 * of an SRGB view of an UNORM image encodes as the draw does).
 * A clear of several layers describes each layer through a view of that one
 * layer.
 */
static int
xe_attachment_surface(
	const struct xe_gfx_view *view,
	struct xe_gfx_surface *surface)
{
	int error;

	/* Describes the view's first level of its first layer. */
	error = xe_image_surface(view->image, view->base_level, view->base_layer, surface);
	if (error != 0)
		return error;

	/* Succeeded: the surface describes the attachment, in the view's format. */
	surface->format = drv_xe_gfx_view_format(view);
	return 0;
}

/*
 * Fills a rectangle of the stencil plane of a view's layer with a stencil
 * value: the plane's bytes as Tile4 R8_UNORM (VK_FORMAT_S8_UINT in the
 * surface), the value as value / 255, which the target stores exactly.
 * The rectangle is clipped to the image; an empty one fills nothing.
 */
static int
xe_clear_stencil(
	struct xe_vk_session *session,
	const struct xe_gfx_view *view,
	const struct xe_gfx_rect *area,
	uint32_t value)
{
	const struct xe_gfx_image *image;
	struct xe_gfx_surface surface;
	struct xe_gfx_rect rect;
	uint32_t words[4];
	int64_t right;
	int64_t bottom;
	int error;

	/* The stencil plane of the view's layer. */
	image = view->image;
	kern_memset(&surface, 0, sizeof(surface));
	error = xe_image_plane_surface(image, XE_VK_IMAGE_PLANE_STENCIL, 0U, view->base_layer, &surface);
	if (error != 0)
		return error;

	/* The rectangle, clipped to the plane. */
	rect = *area;
	right = (int64_t)rect.x + rect.w;
	bottom = (int64_t)rect.y + rect.h;
	if (rect.x < 0)
		rect.x = 0;
	if (rect.y < 0)
		rect.y = 0;
	if (right > (int64_t)surface.width)
		right = surface.width;
	if (bottom > (int64_t)surface.height)
		bottom = surface.height;
	if (right <= rect.x || bottom <= rect.y)
		return 0;
	rect.w = (uint32_t)(right - rect.x);
	rect.h = (uint32_t)(bottom - rect.y);

	/* The value's normalized form. */
	kern_memset(words, 0, sizeof(words));
	words[0] = xe_unorm8_float_bits(value & 0xffU);

	/* Fills the rectangle, on every sample. */
	error = xe_fill_samples(session, image, &surface, &rect, words);
	return error;
}

/*
 * Returns the float bits of value * 257 / 65536, within a 65536th of
 * value / 255: the float an 8-bit unorm target rounds back to `value`.
 * Integer arithmetic only.
 */
static uint32_t
xe_unorm8_float_bits(
	uint32_t value)
{
	uint32_t number;
	uint32_t top;

	/* Zero is all zero bits. */
	number = value * 257U;
	if (number == 0U)
		return 0U;

	/* The highest set bit of the number, 0 to 15. */
	top = 15U;
	while ((number & (1U << top)) == 0U)
		top--;

	/* The exponent of 2^(top - 16) and the mantissa below the leading one. */
	return ((127U + top - 16U) << 23) | ((number << (23U - top)) & 0x7fffffU);
}

/*
 * Turns the surface of a D32 image's slice into the R32_FLOAT view of the
 * slice's bytes, padding rows included: a whole-slice clear writes the same
 * float everywhere, so the Tile4 layout does not matter.  The slice is the
 * image's slice rows, or all its rows for an image of one slice.  A D16
 * image is not cleared this way: its word of two values (1.0 is
 * 0xffffffff) is a NaN as a float, which the fill does not carry as it is;
 * it is drawn into as the Tile4 R16_UNORM target instead.  Nor is a
 * multisampled image, whose slice may be wider than a surface state names
 * (its interleaved plane is filled instead).
 */
static void
xe_depth_words_surface(
	const struct xe_gfx_image *image,
	struct xe_gfx_surface *surface)
{
	/* Every word of the slice (of the depth plane, before a stencil plane), the surface's address kept. */
	surface->format = VK_FORMAT_R32_SFLOAT;
	surface->tiled = XE_GFX_SURFACE_LINEAR;
	surface->samples = 1U;
	surface->width = image->pitch / 4U;
	surface->height = image->slice_rows;
	if (surface->height == 0U && image->stencil != 0U)
		surface->height = (uint32_t)(image->stencil_offset / image->pitch);
	if (surface->height == 0U)
		surface->height = (uint32_t)(image->bytes / image->pitch);
}

/*
 * Runs the clears of a render pass's begin (loadOp CLEAR), one GPU fill for
 * each attachment.
 *
 * A D32 clear of one sample writes the depth value through an R32_FLOAT
 * view of the attachment's slice (xe_depth_words_surface()): every word
 * gets the same value, so the depth buffer's tiling does not matter.  A
 * D16 clear draws the depth into the Tile4 R16_UNORM surface of the
 * attachment, and a multisampled depth clear into its interleaved plane.
 * A stencil plane that loads with a clear is filled with the value.
 * XXX: the whole attachment is cleared, not the render area.
 */
static int
xe_execute_clear(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_framebuffer *framebuffer;
	struct xe_gfx_pass *pass;
	struct xe_gfx_view layer_view;
	uint32_t index;
	uint32_t layers;
	uint32_t view_layers;
	uint32_t layer;
	int error;

	/* A begin without a pass or a framebuffer clears nothing. */
	pass = op->u.begin.pass;
	framebuffer = op->u.begin.framebuffer;
	if (pass == NULL || framebuffer == NULL)
		return 0;

	/* Fills every attachment that loads with a clear, on every layer of the framebuffer. */
	for (index = 0U; index < pass->attachment_count && index < framebuffer->view_count; index++) {
		/* Skips an attachment the begin gave no clear value, or the framebuffer no view. */
		if (index >= op->u.begin.clear_count || framebuffer->views[index] == NULL)
			continue;

		/* The layers the begin clears: the framebuffer's, within the view's (zero reads as one). */
		layers = framebuffer->layers;
		if (layers == 0U)
			layers = 1U;
		view_layers = framebuffer->views[index]->layer_count;
		if (view_layers == 0U)
			view_layers = 1U;
		if (layers > view_layers)
			layers = view_layers;

		/*
		 * Clears each layer through a view of that one layer: the layers
		 * of the framebuffer, or of a multiview pass the layer of each
		 * view the subpass renders.
		 */
		if (pass->view_mask != 0U)
			layers = view_layers;
		for (layer = 0U; layer < layers; layer++) {
			/* A layer no view of a multiview pass renders keeps its contents. */
			if (pass->view_mask != 0U &&
			    (layer >= XE_GFX_MAX_VIEWS || (pass->view_mask & (1U << layer)) == 0U))
				continue;

			layer_view = *framebuffer->views[index];
			layer_view.base_layer += layer;
			layer_view.layer_count = 1U;
			error = xe_execute_clear_layer(session, op, index, &layer_view);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: every attachment that loads with a clear is cleared. */
	return 0;
}

/* Runs the clears of one attachment of a render pass's begin on one layer of its view. */
static int
xe_execute_clear_layer(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op,
	uint32_t index,
	const struct xe_gfx_view *view)
{
	struct xe_gfx_pass *pass;
	struct xe_gfx_image *image;
	struct xe_gfx_surface surface;
	struct xe_gfx_rect rect;
	uint32_t words[4];
	int error;

	/* A stencil plane that loads with a clear is filled with the stencil value. */
	pass = op->u.begin.pass;
	image = view->image;
	if (image->stencil != 0U && pass->attachments[index].stencil_load_op == VK_ATTACHMENT_LOAD_OP_CLEAR) {
		rect.x = 0;
		rect.y = 0;
		rect.w = image->width;
		rect.h = image->height;
		error = xe_clear_stencil(session, view, &rect, op->u.begin.clear_words[index][1]);
		if (error != 0)
			return error;
	}

	/* Skips an attachment whose colour or depth does not load with a clear, and a stencil-only one. */
	if (pass->attachments[index].load_op != VK_ATTACHMENT_LOAD_OP_CLEAR || image->format == VK_FORMAT_S8_UINT)
		return 0;

	/* Describes the attachment's image. */
	error = xe_attachment_surface(view, &surface);
	if (error != 0)
		return error;

	/*
	 * Takes the value: D32 of one sample through the R32_FLOAT view, any
	 * other depth as the target's colour, or the four colour words.
	 */
	kern_memset(words, 0, sizeof(words));
	if (op->u.begin.clear_is_depth[index] != 0U && image->samples <= 1U &&
	    (image->format == VK_FORMAT_D32_SFLOAT || image->format == VK_FORMAT_D32_SFLOAT_S8_UINT)) {
		xe_depth_words_surface(image, &surface);
		words[0] = drv_xe_gfx_depth_clear_word(image->format, op->u.begin.clear_words[index][0]);
	} else if (op->u.begin.clear_is_depth[index] != 0U) {
		words[0] = op->u.begin.clear_words[index][0];
	} else {
		kern_memcpy(words, op->u.begin.clear_words[index], sizeof(words));
	}

	/* Fills the whole surface, on every sample. */
	rect.x = 0;
	rect.y = 0;
	rect.w = surface.width;
	rect.h = surface.height;
	error = xe_fill_samples(session, image, &surface, &rect, words);
	if (error != 0)
		return error;

	/* Succeeded: the layer of the attachment is cleared. */
	return 0;
}

/*
 * Runs one vkCmdClearAttachments rectangle on the attachment of the pass in
 * progress.
 *
 * The rectangle is clipped to the attachment.  A D32 clear of the whole
 * attachment fills the R32_FLOAT view of the slice's bytes, as the pass
 * begin does; a smaller D32 rectangle and any D16 one are drawn into the
 * Tile4 depth surface.
 * XXX: the stencil value is not written.
 */
static int
xe_execute_clear_attachment(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_framebuffer *framebuffer;
	struct xe_gfx_view layer_view;
	uint32_t attachment;
	uint32_t layers;
	uint32_t layer;
	int error;

	/* A clear outside a pass is refused. */
	framebuffer = state->framebuffer;
	if (state->pass == NULL || framebuffer == NULL)
		return EINVAL;

	/* Finds the attachment the clear names; one the subpass does not use clears nothing. */
	attachment = drv_xe_gfx_pass_color(state->pass, op->u.clear_attachment.color_index);
	if (op->u.clear_attachment.is_depth != 0U)
		attachment = state->pass->depth_attachment;
	if (attachment >= framebuffer->view_count || framebuffer->views[attachment] == NULL)
		return 0;

	/* Clears each layer of the rectangle (a count of zero reads as one) through a view of that layer. */
	layers = op->u.clear_attachment.layer_count;
	if (layers == 0U)
		layers = 1U;
	for (layer = 0U; layer < layers; layer++) {
		layer_view = *framebuffer->views[attachment];
		layer_view.base_layer += op->u.clear_attachment.base_layer + layer;
		layer_view.layer_count = 1U;
		error = xe_execute_clear_rect(session, op, &layer_view);
		if (error != 0)
			return error;
	}

	/* Succeeded: every layer of the rectangle is cleared. */
	return 0;
}

/* Runs one vkCmdClearAttachments rectangle on one layer of the attachment's view. */
static int
xe_execute_clear_rect(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op,
	const struct xe_gfx_view *view)
{
	struct xe_gfx_image *image;
	struct xe_gfx_surface surface;
	struct xe_gfx_rect rect;
	uint32_t words[4];
	int64_t right;
	int64_t bottom;
	int error;

	/* A stencil clear fills the rectangle of the stencil plane. */
	image = view->image;
	rect = op->u.clear_attachment.rect;
	if (op->u.clear_attachment.is_depth != 0U &&
	    (op->u.clear_attachment.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U &&
	    image->stencil != 0U) {
		error = xe_clear_stencil(session, view, &rect, op->u.clear_attachment.words[1]);
		if (error != 0)
			return error;
	}

	/* A depth / stencil clear without the depth aspect (0 reads as depth), or of a stencil-only image, is done. */
	if (op->u.clear_attachment.is_depth != 0U &&
	    ((op->u.clear_attachment.aspects != 0U &&
	      (op->u.clear_attachment.aspects & VK_IMAGE_ASPECT_DEPTH_BIT) == 0U) ||
	     image->format == VK_FORMAT_S8_UINT))
		return 0;

	/* Describes the attachment's image. */
	error = xe_attachment_surface(view, &surface);
	if (error != 0)
		return error;
	kern_memcpy(words, op->u.clear_attachment.words, sizeof(words));

	/*
	 * A D32 rectangle covering an attachment of one sample fills the words
	 * of its whole slice, padding included, as the pass begin does; a
	 * smaller one, any D16 one and a multisampled one are drawn into the
	 * R32_FLOAT or R16_UNORM surface of the depth buffer (Tile4, or the
	 * interleaved Tile64 plane) with the depth as the colour.
	 */
	if (op->u.clear_attachment.is_depth != 0U && image->samples <= 1U &&
	    (image->format == VK_FORMAT_D32_SFLOAT || image->format == VK_FORMAT_D32_SFLOAT_S8_UINT) &&
	    rect.x <= 0 && rect.y <= 0 &&
	    (int64_t)rect.x + rect.w >= (int64_t)surface.width &&
	    (int64_t)rect.y + rect.h >= (int64_t)surface.height) {
		xe_depth_words_surface(image, &surface);
		words[0] = drv_xe_gfx_depth_clear_word(image->format, words[0]);
		rect.x = 0;
		rect.y = 0;
		rect.w = surface.width;
		rect.h = surface.height;
	}

	/* Clips the rectangle to the surface; an empty one clears nothing. */
	right = (int64_t)rect.x + rect.w;
	bottom = (int64_t)rect.y + rect.h;
	if (rect.x < 0)
		rect.x = 0;
	if (rect.y < 0)
		rect.y = 0;
	if (right > (int64_t)surface.width)
		right = surface.width;
	if (bottom > (int64_t)surface.height)
		bottom = surface.height;
	if (right <= rect.x || bottom <= rect.y)
		return 0;
	rect.w = (uint32_t)(right - rect.x);
	rect.h = (uint32_t)(bottom - rect.y);

	/* Fills the rectangle, on every sample. */
	error = xe_fill_samples(session, image, &surface, &rect, words);
	return error;
}

/*
 * Runs a vkCmdCopyBufferToImage or vkCmdCopyImageToBuffer region as one GPU
 * copy.
 *
 * The buffer region is a linear surface of the image's format with the
 * region's row length (a depth image's values as R32_FLOAT or R16_UNORM,
 * a stencil plane's bytes as R8_UNORM); the image side is the mip level of
 * the plane the region's aspect names.
 */
static int
xe_execute_buffer_image_copy(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const VkBufferImageCopy *region;
	struct xe_gfx_buffer *buffer;
	struct xe_gfx_image *image;
	struct xe_gfx_surface image_surface;
	struct xe_gfx_surface buffer_surface;
	struct xe_gfx_rect image_rect;
	struct xe_gfx_rect buffer_rect;
	uint64_t row_pixels;
	uint64_t image_rows;
	uint64_t needed;
	uint64_t row_bytes;
	uint64_t slice_bytes;
	uint64_t slice_va;
	uint32_t buffer_format;
	uint32_t texel_bytes;
	uint32_t first_slice;
	uint32_t slice_count;
	uint32_t slice;
	uint32_t row;
	uint32_t run_rows;
	uint32_t plane;
	int error;

	/* Refuses a copy whose buffer or image does not exist. */
	buffer = op->u.copy.buffer;
	image = op->u.copy.image;
	region = &op->u.copy.region;
	if (buffer == NULL || image == NULL)
		return EINVAL;

	/* The slices the region names: the layers, or a 3D image's depths. */
	first_slice = region->imageSubresource.baseArrayLayer;
	slice_count = region->imageSubresource.layerCount;
	if (image->type == VK_IMAGE_TYPE_3D) {
		first_slice = (uint32_t)region->imageOffset.z;
		slice_count = region->imageExtent.depth;
	}

	/* Refuses a region of no slice. */
	if (slice_count == 0U)
		return EINVAL;

	/* The plane the region's one aspect names: the stencil plane, or the colour or depth texels. */
	plane = xe_image_planes(image, region->imageSubresource.aspectMask);
	if (plane != XE_VK_IMAGE_PLANE_STENCIL)
		plane = XE_VK_IMAGE_PLANE_MAIN;

	/* Describes the level of the plane the region names, in its first slice. */
	texel_bytes = drv_xe_gfx_format_bytes(image->format);
	if (image->planar != 0U) {
		/* A plane of an NV12 picture, in the texels of the plane's own format. */
		error = xe_nv12_plane_surface(image, &region->imageSubresource, &image_surface);
		if (error != 0)
			return EINVAL;

		/* The plane's texel size is the buffer's, and the buffer starts on a whole texel of it. */
		texel_bytes = drv_xe_gfx_format_bytes(image_surface.format);
		if ((region->bufferOffset % texel_bytes) != 0U)
			return EINVAL;
	} else {
		/* The plane the region's aspect names, of an image that is not a picture. */
		error = xe_image_plane_surface(image, plane, region->imageSubresource.mipLevel, first_slice, &image_surface);
		if (error != 0)
			return EINVAL;
	}

	/*
	 * The buffer holds the image's texels in the image's format, a depth
	 * plane's R32_FLOAT or R16_UNORM values, or a stencil plane's bytes as
	 * R8_UNORM, which the copy moves between the linear buffer and the
	 * Tile4 or linear image.
	 */
	image_surface.format = drv_xe_gfx_copy_format(image_surface.format);
	buffer_format = image_surface.format;
	if (plane == XE_VK_IMAGE_PLANE_STENCIL) {
		buffer_format = VK_FORMAT_R8_UNORM;
		texel_bytes = 1U;
	} else if (image->format == VK_FORMAT_D32_SFLOAT || image->format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
		buffer_format = VK_FORMAT_R32_SFLOAT;
		texel_bytes = 4U;
	} else if (image->format == VK_FORMAT_D16_UNORM) {
		buffer_format = VK_FORMAT_R16_UNORM;
		texel_bytes = 2U;
	}

	/* A zero row length means rows as long as the region. */
	row_pixels = region->imageExtent.width;
	if (region->bufferRowLength != 0U)
		row_pixels = region->bufferRowLength;

	/* Refuses a region that is not non-empty rectangles, one a slice. */
	if (image->type != VK_IMAGE_TYPE_3D && region->imageExtent.depth != 1U)
		return EINVAL;
	if (region->imageExtent.width == 0U || region->imageExtent.height == 0U)
		return EINVAL;

	/* Refuses rows shorter than the region, and slices shorter than its rows. */
	if (row_pixels < region->imageExtent.width)
		return EINVAL;
	image_rows = region->imageExtent.height;
	if (region->bufferImageHeight != 0U)
		image_rows = region->bufferImageHeight;
	if (image_rows < region->imageExtent.height)
		return EINVAL;

	/* Refuses more rows, or more slices, than the buffer can hold. */
	row_bytes = row_pixels * texel_bytes;
	if (region->imageExtent.height - 1U > buffer->size / row_bytes)
		return EINVAL;
	if (slice_count > 1U && image_rows > buffer->size / row_bytes)
		return EINVAL;
	slice_bytes = image_rows * row_bytes;
	if (slice_count > 1U && slice_count - 1U > buffer->size / slice_bytes)
		return EINVAL;

	/* Refuses a region that runs past the end of the buffer. */
	needed = (uint64_t)(slice_count - 1U) * slice_bytes +
	    ((uint64_t)(region->imageExtent.height - 1U) * row_pixels + region->imageExtent.width) * texel_bytes;
	if (region->bufferOffset > buffer->size)
		return EINVAL;
	if (needed > buffer->size - region->bufferOffset)
		return EINVAL;

	/*
	 * The rows copied at once: all of them, or one where the surface's
	 * pitch cannot hold the row length (a surface of one row, which is
	 * never stepped by its pitch, is as long as its texels).
	 */
	run_rows = region->imageExtent.height;
	if (row_bytes > XE_GFX_SURFACE_PITCH_MAX) {
		run_rows = 1U;
		row_pixels = region->imageExtent.width;
	}

	/* Describes the buffer region as a linear surface of the image's format. */
	buffer_surface.va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + region->bufferOffset);
	buffer_surface.width = region->imageExtent.width;
	buffer_surface.height = run_rows;
	buffer_surface.pitch = (uint32_t)(row_pixels * texel_bytes);
	buffer_surface.format = buffer_format;
	buffer_surface.tiled = XE_GFX_SURFACE_LINEAR;
	buffer_surface.samples = 1U;
	buffer_surface.gen = NULL;
	buffer_surface.memory = buffer->memory;
	if (buffer_surface.va == 0U)
		return EINVAL;

	/* The whole buffer surface is the rows copied at once. */
	buffer_rect.x = 0;
	buffer_rect.y = 0;
	buffer_rect.w = region->imageExtent.width;
	buffer_rect.h = run_rows;

	/* The image rectangle is as many rows of the region at its offset. */
	image_rect.x = region->imageOffset.x;
	image_rect.y = region->imageOffset.y;
	image_rect.w = region->imageExtent.width;
	image_rect.h = run_rows;

	/* Copies each slice in the direction the operation names, the buffer a slice further each time. */
	slice_va = buffer_surface.va;
	for (slice = 0U; slice < slice_count; slice++) {
		/* Describes the slice, and moves the buffer to its rows. */
		if (slice != 0U) {
			error = xe_image_plane_surface(image, plane, region->imageSubresource.mipLevel, first_slice + slice, &image_surface);
			if (error != 0)
				return EINVAL;
			image_surface.format = drv_xe_gfx_copy_format(image_surface.format);
			slice_va += slice_bytes;
		}

		/* Copies the slice, the buffer and the image the rows copied further each time. */
		for (row = 0U; row < region->imageExtent.height; row += run_rows) {
			buffer_surface.va = slice_va + row * row_bytes;
			image_rect.y = region->imageOffset.y + (int32_t)row;
			if (op->kind == XE_GFX_OP_COPY_BUFFER_TO_IMAGE) {
				error = drv_xe_gfx_rect(session, &image_surface, &image_rect, &buffer_surface, &buffer_rect, NULL, 0);
			} else {
				error = drv_xe_gfx_rect(session, &buffer_surface, &buffer_rect, &image_surface, &image_rect, NULL, 0);
			}

			/* Reports why the copy failed. */
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the region is copied. */
	return 0;
}

/*
 * Runs one range of a vkCmdClearColorImage as one GPU fill of each level
 * and layer (every depth of a 3D image's level) it names;
 * VK_REMAINING_MIP_LEVELS and VK_REMAINING_ARRAY_LAYERS run to the last
 * one.
 */
static int
xe_execute_clear_image(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_image *image;
	struct xe_gfx_surface surface;
	struct xe_gfx_rect rect;
	uint32_t level;
	uint32_t level_count;
	uint32_t first_slice;
	uint32_t slice_count;
	uint32_t slices;
	uint32_t slice;
	uint32_t words[4];
	int error;

	/* Refuses a clear whose image does not exist. */
	image = op->u.clear_image.image;
	if (image == NULL)
		return EINVAL;

	/* Refuses a range that starts past the image's last level. */
	if (op->u.clear_image.base_level >= image->levels)
		return EINVAL;

	/* The remaining levels run to the last one; a range past the last level is refused. */
	level_count = op->u.clear_image.level_count;
	if (level_count == VK_REMAINING_MIP_LEVELS)
		level_count = image->levels - op->u.clear_image.base_level;
	if (level_count > image->levels - op->u.clear_image.base_level)
		return EINVAL;

	/* Fills every level of the range with the clear words. */
	for (level = op->u.clear_image.base_level; level < op->u.clear_image.base_level + level_count; level++) {
		/* The layers of the range, or every depth of a 3D image's level. */
		slices = drv_xe_gfx_image_slices(image, level);
		first_slice = op->u.clear_image.base_layer;
		slice_count = op->u.clear_image.layer_count;
		if (image->type == VK_IMAGE_TYPE_3D) {
			first_slice = 0U;
			slice_count = slices;
		}

		/* The remaining layers run to the last one. */
		if (slice_count == VK_REMAINING_ARRAY_LAYERS && first_slice < slices)
			slice_count = slices - first_slice;

		/* Fills each slice of the level. */
		for (slice = first_slice; slice < first_slice + slice_count; slice++) {
			/* Describes the level of the slice. */
			error = xe_image_surface(image, level, slice, &surface);
			if (error != 0)
				return EINVAL;

			/*
			 * A shared exponent image, which no render target writes,
			 * takes the clear colour packed into its word, filled as
			 * R32_UINT.
			 */
			if (image->format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) {
				surface.format = VK_FORMAT_R32_UINT;
				kern_memset(words, 0, sizeof(words));
				words[0] = drv_xe_gfx_rgb9e5(op->u.clear_image.words);
			} else {
				kern_memcpy(words, op->u.clear_image.words, sizeof(words));
			}

			/* Fills the whole level. */
			rect.x = 0;
			rect.y = 0;
			rect.w = surface.width;
			rect.h = surface.height;
			error = xe_fill_samples(session, image, &surface, &rect, words);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: every level of the range is cleared. */
	return 0;
}

/*
 * Runs a vkCmdCopyImage region as GPU copies between the two levels it
 * names, one for each plane its aspects name (the depth and the stencil of
 * a format with stencil are separate planes).
 */
static int
xe_execute_image_copy(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	uint32_t src_planes;
	uint32_t dst_planes;
	int error;

	/* Refuses a copy whose images do not exist. */
	if (op->u.image_copy.src == NULL || op->u.image_copy.dst == NULL)
		return EINVAL;

	/* An NV12 picture is copied a plane at a time. */
	if (op->u.image_copy.src->planar != 0U || op->u.image_copy.dst->planar != 0U) {
		error = xe_execute_nv12_copy(session, op);
		if (error != 0)
			return error;

		/* Succeeded: the plane of the region is copied. */
		return 0;
	}

	/* The planes each side's aspects name. */
	src_planes = xe_image_planes(op->u.image_copy.src, op->u.image_copy.region.srcSubresource.aspectMask);
	dst_planes = xe_image_planes(op->u.image_copy.dst, op->u.image_copy.region.dstSubresource.aspectMask);

	/* Copies the colour or depth texels when both sides name them. */
	if ((src_planes & dst_planes & XE_VK_IMAGE_PLANE_MAIN) != 0U) {
		error = xe_image_copy_plane(session, op, XE_VK_IMAGE_PLANE_MAIN);
		if (error != 0)
			return error;
	}

	/* Copies the stencil plane when both sides name it. */
	if ((src_planes & dst_planes & XE_VK_IMAGE_PLANE_STENCIL) != 0U) {
		error = xe_image_copy_plane(session, op, XE_VK_IMAGE_PLANE_STENCIL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the region is copied. */
	return 0;
}

/*
 * Copies a plane of an NV12 picture to the same plane of another picture,
 * as the one GPU copy of the two planes' texels (R8 for the Y plane, R8G8
 * for the CbCr plane) its region names.  EINVAL when the two images are
 * not both pictures, the aspects are not the same plane, or the region
 * has depth.
 */
static int
xe_execute_nv12_copy(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const VkImageCopy *region;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	struct xe_gfx_rect src_rect;
	struct xe_gfx_rect dst_rect;
	int error;

	/* Refuses a copy between a picture and an image that is not one, and two different planes. */
	region = &op->u.image_copy.region;
	if (op->u.image_copy.src->planar == 0U || op->u.image_copy.dst->planar == 0U)
		return EINVAL;
	if (region->srcSubresource.aspectMask != region->dstSubresource.aspectMask)
		return EINVAL;

	/* Refuses a region that has depth. */
	if (region->extent.depth != 1U || region->srcOffset.z != 0 || region->dstOffset.z != 0)
		return EINVAL;

	/* Describes the plane of the source picture. */
	error = xe_nv12_plane_surface(op->u.image_copy.src, &region->srcSubresource, &src_surface);
	if (error != 0)
		return EINVAL;

	/* Describes the plane of the destination picture. */
	error = xe_nv12_plane_surface(op->u.image_copy.dst, &region->dstSubresource, &dst_surface);
	if (error != 0)
		return EINVAL;

	/* The source rectangle is the extent at the source offset. */
	src_rect.x = region->srcOffset.x;
	src_rect.y = region->srcOffset.y;
	src_rect.w = region->extent.width;
	src_rect.h = region->extent.height;

	/* The destination rectangle is the same extent at the destination offset. */
	dst_rect.x = region->dstOffset.x;
	dst_rect.y = region->dstOffset.y;
	dst_rect.w = region->extent.width;
	dst_rect.h = region->extent.height;

	/* Both sides' texels as the format that moves their bits unchanged. */
	src_surface.format = drv_xe_gfx_copy_format(src_surface.format);
	dst_surface.format = drv_xe_gfx_copy_format(dst_surface.format);

	/* Copies the plane's rectangle. */
	error = drv_xe_gfx_rect(session, &dst_surface, &dst_rect, &src_surface, &src_rect, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the plane of the region is copied. */
	return 0;
}

/*
 * Copies one plane of a vkCmdCopyImage region, slice by slice.  Between
 * multisampled images (which have as many samples), a colour plane is
 * copied sample by sample, and a depth or stencil plane, whose samples are
 * interleaved, as the plane of one sample it is.
 */
static int
xe_image_copy_plane(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op,
	uint32_t plane)
{
	const VkImageCopy *region;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	struct xe_gfx_rect src_rect;
	struct xe_gfx_rect dst_rect;
	struct xe_gfx_rect copy_src_rect;
	struct xe_gfx_rect copy_dst_rect;
	uint32_t src_slice;
	uint32_t dst_slice;
	uint32_t slice_count;
	uint32_t slice;
	uint32_t sample;
	int error;

	/* Refuses a copy between images of different samples. */
	if (op->u.image_copy.src->samples != op->u.image_copy.dst->samples)
		return EINVAL;

	/* The slices on each side: the layers, or a 3D image's depths from its z offset. */
	region = &op->u.image_copy.region;
	src_slice = region->srcSubresource.baseArrayLayer;
	if (op->u.image_copy.src->type == VK_IMAGE_TYPE_3D)
		src_slice = (uint32_t)region->srcOffset.z;
	dst_slice = region->dstSubresource.baseArrayLayer;
	if (op->u.image_copy.dst->type == VK_IMAGE_TYPE_3D)
		dst_slice = (uint32_t)region->dstOffset.z;
	slice_count = region->srcSubresource.layerCount;
	if (op->u.image_copy.src->type == VK_IMAGE_TYPE_3D || op->u.image_copy.dst->type == VK_IMAGE_TYPE_3D)
		slice_count = region->extent.depth;

	/* The source rectangle is the extent at the source offset. */
	src_rect.x = region->srcOffset.x;
	src_rect.y = region->srcOffset.y;
	src_rect.w = region->extent.width;
	src_rect.h = region->extent.height;

	/* The destination rectangle is the same extent at the destination offset. */
	dst_rect.x = region->dstOffset.x;
	dst_rect.y = region->dstOffset.y;
	dst_rect.w = region->extent.width;
	dst_rect.h = region->extent.height;

	/* Copies the region slice by slice. */
	for (slice = 0U; slice < slice_count; slice++) {
		/* Describes the source level of the slice. */
		error = xe_image_plane_surface(op->u.image_copy.src, plane, region->srcSubresource.mipLevel, src_slice + slice, &src_surface);
		if (error != 0)
			return EINVAL;

		/* Describes the destination level of the slice. */
		error = xe_image_plane_surface(op->u.image_copy.dst, plane, region->dstSubresource.mipLevel, dst_slice + slice, &dst_surface);
		if (error != 0)
			return EINVAL;

		/* Both sides' texels as the format that moves their bits unchanged. */
		src_surface.format = drv_xe_gfx_copy_format(src_surface.format);
		dst_surface.format = drv_xe_gfx_copy_format(dst_surface.format);

		/* Copies the slice: a plane of one sample at once, a multisampled colour plane sample by sample. */
		if (src_surface.samples > 1U && xe_plane_interleaved(&src_surface) == 0) {
			for (sample = 0U; sample < src_surface.samples; sample++) {
				error = drv_xe_gfx_rect_sample(session, &dst_surface, &dst_rect, &src_surface, &src_rect, sample);
				if (error != 0)
					return error;
			}
			continue;
		}

		/* An interleaved plane is copied as the larger plane of one sample it is. */
		if (src_surface.samples > 1U) {
			copy_src_rect = src_rect;
			copy_dst_rect = dst_rect;
			xe_interleaved_surface(op->u.image_copy.src, &src_surface, &copy_src_rect);
			xe_interleaved_surface(op->u.image_copy.dst, &dst_surface, &copy_dst_rect);
			error = xe_interleaved_rect(session, &dst_surface, &copy_dst_rect, &src_surface, &copy_src_rect, NULL);
			if (error != 0)
				return error;
			continue;
		}

		/* A plane of one sample is copied at once. */
		error = drv_xe_gfx_rect(session, &dst_surface, &dst_rect, &src_surface, &src_rect, NULL, 0);
		if (error != 0)
			return error;
	}

	/* Succeeded: the plane of the region is copied. */
	return 0;
}

/*
 * Puts two corner coordinates of a blit in increasing order; returns
 * `mirror` when they were given in decreasing order, 0 otherwise.
 */
static int
xe_blit_order(
	int32_t *first,
	int32_t *second,
	int mirror)
{
	int32_t swap;

	/* An increasing pair stays as it is. */
	if (*second >= *first)
		return 0;

	/* A decreasing pair is swapped and mirrors the copy. */
	swap = *first;
	*first = *second;
	*second = swap;
	return mirror;
}

/*
 * Runs a vkCmdBlitImage region as one scaled GPU copy between the two
 * levels it names for each plane its aspects name, which may be two levels
 * of the same image (the mip chain a linear blit generates level by
 * level).  An offset pair given in decreasing order on one side mirrors the
 * copy along that direction.
 */
static int
xe_execute_image_blit(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const VkImageBlit *region;
	struct xe_gfx_rect src_rect;
	struct xe_gfx_rect dst_rect;
	uint32_t src_planes;
	uint32_t dst_planes;
	int32_t x0;
	int32_t y0;
	int32_t x1;
	int32_t y1;
	int linear;
	int error;

	/* Refuses a blit whose images do not exist. */
	region = &op->u.blit.region;
	if (op->u.blit.src == NULL || op->u.blit.dst == NULL)
		return EINVAL;

	/* Takes the source corners in increasing order, a decreasing pair mirroring; an empty rectangle copies nothing. */
	linear = 0;
	x0 = region->srcOffsets[0].x;
	y0 = region->srcOffsets[0].y;
	x1 = region->srcOffsets[1].x;
	y1 = region->srcOffsets[1].y;
	linear ^= xe_blit_order(&x0, &x1, XE_GFX_RECT_MIRROR_X);
	linear ^= xe_blit_order(&y0, &y1, XE_GFX_RECT_MIRROR_Y);
	if (x1 == x0 || y1 == y0)
		return 0;

	/* Takes the source rectangle between its two corners. */
	src_rect.x = x0;
	src_rect.y = y0;
	src_rect.w = (uint32_t)(x1 - x0);
	src_rect.h = (uint32_t)(y1 - y0);

	/* Takes the destination corners the same way: mirroring on both sides cancels. */
	x0 = region->dstOffsets[0].x;
	y0 = region->dstOffsets[0].y;
	x1 = region->dstOffsets[1].x;
	y1 = region->dstOffsets[1].y;
	linear ^= xe_blit_order(&x0, &x1, XE_GFX_RECT_MIRROR_X);
	linear ^= xe_blit_order(&y0, &y1, XE_GFX_RECT_MIRROR_Y);
	if (x1 == x0 || y1 == y0)
		return 0;

	/* Takes the destination rectangle between its two corners. */
	dst_rect.x = x0;
	dst_rect.y = y0;
	dst_rect.w = (uint32_t)(x1 - x0);
	dst_rect.h = (uint32_t)(y1 - y0);

	/* A linear filter samples bilinearly; any other filter samples the nearest texel. */
	if (op->u.blit.filter == VK_FILTER_LINEAR)
		linear |= XE_GFX_RECT_LINEAR;

	/* The planes each side's aspects name. */
	src_planes = xe_image_planes(op->u.blit.src, region->srcSubresource.aspectMask);
	dst_planes = xe_image_planes(op->u.blit.dst, region->dstSubresource.aspectMask);

	/* Blits the colour or depth texels when both sides name them. */
	if ((src_planes & dst_planes & XE_VK_IMAGE_PLANE_MAIN) != 0U) {
		error = xe_image_blit_plane(session, op, XE_VK_IMAGE_PLANE_MAIN, &src_rect, &dst_rect, linear);
		if (error != 0)
			return error;
	}

	/* Blits the stencil plane when both sides name it. */
	if ((src_planes & dst_planes & XE_VK_IMAGE_PLANE_STENCIL) != 0U) {
		error = xe_image_blit_plane(session, op, XE_VK_IMAGE_PLANE_STENCIL, &src_rect, &dst_rect, linear);
		if (error != 0)
			return error;
	}

	/* Succeeded: the region is blitted. */
	return 0;
}

/*
 * Blits one plane of a vkCmdBlitImage region, scaled, layer by layer; for
 * 3D images depth slice by depth slice, each destination slice from the
 * source slice nearest its centre (the depth is not filtered between
 * slices).
 */
static int
xe_image_blit_plane(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op,
	uint32_t plane,
	const struct xe_gfx_rect *src_rect,
	const struct xe_gfx_rect *dst_rect,
	int linear)
{
	const VkImageBlit *region;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	uint32_t layer;
	int error;

	/* A 3D blit goes by depth slices. */
	region = &op->u.blit.region;
	if (op->u.blit.src->type == VK_IMAGE_TYPE_3D || op->u.blit.dst->type == VK_IMAGE_TYPE_3D) {
		error = xe_image_blit_depth(session, op, plane, src_rect, dst_rect, linear);
		return error;
	}

	/* Copies each layer the source names into the matching destination layer. */
	for (layer = 0U; layer < region->srcSubresource.layerCount; layer++) {
		/* Describes the source level of the layer. */
		error = xe_image_plane_surface(op->u.blit.src, plane, region->srcSubresource.mipLevel,
						 region->srcSubresource.baseArrayLayer + layer, &src_surface);
		if (error != 0)
			return EINVAL;

		/* Describes the destination level of the layer. */
		error = xe_image_plane_surface(op->u.blit.dst, plane, region->dstSubresource.mipLevel,
						 region->dstSubresource.baseArrayLayer + layer, &dst_surface);
		if (error != 0)
			return EINVAL;

		/* Copies the layer. */
		error = drv_xe_gfx_rect(session, &dst_surface, dst_rect, &src_surface, src_rect, NULL, linear);
		if (error != 0)
			return error;
	}

	/* Succeeded: the plane of the region is blitted. */
	return 0;
}

/*
 * Blits one plane of a 3D vkCmdBlitImage region: each depth slice of the
 * destination's z range from the source slice whose depth is nearest its
 * centre, scaled between the two z ranges (a range given in decreasing
 * order mirrors); a 2D side is its layer, a depth of one.
 */
static int
xe_image_blit_depth(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op,
	uint32_t plane,
	const struct xe_gfx_rect *src_rect,
	const struct xe_gfx_rect *dst_rect,
	int linear)
{
	const VkImageBlit *region;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	int32_t src_z0;
	int32_t src_z1;
	int32_t dst_z0;
	int32_t dst_z1;
	int32_t depth;
	int32_t source;
	int mirror;
	int error;

	/* The two z ranges in increasing order; an empty one blits nothing, a 2D side is its first layer. */
	region = &op->u.blit.region;
	src_z0 = region->srcOffsets[0].z;
	src_z1 = region->srcOffsets[1].z;
	dst_z0 = region->dstOffsets[0].z;
	dst_z1 = region->dstOffsets[1].z;
	if (op->u.blit.src->type != VK_IMAGE_TYPE_3D) {
		src_z0 = (int32_t)region->srcSubresource.baseArrayLayer;
		src_z1 = src_z0 + 1;
	}
	if (op->u.blit.dst->type != VK_IMAGE_TYPE_3D) {
		dst_z0 = (int32_t)region->dstSubresource.baseArrayLayer;
		dst_z1 = dst_z0 + 1;
	}
	mirror = xe_blit_order(&src_z0, &src_z1, 1);
	mirror ^= xe_blit_order(&dst_z0, &dst_z1, 1);
	if (src_z1 == src_z0 || dst_z1 == dst_z0)
		return 0;

	/* Blits each destination slice from the source slice at the same place in the range. */
	for (depth = dst_z0; depth < dst_z1; depth++) {
		/* The source slice under the destination slice's centre, counted from the far end when mirrored. */
		source = (int32_t)(((int64_t)(depth - dst_z0) * 2 + 1) * (src_z1 - src_z0) / ((int64_t)(dst_z1 - dst_z0) * 2));
		if (mirror != 0)
			source = (src_z1 - src_z0) - 1 - source;
		source += src_z0;

		/* Describes the two slices. */
		error = xe_image_plane_surface(op->u.blit.src, plane, region->srcSubresource.mipLevel, (uint32_t)source, &src_surface);
		if (error != 0)
			return EINVAL;
		error = xe_image_plane_surface(op->u.blit.dst, plane, region->dstSubresource.mipLevel, (uint32_t)depth, &dst_surface);
		if (error != 0)
			return EINVAL;

		/* Blits the slice. */
		error = drv_xe_gfx_rect(session, &dst_surface, dst_rect, &src_surface, src_rect, NULL, linear);
		if (error != 0)
			return error;
	}

	/* Succeeded: every destination slice of the range is blitted. */
	return 0;
}

/*
 * Turns a draw the path refused into a skipped draw: EINVAL or ENOTSUP (the
 * refused draw was taken back out of the batch, or never went in) leaves
 * the draw out and lets the command buffer go on, so the operations
 * around it run and the session is not lost for one draw it cannot do.
 * What the batch held may have run to its end during the draw, which
 * changes nothing: a batch that fails on the GPU never reports these two.
 * The refusal was logged where it was made.  Any other error is returned
 * as it is.
 */
static int
xe_draw_refusal_skipped(
	int error)
{
	/* A refusal of the draw alone: left out. */
	if (error == EINVAL || error == ENOTSUP) {
		kern_logf("xe: vk: the refused draw is left out; the command buffer goes on\n");
		return 0;
	}

	/* Succeeded: the draw's own result. */
	return error;
}

/*
 * Runs a vkCmdResolveImage region: the rectangle of the multisampled
 * colour image's level 0 and layer 0 resolved into the same-sized
 * rectangle of the destination's level and layer (one sample).
 *
 * Procedure referenced: Khronos Vulkan 1.3 specification, vkCmdResolveImage
 * (an integer format's resolve selects a single sample's value) and Mesa
 * 25.0.7 src/intel/vulkan/anv_blorp.c (anv_image_msaa_resolve:
 * BLORP_FILTER_SAMPLE_0 for a format with an integer channel).
 */
static int
xe_execute_image_resolve(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const VkImageCopy *region;
	const struct xe_gfx_image *src;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	struct xe_gfx_rect src_rect;
	struct xe_gfx_rect dst_rect;
	int error;

	/* Refuses a resolve whose images do not exist. */
	region = &op->u.image_copy.region;
	src = op->u.image_copy.src;
	if (src == NULL || op->u.image_copy.dst == NULL)
		return EINVAL;

	/* Refuses a source of one sample, and a destination of several. */
	if (src->samples <= 1U || op->u.image_copy.dst->samples > 1U)
		return EINVAL;

	/* An empty region resolves nothing. */
	if (region->extent.width == 0U || region->extent.height == 0U)
		return 0;

	/* Describes the source's one level and layer, and the destination's level and layer. */
	error = xe_image_surface(src, 0U, 0U, &src_surface);
	if (error != 0)
		return EINVAL;
	error = xe_image_surface(op->u.image_copy.dst, region->dstSubresource.mipLevel, region->dstSubresource.baseArrayLayer, &dst_surface);
	if (error != 0)
		return EINVAL;

	/* The two rectangles are the extent at each side's offset. */
	src_rect.x = region->srcOffset.x;
	src_rect.y = region->srcOffset.y;
	src_rect.w = region->extent.width;
	src_rect.h = region->extent.height;
	dst_rect.x = region->dstOffset.x;
	dst_rect.y = region->dstOffset.y;
	dst_rect.w = region->extent.width;
	dst_rect.h = region->extent.height;

	/* Resolves the rectangle. */
	error = xe_resolve_samples(session, src, &src_surface, &dst_surface, &src_rect, &dst_rect);
	if (error != 0)
		return error;

	/* Succeeded: the region is resolved. */
	return 0;
}

/*
 * Resolves a rectangle of a multisampled colour surface into a rectangle
 * of the same size of a surface of one sample: the mean of the samples, or
 * an integer format's sample 0 copied (a mean of integers read as floats
 * is no value of theirs).
 */
static int
xe_resolve_samples(
	struct xe_vk_session *session,
	const struct xe_gfx_image *src,
	const struct xe_gfx_surface *src_surface,
	const struct xe_gfx_surface *dst_surface,
	const struct xe_gfx_rect *src_rect,
	const struct xe_gfx_rect *dst_rect)
{
	int error;

	/* An integer format's sample 0, copied. */
	if (xe_format_integer(src->format) != 0) {
		error = drv_xe_gfx_rect_sample(session, dst_surface, dst_rect, src_surface, src_rect, 0U);
		return error;
	}

	/* The mean of the samples. */
	error = drv_xe_gfx_resolve(session, dst_surface, dst_rect, src_surface, src_rect);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is resolved. */
	return 0;
}

/*
 * Resolves each colour attachment of the pass that names a resolve
 * attachment into it over the render area (the framebuffer's extent clips
 * it), at the end of the subpass, after the pass's draws in the batch.
 * A multisampled view has one layer: a multiview pass resolves view 0.
 */
static int
xe_execute_color_resolve(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state)
{
	const struct xe_gfx_pass *pass;
	const struct xe_gfx_framebuffer *framebuffer;
	const struct xe_gfx_view *source;
	const struct xe_gfx_view *target;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	struct xe_gfx_rect rect;
	uint32_t index;
	uint32_t right;
	uint32_t bottom;
	int error;

	/* A pass without resolve attachments has nothing to do. */
	pass = state->pass;
	framebuffer = state->framebuffer;
	if (pass == NULL || framebuffer == NULL)
		return 0;

	/* The render area within the framebuffer; an empty one resolves nothing. */
	rect = state->area;
	if (rect.x < 0)
		rect.x = 0;
	if (rect.y < 0)
		rect.y = 0;
	right = (uint32_t)state->area.x + state->area.w;
	bottom = (uint32_t)state->area.y + state->area.h;
	if (right > framebuffer->width)
		right = framebuffer->width;
	if (bottom > framebuffer->height)
		bottom = framebuffer->height;
	if ((uint32_t)rect.x >= right || (uint32_t)rect.y >= bottom)
		return 0;
	rect.w = right - (uint32_t)rect.x;
	rect.h = bottom - (uint32_t)rect.y;

	/* Resolves each colour attachment that names a resolve attachment. */
	for (index = 0U; index < pass->color_count && index < XE_GFX_MAX_COLOR_ATTACHMENTS; index++) {
		/* An attachment without a resolve is skipped. */
		if (pass->color_attachments[index] == VK_ATTACHMENT_UNUSED || pass->color_resolves[index] == VK_ATTACHMENT_UNUSED)
			continue;

		/* Refuses views the framebuffer does not have, and a resolve that is not from several samples to one. */
		if (pass->color_attachments[index] >= framebuffer->view_count || pass->color_resolves[index] >= framebuffer->view_count)
			return EINVAL;
		source = framebuffer->views[pass->color_attachments[index]];
		target = framebuffer->views[pass->color_resolves[index]];
		if (source == NULL || target == NULL || source->image == NULL || target->image == NULL)
			return EINVAL;
		if (source->image->samples <= 1U || target->image->samples > 1U)
			return EINVAL;

		/* Describes both attachments, and resolves the area. */
		error = xe_attachment_surface(source, &src_surface);
		if (error != 0)
			return EINVAL;
		error = xe_attachment_surface(target, &dst_surface);
		if (error != 0)
			return EINVAL;
		error = xe_resolve_samples(session, source->image, &src_surface, &dst_surface, &rect, &rect);
		if (error != 0)
			return error;
	}

	/* Succeeded: every resolve attachment holds its colour attachment's resolve. */
	return 0;
}

/*
 * Resolves sample 0 of the pass's depth/stencil attachment into its
 * attachment of one sample over the render area (the framebuffer's and
 * both images' extents clip it), when the pass names a resolve: for each
 * plane the resolve names (the depth, the stencil), the fetch kernel reads
 * sample 0 of the interleaved Tile64 plane through the sampler and writes
 * it into the plane of one sample as the colour it holds.
 *
 * XXX: the views' first layer only (the multisampled image has one layer;
 * a multiview pass resolves view 0).
 */
static int
xe_execute_depth_resolve(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state)
{
	const struct xe_gfx_pass *pass;
	const struct xe_gfx_framebuffer *framebuffer;
	const struct xe_gfx_view *source;
	const struct xe_gfx_view *target;
	struct xe_gfx_surface src_surface;
	struct xe_gfx_surface dst_surface;
	struct xe_gfx_rect rect;
	uint32_t right;
	uint32_t bottom;
	uint32_t left;
	uint32_t top;
	uint32_t plane;
	int error;

	/* A pass without a resolve of its depth/stencil attachment has nothing to do. */
	pass = state->pass;
	framebuffer = state->framebuffer;
	if (pass == NULL || framebuffer == NULL || pass->depth_resolve == VK_ATTACHMENT_UNUSED)
		return 0;

	/* Refuses views the framebuffer does not have, and a resolve that is not from several samples. */
	if (pass->depth_attachment >= framebuffer->view_count || pass->depth_resolve >= framebuffer->view_count)
		return EINVAL;
	source = framebuffer->views[pass->depth_attachment];
	target = framebuffer->views[pass->depth_resolve];
	if (source == NULL || target == NULL || source->image == NULL || target->image == NULL)
		return EINVAL;
	if (source->image->samples <= 1U || target->image->samples > 1U)
		return EINVAL;

	/* The render area within the framebuffer and both images; an empty one resolves nothing. */
	left = 0U;
	if (state->area.x > 0)
		left = (uint32_t)state->area.x;
	top = 0U;
	if (state->area.y > 0)
		top = (uint32_t)state->area.y;
	right = left + state->area.w;
	bottom = top + state->area.h;
	if (right > framebuffer->width)
		right = framebuffer->width;
	if (bottom > framebuffer->height)
		bottom = framebuffer->height;
	if (right > source->image->width)
		right = source->image->width;
	if (bottom > source->image->height)
		bottom = source->image->height;
	if (right > target->image->width)
		right = target->image->width;
	if (bottom > target->image->height)
		bottom = target->image->height;
	if (left >= right || top >= bottom)
		return 0;
	rect.x = (int32_t)left;
	rect.y = (int32_t)top;
	rect.w = right - left;
	rect.h = bottom - top;

	/* Resolves each plane the resolve names that both images have. */
	for (plane = XE_VK_IMAGE_PLANE_MAIN; plane <= XE_VK_IMAGE_PLANE_STENCIL; plane <<= 1) {
		/* A plane the resolve does not name, or an image does not have, is skipped. */
		if ((plane == XE_VK_IMAGE_PLANE_MAIN && pass->depth_resolve_depth == 0U) ||
		    (plane == XE_VK_IMAGE_PLANE_STENCIL && pass->depth_resolve_stencil == 0U))
			continue;
		if (plane == XE_VK_IMAGE_PLANE_MAIN && source->image->format == VK_FORMAT_S8_UINT)
			continue;
		if (plane == XE_VK_IMAGE_PLANE_STENCIL && (source->image->stencil == 0U || target->image->stencil == 0U))
			continue;

		/* Describes both planes of the views' first layer. */
		error = xe_image_plane_surface(source->image, plane, 0U, source->base_layer, &src_surface);
		if (error != 0)
			return EINVAL;
		error = xe_image_plane_surface(target->image, plane, target->base_level, target->base_layer, &dst_surface);
		if (error != 0)
			return EINVAL;

		/* Writes sample 0 of each pixel. */
		error = drv_xe_gfx_rect_sample(session, &dst_surface, &rect, &src_surface, &rect, 0U);
		if (error != 0)
			return error;
	}

	/* Succeeded: sample 0 is in the attachment of one sample. */
	return 0;
}

/* Reports 1 for a VkFormat of integer texels (UINT or SINT), 0 for any other. */
static int
xe_format_integer(
	uint32_t format)
{
	/* The integer formats the executor lays out. */
	switch (format) {
	case VK_FORMAT_R8_UINT:
	case VK_FORMAT_R8_SINT:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
		return 1;
	default:
		/* Succeeded: not an integer format. */
		return 0;
	}
}

/*
 * Fills a rectangle of an image's surface with four words: every sample of
 * a multisampled colour surface at once (the fill writes each sample its
 * pixel covers); a multisampled depth or stencil plane as the plane of one
 * sample its interleaved samples make, over the rectangle of samples that
 * holds the pixels.
 */
static int
xe_fill_samples(
	struct xe_vk_session *session,
	const struct xe_gfx_image *image,
	const struct xe_gfx_surface *surface,
	const struct xe_gfx_rect *rect,
	const uint32_t words[4])
{
	struct xe_gfx_surface plane;
	struct xe_gfx_rect samples;
	int error;

	/* A depth or stencil plane of interleaved samples is filled as the plane of one sample it is. */
	if (xe_plane_interleaved(surface) != 0) {
		plane = *surface;
		samples = *rect;
		xe_interleaved_surface(image, &plane, &samples);
		error = xe_interleaved_rect(session, &plane, &samples, NULL, NULL, words);
		return error;
	}

	/* Fills the surface, every sample of each pixel. */
	error = drv_xe_gfx_rect(session, surface, rect, NULL, NULL, words, 0);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is filled. */
	return 0;
}

/* Reports 1 for a surface of a multisampled depth or stencil plane, whose samples are interleaved, 0 for any other. */
static int
xe_plane_interleaved(
	const struct xe_gfx_surface *surface)
{
	/* A surface of one sample is its pixels. */
	if (surface->samples <= 1U)
		return 0;

	/* The depth and stencil formats interleave their samples. */
	switch (surface->format) {
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
	case VK_FORMAT_S8_UINT:
		return 1;
	default:
		/* Succeeded: a colour surface keeps its samples apart. */
		return 0;
	}
}

/*
 * Turns the surface of a multisampled depth or stencil plane into the
 * Tile64 plane of one sample that its interleaved samples make (the
 * image's extent in samples), and a rectangle of its pixels into the
 * rectangle of samples that holds them: two samples side by side double
 * its width, four in a square double both sides.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl.c
 * (isl_msaa_interleaved_scale_px_to_sa) and the Tile64 format of an
 * interleaved surface, which takes the equations of one sample
 * (isl_tiling_get_info, ISL_TILING_64).
 */
static void
xe_interleaved_surface(
	const struct xe_gfx_image *image,
	struct xe_gfx_surface *surface,
	struct xe_gfx_rect *rect)
{
	/* The plane of one sample, the image's extent in samples. */
	surface->width = image->sample_width;
	surface->height = image->sample_height;
	surface->samples = 1U;
	surface->tiled = XE_GFX_SURFACE_TILE64;

	/* Two or four samples: two side by side. */
	rect->x *= 2;
	rect->w *= 2U;

	/* Four samples: two rows of two. */
	if (image->samples == 4U) {
		rect->y *= 2;
		rect->h *= 2U;
	}
}


/*
 * Runs a recorded vkCmdDraw or vkCmdDrawIndexed with what is bound.
 */
static int
xe_execute_draw(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_draw_args args;
	int error;

	/* Describes the draw: its counts and firsts, and for an indexed draw the vertex offset. */
	kern_memset(&args, 0, sizeof(args));
	if (op->kind == XE_GFX_OP_DRAW_INDEXED) {
		args.indexed = 1;
		args.count = op->u.draw_indexed.index_count;
		args.instance_count = op->u.draw_indexed.instance_count;
		args.first = op->u.draw_indexed.first_index;
		args.vertex_offset = op->u.draw_indexed.vertex_offset;
		args.first_instance = op->u.draw_indexed.first_instance;
	} else {
		args.count = op->u.draw.vertex_count;
		args.instance_count = op->u.draw.instance_count;
		args.first = op->u.draw.first_vertex;
		args.first_instance = op->u.draw.first_instance;
	}

	/* Records the draw into the batch. */
	error = drv_xe_gfx_draw(session, state, &args);
	if (error != 0)
		return error;

	/* Succeeded: the draw is recorded. */
	return 0;
}

/*
 * Runs a recorded vkCmdDrawIndirect or vkCmdDrawIndexedIndirect: one draw
 * for each record, `stride` apart, each taking its counts and firsts from
 * the buffer when it runs (after what came before has written them).
 */
static int
xe_execute_draw_indirect(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_draw_args args;
	struct xe_gfx_buffer *buffer;
	uint64_t record;
	uint64_t offset;
	uint32_t index;
	int error;

	/* Refuses a buffer that is not bound to memory. */
	buffer = op->u.draw_indirect.buffer;
	if (buffer == NULL || buffer->memory == NULL) {
		kern_logf("xe: vk: indirect draw refused: no bound buffer\n");
		return EINVAL;
	}

	/* A record is five words for an indexed draw, four for a draw. */
	record = 16U;
	if (op->u.draw_indirect.indexed != 0U)
		record = 20U;

	/* Records each draw, its record's address in place of its counts. */
	for (index = 0U; index < op->u.draw_indirect.count; index++) {
		/* Refuses a record that is not at a word, or runs past the buffer's end. */
		offset = op->u.draw_indirect.offset + (uint64_t)index * op->u.draw_indirect.stride;
		if ((offset % 4U) != 0U || offset > buffer->size || buffer->size - offset < record) {
			kern_logf("xe: vk: indirect draw refused: record at %llu in a buffer of %llu bytes\n",
				  (unsigned long long)offset,
				  (unsigned long long)buffer->size);
			return EINVAL;
		}

		/* Describes the draw by its record. */
		kern_memset(&args, 0, sizeof(args));
		args.indexed = (int)op->u.draw_indirect.indexed;
		args.indirect_va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + offset);
		if (args.indirect_va == 0U)
			return EINVAL;

		/* Records the draw into the batch. */
		error = drv_xe_gfx_draw(session, state, &args);
		if (error != 0)
			return error;
	}

	/* Succeeded: every draw is recorded. */
	return 0;
}

/*
 * Runs one range of a vkCmdClearDepthStencilImage: each layer it names
 * (VK_REMAINING_ARRAY_LAYERS runs to the last one) is cleared as a render
 * pass clear of the whole attachment would be, through a view of that one
 * layer, the depth and the stencil as the range's aspects say.  A depth or
 * stencil image has one level.
 */
static int
xe_execute_clear_depth_image(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_image *image;
	struct xe_gfx_view view;
	struct xe_gfx_op clear;
	uint32_t slices;
	uint32_t layer_count;
	uint32_t layer;
	int error;

	/* Refuses a clear whose image does not exist, and a level other than the one there is. */
	image = op->u.clear_depth.image;
	if (image == NULL)
		return EINVAL;
	if (op->u.clear_depth.base_level != 0U || op->u.clear_depth.level_count == 0U) {
		kern_logf("xe: vk: depth / stencil image clear of level %u refused (the image has one)\n", op->u.clear_depth.base_level);
		return EINVAL;
	}

	/* The layers of the range; one past the image's is refused. */
	slices = drv_xe_gfx_image_slices(image, 0U);
	layer_count = op->u.clear_depth.layer_count;
	if (layer_count == VK_REMAINING_ARRAY_LAYERS && op->u.clear_depth.base_layer < slices)
		layer_count = slices - op->u.clear_depth.base_layer;
	if (op->u.clear_depth.base_layer >= slices || layer_count > slices - op->u.clear_depth.base_layer)
		return EINVAL;

	/* The clear of a whole attachment's rectangle, with the range's aspects and values. */
	kern_memset(&clear, 0, sizeof(clear));
	clear.kind = XE_GFX_OP_CLEAR_ATTACHMENT;
	clear.u.clear_attachment.is_depth = 1U;
	clear.u.clear_attachment.aspects = op->u.clear_depth.aspects;
	clear.u.clear_attachment.words[0] = op->u.clear_depth.depth;
	clear.u.clear_attachment.words[1] = op->u.clear_depth.stencil;
	clear.u.clear_attachment.rect.w = image->width;
	clear.u.clear_attachment.rect.h = image->height;

	/* Clears each layer through a view of that one layer, in the image's format. */
	for (layer = op->u.clear_depth.base_layer; layer < op->u.clear_depth.base_layer + layer_count; layer++) {
		kern_memset(&view, 0, sizeof(view));
		view.image = image;
		view.format = image->format;
		view.level_count = 1U;
		view.view_type = VK_IMAGE_VIEW_TYPE_2D;
		view.base_layer = layer;
		view.layer_count = 1U;
		error = xe_execute_clear_rect(session, &clear, &view);
		if (error != 0)
			return error;
	}

	/* Succeeded: every layer of the range is cleared. */
	return 0;
}

/*
 * Runs a draw, an indirect draw or a vkCmdClearAttachments rectangle once
 * for each view of a multiview subpass.
 *
 * Each view renders into its own layer of every attachment (the view's
 * number past the attachment view's first layer) with the pipeline's
 * kernels for that view (their gl_ViewIndex).  The state is changed only
 * while the view runs.  Outside a multiview subpass the operation runs
 * once, as it is.
 */
static int
xe_execute_views(
	struct xe_vk_session *session,
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_view views[XE_GFX_MAX_ATTACHMENTS];
	struct xe_gfx_framebuffer copy;
	struct xe_gfx_framebuffer *framebuffer;
	struct xe_gfx_pipeline *pipeline;
	uint32_t view;
	int error;

	/* A pass of one view runs the operation once. */
	if (state->pass == NULL || state->pass->view_mask == 0U || state->framebuffer == NULL) {
		error = xe_execute_view_op(session, state, op);
		if (error != 0)
			return error;

		/* Succeeded: the operation ran once. */
		return 0;
	}

	/* Each view of the subpass, its layer and its kernels, then the state as it was. */
	framebuffer = state->framebuffer;
	pipeline = state->pipeline;
	error = 0;
	for (view = 0U; view < XE_GFX_MAX_VIEWS && error == 0; view++) {
		/* A view the subpass does not render. */
		if ((state->pass->view_mask & (1U << view)) == 0U)
			continue;

		/* The view's layer of each attachment, and the kernels compiled for it. */
		xe_view_framebuffer(framebuffer, view, &copy, views);
		state->framebuffer = &copy;
		if (pipeline != NULL && pipeline->view_pipelines[view] != NULL)
			state->pipeline = pipeline->view_pipelines[view];

		/* The operation for the view. */
		error = xe_execute_view_op(session, state, op);

		/* The state as the command buffer left it. */
		state->framebuffer = framebuffer;
		state->pipeline = pipeline;
	}

	/* Reports a view that failed. */
	if (error != 0)
		return error;

	/* Succeeded: every view of the subpass ran the operation. */
	return 0;
}

/* Runs one draw, indirect draw or attachment clear for the state as it is. */
static int
xe_execute_view_op(
	struct xe_vk_session *session,
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	int error;

	/* The operation by its kind. */
	switch (op->kind) {
	case XE_GFX_OP_DRAW_INDIRECT:
		error = xe_execute_draw_indirect(session, state, op);
		break;
	case XE_GFX_OP_CLEAR_ATTACHMENT:
		error = xe_execute_clear_attachment(session, state, op);
		break;
	default:
		error = xe_execute_draw(session, state, op);
		break;
	}

	/* Reports why the operation failed. */
	if (error != 0)
		return error;

	/* Succeeded: the operation ran. */
	return 0;
}

/*
 * Makes the framebuffer one view of a multiview subpass renders: each
 * attachment's view narrowed to the one layer `view` past its first.
 */
static void
xe_view_framebuffer(
	const struct xe_gfx_framebuffer *framebuffer,
	uint32_t view,
	struct xe_gfx_framebuffer *copy,
	struct xe_gfx_view *views)
{
	uint32_t index;

	/* The framebuffer's extent, one layer deep. */
	*copy = *framebuffer;
	copy->layers = 1U;

	/* Each attachment's layer of the view. */
	for (index = 0U; index < framebuffer->view_count && index < XE_GFX_MAX_ATTACHMENTS; index++) {
		/* An attachment without a view stays without one. */
		if (framebuffer->views[index] == NULL)
			continue;

		/* The one layer of the view. */
		views[index] = *framebuffer->views[index];
		views[index].base_layer += view;
		views[index].layer_count = 1U;
		copy->views[index] = &views[index];
	}
}

/*
 * Ends the queries a query of a multiview subpass takes beyond its own: a
 * query in a subpass of N views uses N consecutive queries, and the views'
 * draws all count in the first, so each of the others is begun and ended
 * at once and holds zero (the API allows any split of the total).
 */
static int
xe_execute_query_views(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_op extra;
	uint32_t count;
	uint32_t index;
	int error;

	/* A query outside a multiview subpass takes one query. */
	if (state->pass == NULL || state->pass->view_mask == 0U)
		return 0;

	/* Each further query of the views: begun and ended with nothing drawn between. */
	count = xe_view_count(state->pass->view_mask);
	for (index = 1U; index < count; index++) {
		/* Begins the query. */
		extra = *op;
		extra.kind = XE_GFX_OP_QUERY_BEGIN;
		extra.u.query.first = op->u.query.first + index;
		extra.u.query.count = 1U;
		error = drv_xe_gfx_query_execute(session, &extra);
		if (error != 0)
			return error;

		/* Ends it, which makes it available with zero. */
		extra.kind = XE_GFX_OP_QUERY_END;
		error = drv_xe_gfx_query_execute(session, &extra);
		if (error != 0)
			return error;
	}

	/* Succeeded: every query of the views is available. */
	return 0;
}

/* Returns the number of views a view mask names. */
static uint32_t
xe_view_count(
	uint32_t view_mask)
{
	uint32_t count;

	/* Counts the bits. */
	count = 0U;
	while (view_mask != 0U) {
		count += view_mask & 1U;
		view_mask >>= 1;
	}

	/* Succeeded: the number of views. */
	return count;
}

/*
 * Draws a rectangle of an interleaved plane of one sample
 * (xe_interleaved_surface()): a fill of dst_rect of `dst` with `words`
 * when src is NULL, or a copy of the same-sized src_rect of the plane
 * `src`.  A plane may be up to twice as wide and as tall as a surface
 * state names, so the rectangle is drawn in pieces, each inside one window
 * of both planes (xe_plane_window()).
 */
static int
xe_interleaved_rect(
	struct xe_vk_session *session,
	const struct xe_gfx_surface *dst,
	const struct xe_gfx_rect *dst_rect,
	const struct xe_gfx_surface *src,
	const struct xe_gfx_rect *src_rect,
	const uint32_t words[4])
{
	struct xe_gfx_surface dst_window;
	struct xe_gfx_surface src_window;
	struct xe_gfx_rect dst_piece;
	struct xe_gfx_rect src_piece;
	uint32_t dst_left;
	uint32_t dst_top;
	uint32_t src_left;
	uint32_t src_top;
	uint32_t across;
	uint32_t down;
	uint32_t width;
	uint32_t height;
	int error;

	/* An empty rectangle draws nothing. */
	if (dst_rect->w == 0U || dst_rect->h == 0U)
		return 0;

	/*
	 * Draws band after band down the rectangle, each as tall as both
	 * planes' windows let it be (the same for every piece of the band).
	 */
	src_left = 0U;
	src_top = 0U;
	height = 0U;
	for (down = 0U; down < dst_rect->h; down += height) {
		/* Draws piece after piece across the band, each inside one window of each plane. */
		for (across = 0U; across < dst_rect->w; across += width) {
			/* The destination's window of the piece, and how much of the rectangle it holds. */
			error = xe_plane_window(dst, (uint32_t)dst_rect->x + across, (uint32_t)dst_rect->y + down, &dst_window, &dst_left, &dst_top);
			if (error != 0)
				return error;
			width = dst_left + dst_window.width - ((uint32_t)dst_rect->x + across);
			height = dst_top + dst_window.height - ((uint32_t)dst_rect->y + down);

			/* The source's window of a copy, which may hold less. */
			if (src != NULL) {
				error = xe_plane_window(src, (uint32_t)src_rect->x + across, (uint32_t)src_rect->y + down, &src_window, &src_left, &src_top);
				if (error != 0)
					return error;
				if (src_left + src_window.width - ((uint32_t)src_rect->x + across) < width)
					width = src_left + src_window.width - ((uint32_t)src_rect->x + across);
				if (src_top + src_window.height - ((uint32_t)src_rect->y + down) < height)
					height = src_top + src_window.height - ((uint32_t)src_rect->y + down);
			}

			/* No more than the rest of the rectangle. */
			if (width > dst_rect->w - across)
				width = dst_rect->w - across;
			if (height > dst_rect->h - down)
				height = dst_rect->h - down;

			/* The piece in the destination's window. */
			dst_piece.x = (int32_t)((uint32_t)dst_rect->x + across - dst_left);
			dst_piece.y = (int32_t)((uint32_t)dst_rect->y + down - dst_top);
			dst_piece.w = width;
			dst_piece.h = height;

			/* Fills the piece. */
			if (src == NULL) {
				error = drv_xe_gfx_rect(session, &dst_window, &dst_piece, NULL, NULL, words, 0);
				if (error != 0)
					return error;
				continue;
			}

			/* Copies the piece from the source's window. */
			src_piece.x = (int32_t)((uint32_t)src_rect->x + across - src_left);
			src_piece.y = (int32_t)((uint32_t)src_rect->y + down - src_top);
			src_piece.w = width;
			src_piece.h = height;
			error = drv_xe_gfx_rect(session, &dst_window, &dst_piece, &src_window, &src_piece, NULL, 0);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the rectangle is drawn. */
	return 0;
}

/*
 * Narrows an interleaved plane of one sample to the window that holds
 * sample (x, y): the windows are XE_VK_PLANE_WINDOW samples each way,
 * whole tiles, from the plane's first.  The window's surface starts at its
 * first tile, which is 64 KiB further for each tile across and the pitch
 * times a tile's rows further for each tile down; *left and *top are where
 * the window starts in the plane.  Returns EINVAL for a sample outside the
 * plane, or a texel size Tile64 does not lay out.
 */
static int
xe_plane_window(
	const struct xe_gfx_surface *plane,
	uint32_t x,
	uint32_t y,
	struct xe_gfx_surface *window,
	uint32_t *left,
	uint32_t *top)
{
	struct xe_tile64_layout tile;
	uint32_t texel_bytes;
	uint32_t tile_width;
	int error;

	/* Refuses a sample outside the plane. */
	if (x >= plane->width || y >= plane->height)
		return EINVAL;

	/* The tile of the plane's texel: the pitch of a plane one texel wide is one row of a tile. */
	texel_bytes = drv_xe_gfx_format_bytes(plane->format);
	error = drv_xe_gfx_tile64_layout(plane->gen, texel_bytes, 1U, 0, 1U, 1U, &tile);
	if (error != 0)
		return EINVAL;
	tile_width = tile.pitch / texel_bytes;

	/* The window's corner in the plane, and its first tile. */
	*left = x - x % XE_VK_PLANE_WINDOW;
	*top = y - y % XE_VK_PLANE_WINDOW;
	*window = *plane;
	window->va += (uint64_t)(*left / tile_width) * XE_VK_TILE64_BYTES + (uint64_t)*top * plane->pitch;

	/* The window's extent: the window, or the rest of the plane. */
	window->width = plane->width - *left;
	if (window->width > XE_VK_PLANE_WINDOW)
		window->width = XE_VK_PLANE_WINDOW;
	window->height = plane->height - *top;
	if (window->height > XE_VK_PLANE_WINDOW)
		window->height = XE_VK_PLANE_WINDOW;

	/* Succeeded: the window holds the sample. */
	return 0;
}
