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
 * of the levels and slices it names: a colour image is linear, a depth or
 * stencil plane is in Tile4, and the surface state says which, so no
 * operation here walks a tiled layout on the CPU.  A draw goes to
 * vk-draw.c, once for each view of a multiview subpass; a query command to
 * vk-query.c.  XXX: multisampled images are not laid out yet, so nothing
 * here resolves samples.
 */

#include "vk-command.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-query.h"
#include "vk-session.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The planes of an image an aspect mask names: the colour or depth texels, and the separate stencil plane. */
#define XE_VK_IMAGE_PLANE_MAIN		1U
#define XE_VK_IMAGE_PLANE_STENCIL	2U

static int xe_image_surface(const struct xe_gfx_image *image, uint32_t level, uint32_t slice, struct xe_gfx_surface *surface);
static uint32_t xe_image_planes(const struct xe_gfx_image *image, uint32_t aspects);
static int xe_image_plane_surface(const struct xe_gfx_image *image, uint32_t plane, uint32_t level, uint32_t slice, struct xe_gfx_surface *surface);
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
static int xe_draw_refusal_skipped(const struct xe_vk_session *session, uint64_t sends, int error);
static int xe_fill_samples(struct xe_vk_session *session, const struct xe_gfx_image *image, const struct xe_gfx_surface *surface, const struct xe_gfx_rect *rect, const uint32_t words[4]);
static int xe_execute_draw(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_draw_indirect(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_clear_depth_image(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_views(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_view_op(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static void xe_view_framebuffer(const struct xe_gfx_framebuffer *framebuffer, uint32_t view, struct xe_gfx_framebuffer *copy, struct xe_gfx_view *views);
static int xe_execute_query_views(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static uint32_t xe_view_count(uint32_t view_mask);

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
	uint64_t sends;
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
		/* XXX: a resolve needs a multisampled image, which is not laid out yet. */
		kern_logf("xe: vk: XXX vkCmdResolveImage refused: no multisampled image exists\n");
		error = ENOTSUP;
		break;
	case XE_GFX_OP_CLEAR_IMAGE:
		error = xe_execute_clear_image(session, op);
		break;
	case XE_GFX_OP_END_PASS:
		/* Ends the pass: what it wrote is flushed before anything reads it. */
		if (session->gfx != NULL)
			drv_xe_gfx_pass_barrier(session->gfx);
		state->pass = NULL;
		state->framebuffer = NULL;
		error = 0;
		break;
	case XE_GFX_OP_CLEAR_ATTACHMENT:
		error = xe_execute_views(session, state, op);
		break;
	case XE_GFX_OP_DRAW:
	case XE_GFX_OP_DRAW_INDEXED:
	case XE_GFX_OP_DRAW_INDIRECT:
		/* Draws once for each view; a draw refused on its own is left out. */
		sends = session->gpu_sends;
		error = xe_execute_views(session, state, op);
		error = xe_draw_refusal_skipped(session, sends, error);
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
 * depth of a 3D image) as the linear surface it is, in its own format;
 * EINVAL for a level or a slice the image does not have or an image with
 * no storage, with the level and the slice named in the log.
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
 * R8_UNORM).  The stencil plane has one level; EINVAL for another level, a
 * slice the image does not have or an image with no storage.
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
	surface->tiled = 1U;

	/* Refuses an image that is not bound to storage. */
	if (surface->va == 0U)
		return EINVAL;

	/* Succeeded: the surface describes the stencil plane's slice. */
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

	/* Fills the rectangle. */
	error = drv_xe_gfx_rect(session, &surface, &rect, NULL, NULL, words, 0);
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
 * it is drawn into as the Tile4 R16_UNORM target instead.
 */
static void
xe_depth_words_surface(
	const struct xe_gfx_image *image,
	struct xe_gfx_surface *surface)
{
	/* Every word of the slice (of the depth plane, before a stencil plane), the surface's address kept. */
	surface->format = VK_FORMAT_R32_SFLOAT;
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
 * A D32 clear writes the depth value through an R32_FLOAT view of the
 * attachment's slice (xe_depth_words_surface()): every word gets the same
 * value, so the depth buffer's tiling does not matter.  A D16 clear draws
 * the depth into the Tile4 R16_UNORM surface of the attachment.
 * XXX: the stencil value is not written, and the whole attachment is
 * cleared, not the render area.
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

	/* Takes the value: D32 through the R32_FLOAT view, D16 as the target's colour, or the four colour words. */
	kern_memset(words, 0, sizeof(words));
	if (op->u.begin.clear_is_depth[index] != 0U &&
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
	 * A D32 rectangle covering the attachment fills the words of its whole
	 * slice, padding included, as the pass begin does; a smaller one, and
	 * any D16 one, is drawn into the Tile4 R32_FLOAT or R16_UNORM
	 * surface of the depth buffer with the depth as the colour.
	 */
	if (op->u.clear_attachment.is_depth != 0U &&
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
	uint64_t slice_bytes;
	uint32_t buffer_format;
	uint32_t texel_bytes;
	uint32_t first_slice;
	uint32_t slice_count;
	uint32_t slice;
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
	error = xe_image_plane_surface(image, plane, region->imageSubresource.mipLevel, first_slice, &image_surface);
	if (error != 0)
		return EINVAL;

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

	/* Refuses a region that runs past the end of the buffer. */
	slice_bytes = image_rows * row_pixels * texel_bytes;
	needed = (uint64_t)(slice_count - 1U) * slice_bytes +
	    ((uint64_t)(region->imageExtent.height - 1U) * row_pixels + region->imageExtent.width) * texel_bytes;
	if (region->bufferOffset > buffer->size)
		return EINVAL;
	if (needed > buffer->size - region->bufferOffset)
		return EINVAL;

	/* Describes the buffer region as a linear surface of the image's format. */
	buffer_surface.va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + region->bufferOffset);
	buffer_surface.width = region->imageExtent.width;
	buffer_surface.height = region->imageExtent.height;
	buffer_surface.pitch = (uint32_t)(row_pixels * texel_bytes);
	buffer_surface.format = buffer_format;
	buffer_surface.tiled = 0U;
	if (buffer_surface.va == 0U)
		return EINVAL;

	/* The whole buffer surface is the region. */
	buffer_rect.x = 0;
	buffer_rect.y = 0;
	buffer_rect.w = region->imageExtent.width;
	buffer_rect.h = region->imageExtent.height;

	/* The image rectangle is the region at its offset. */
	image_rect.x = region->imageOffset.x;
	image_rect.y = region->imageOffset.y;
	image_rect.w = region->imageExtent.width;
	image_rect.h = region->imageExtent.height;

	/* Copies each slice in the direction the operation names, the buffer a slice further each time. */
	for (slice = 0U; slice < slice_count; slice++) {
		/* Describes the slice, and moves the buffer to its rows. */
		if (slice != 0U) {
			error = xe_image_plane_surface(image, plane, region->imageSubresource.mipLevel, first_slice + slice, &image_surface);
			if (error != 0)
				return EINVAL;
			image_surface.format = drv_xe_gfx_copy_format(image_surface.format);
			buffer_surface.va += slice_bytes;
		}

		/* Copies the slice. */
		if (op->kind == XE_GFX_OP_COPY_BUFFER_TO_IMAGE) {
			error = drv_xe_gfx_rect(session, &image_surface, &image_rect, &buffer_surface, &buffer_rect, NULL, 0);
		} else {
			error = drv_xe_gfx_rect(session, &buffer_surface, &buffer_rect, &image_surface, &image_rect, NULL, 0);
		}

		/* Reports why the copy failed. */
		if (error != 0)
			return error;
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

/* Copies one plane of a vkCmdCopyImage region, slice by slice. */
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
	uint32_t src_slice;
	uint32_t dst_slice;
	uint32_t slice_count;
	uint32_t slice;
	int error;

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

		/* Copies the slice. */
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
 * Turns a draw the path refused before any of it ran into a skipped draw:
 * EINVAL or ENOTSUP with no batch sent to the GPU during the draw (the
 * refused draw was taken back out of the batch, or never went in) leaves
 * the draw out and lets the command buffer go on, so the operations
 * around it run and the session is not lost for one draw it cannot do.
 * The refusal was logged where it was made.  Any other error, or one after
 * a batch went to the GPU during the draw, is returned as it is.
 */
static int
xe_draw_refusal_skipped(
	const struct xe_vk_session *session,
	uint64_t sends,
	int error)
{
	/* A refusal of the draw alone: left out. */
	if ((error == EINVAL || error == ENOTSUP) && session->gpu_sends == sends) {
		kern_logf("xe: vk: the refused draw is left out; the command buffer goes on\n");
		return 0;
	}

	/* Succeeded: the draw's own result. */
	return error;
}

/*
 * Fills a rectangle of an image's surface with four words.
 *
 * Every image the executor lays out has one sample, so the surface is the
 * whole of what the rectangle covers.
 */
static int
xe_fill_samples(
	struct xe_vk_session *session,
	const struct xe_gfx_image *image,
	const struct xe_gfx_surface *surface,
	const struct xe_gfx_rect *rect,
	const uint32_t words[4])
{
	int error;

	UNUSED_PARAMETER(image);

	/* Fills the surface. */
	error = drv_xe_gfx_rect(session, surface, rect, NULL, NULL, words, 0);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is filled. */
	return 0;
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
