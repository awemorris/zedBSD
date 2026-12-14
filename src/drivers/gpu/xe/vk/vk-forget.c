/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a session's objects let go of when one of them is destroyed (see
 * vk-forget.h).
 *
 * Each holder is found by a walk of the session's objects of its kind
 * (drv_xe_vk_object_each, under the table's lock); a walk only clears the
 * holder's pointer, so it takes no other lock and frees nothing.
 */

#include "vk-forget.h"
#include "vk-object.h"

#include <kern/klog.h>

#include <stddef.h>
#include <stdint.h>

/*
 * An object being destroyed and how many holders let go of it, for one
 * walk of the holders of one kind.  It lives on the stack of the destroy.
 */
struct forget_walk {
	const void *object;
	unsigned count;

	/* How many descriptors name the views a walk of an image's views left without their image. */
	uint64_t set_names;
};

static void forget_buffer_view_buffer(void *holder, void *argument);
static void forget_view_image(void *holder, void *argument);
static void forget_set(void *holder, void *argument);
static void forget_set_orphans(void *holder, void *argument);
static struct xe_gfx_descriptor *forget_set_descriptor(struct xe_gfx_dset *set, uint32_t index);
static void forget_framebuffer(void *holder, void *argument);
static void forget_framebuffer_orphans(void *holder, void *argument);
static unsigned forget_kind(struct xe_vk_session *session, enum xe_vk_object_kind kind, void (*visit)(void *holder, void *argument), const void *object);
static uint64_t forget_views_of_image(struct xe_vk_session *session, const void *image);
static uint32_t forget_set_names(enum xe_vk_object_kind kind, const void *object);

/*
 * Lets every holder of an object of the session go of it, before the
 * object is freed.
 *
 * A buffer leaves its buffer views, the sets that name it and the command
 * buffers that recorded it; an image leaves its views (which then keep no
 * image, and are let go of by the sets and framebuffers that name them)
 * and the command buffers; a view, a buffer view or a sampler leaves the
 * sets (a view the framebuffers too); a set, a pipeline, a render pass, a
 * framebuffer or a query pool leaves the command buffers that recorded it.
 * Any other kind is named by nothing.
 *
 * The descriptor sets are walked only for an object some descriptor names
 * (set_names), and for an image only when a view it leaves without its
 * image is named: a browser creates and destroys such objects many times
 * a frame, and walking every set of the session at each destroy cost more
 * than the drawing.
 *
 * Nothing is logged.  Vulkan lets an application destroy an object while a
 * descriptor set, a framebuffer or a command buffer that is not pending
 * still names it: the holder becomes invalid and must not be used again
 * (Vulkan 1.3, "Object Lifetime"; VkCommandBuffer "Invalid State"), which
 * is what letting go of the object does here.  Only destroying what a
 * pending submission still uses breaks the rules, and the executor runs a
 * submission's batch to its end before the stream's next command is
 * decoded (drv_xe_gfx_batch_run), so no submission of the session is
 * pending when a destroy is decoded.
 */
void
drv_xe_gfx_forget(
	struct xe_vk_session *session,
	enum xe_vk_object_kind kind,
	void *object)
{
	uint32_t set_names;
	uint64_t views_named;

	/* Nothing named. */
	if (object == NULL)
		return;

	/* How many descriptors name it: none means no set to walk. */
	set_names = forget_set_names(kind, object);

	/* Each kind's holders. */
	switch (kind) {
	case XE_VK_OBJ_BUFFER:
		(void)forget_kind(session, XE_VK_OBJ_BUFFER_VIEW, forget_buffer_view_buffer, object);
		if (set_names != 0U)
			(void)forget_kind(session, XE_VK_OBJ_DESCRIPTOR_SET, forget_set, object);
		(void)drv_xe_gfx_command_forget(session, object);
		break;
	case XE_VK_OBJ_IMAGE:
		/* Its views keep no image; the sets (when they name such a view) and framebuffers that name one let go of it. */
		views_named = forget_views_of_image(session, object);
		if (views_named != 0U)
			(void)forget_kind(session, XE_VK_OBJ_DESCRIPTOR_SET, forget_set_orphans, NULL);
		(void)forget_kind(session, XE_VK_OBJ_FRAMEBUFFER, forget_framebuffer_orphans, NULL);
		(void)drv_xe_gfx_command_forget(session, object);
		break;
	case XE_VK_OBJ_IMAGE_VIEW:
		if (set_names != 0U)
			(void)forget_kind(session, XE_VK_OBJ_DESCRIPTOR_SET, forget_set, object);
		(void)forget_kind(session, XE_VK_OBJ_FRAMEBUFFER, forget_framebuffer, object);
		break;
	case XE_VK_OBJ_BUFFER_VIEW:
	case XE_VK_OBJ_SAMPLER:
		if (set_names != 0U)
			(void)forget_kind(session, XE_VK_OBJ_DESCRIPTOR_SET, forget_set, object);
		break;
	case XE_VK_OBJ_DESCRIPTOR_SET:
	case XE_VK_OBJ_PIPELINE:
	case XE_VK_OBJ_RENDER_PASS:
	case XE_VK_OBJ_FRAMEBUFFER:
	case XE_VK_OBJ_QUERY_POOL:
		(void)drv_xe_gfx_command_forget(session, object);
		break;
	default:
		/* Named by nothing (a set copies its layout when it is allocated). */
		break;
	}
}

/*
 * Finds a live image view of the session by its identity: NULL for an
 * unknown one, and for one whose image was destroyed (it keeps no image,
 * and nothing may name it again).
 */
struct xe_gfx_view *
drv_xe_gfx_view_lookup(
	struct xe_vk_session *session,
	uint64_t identity)
{
	struct xe_gfx_view *view;

	/* The view. */
	view = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE_VIEW, identity);
	if (view == NULL)
		return NULL;

	/* One without its image is as good as gone. */
	if (view->image == NULL) {
		kern_logf("xe: vk: an image view whose image was destroyed is named again; it is taken as unknown\n");
		return NULL;
	}

	/* Succeeded: the view. */
	return view;
}

/*
 * Tells whether a recorded operation names an object: a buffer, an image,
 * a descriptor set, a pipeline, a render pass, a framebuffer or a query
 * pool it was recorded with.  Returns 1 when it does, 0 otherwise (a video
 * operation names its own record alone).
 */
int
drv_xe_gfx_op_names(
	const struct xe_gfx_op *op,
	const void *object)
{
	/* Each kind's objects. */
	switch (op->kind) {
	case XE_GFX_OP_COPY_BUFFER_TO_IMAGE:
	case XE_GFX_OP_COPY_IMAGE_TO_BUFFER:
		if (op->u.copy.buffer == object)
			return 1;
		if (op->u.copy.image == object)
			return 1;
		break;
	case XE_GFX_OP_COPY_IMAGE:
	case XE_GFX_OP_RESOLVE_IMAGE:
		if (op->u.image_copy.src == object)
			return 1;
		if (op->u.image_copy.dst == object)
			return 1;
		break;
	case XE_GFX_OP_BLIT_IMAGE:
		if (op->u.blit.src == object)
			return 1;
		if (op->u.blit.dst == object)
			return 1;
		break;
	case XE_GFX_OP_CLEAR_IMAGE:
		if (op->u.clear_image.image == object)
			return 1;
		break;
	case XE_GFX_OP_BEGIN_PASS:
		if (op->u.begin.pass == object)
			return 1;
		if (op->u.begin.framebuffer == object)
			return 1;
		break;
	case XE_GFX_OP_BIND_PIPELINE:
		if (op->u.pipeline == object)
			return 1;
		break;
	case XE_GFX_OP_BIND_VERTEX_BUFFER:
		if (op->u.vertex.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_BIND_DESCRIPTOR_SET:
		if (op->u.descriptor.dset == object)
			return 1;
		break;
	case XE_GFX_OP_BIND_INDEX_BUFFER:
		if (op->u.index.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_DISPATCH_INDIRECT:
		if (op->u.dispatch_indirect.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_COPY_BUFFER:
		if (op->u.buffer_copy.src == object)
			return 1;
		if (op->u.buffer_copy.dst == object)
			return 1;
		break;
	case XE_GFX_OP_QUERY_BEGIN:
	case XE_GFX_OP_QUERY_END:
	case XE_GFX_OP_QUERY_RESET:
	case XE_GFX_OP_WRITE_TIMESTAMP:
		if (op->u.query.pool == object)
			return 1;
		break;
	case XE_GFX_OP_COPY_QUERY_RESULTS:
		if (op->u.query_copy.pool == object)
			return 1;
		if (op->u.query_copy.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_CLEAR_DEPTH_IMAGE:
		if (op->u.clear_depth.image == object)
			return 1;
		break;
	case XE_GFX_OP_DRAW_INDIRECT:
		if (op->u.draw_indirect.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_FILL_BUFFER:
	case XE_GFX_OP_UPDATE_BUFFER:
		if (op->u.fill.buffer == object)
			return 1;
		break;
	case XE_GFX_OP_VIDEO_BEGIN:
	case XE_GFX_OP_VIDEO_CONTROL:
	case XE_GFX_OP_VIDEO_DECODE:
	case XE_GFX_OP_VIDEO_ENCODE:
	case XE_GFX_OP_VIDEO_END:
		/*
		 * A video operation's record holds the identities of its session,
		 * parameters, buffer and pictures, not pointers; they are looked
		 * up when the submission runs, so a destroyed object is simply
		 * not found then and nothing is left to let go of.
		 */
		break;
	default:
		/* The other operations name no object. */
		break;
	}

	/* Succeeded: the operation does not name it. */
	return 0;
}

/* Lets a buffer view of the buffer being destroyed go of it (it then reads nothing). */
static void
forget_buffer_view_buffer(
	void *holder,
	void *argument)
{
	struct xe_gfx_buffer_view *view;
	struct forget_walk *walk;

	/* Only a view of that buffer. */
	view = holder;
	walk = argument;
	if (view->buffer != walk->object)
		return;

	/* No buffer from here on. */
	view->buffer = NULL;
	walk->count++;
}

/* Lets a view of the image being destroyed go of it: it keeps no image. */
static void
forget_view_image(
	void *holder,
	void *argument)
{
	struct xe_gfx_view *view;
	struct forget_walk *walk;

	/* Only a view of that image. */
	view = holder;
	walk = argument;
	if (view->image != walk->object)
		return;

	/* No image from here on; the sets that name it will let go of it. */
	view->image = NULL;
	walk->count++;
	walk->set_names += view->set_names;
}

/* Lets a descriptor set go of the view, buffer view, sampler or buffer being destroyed, in every descriptor. */
static void
forget_set(
	void *holder,
	void *argument)
{
	struct xe_gfx_descriptor *descriptor;
	struct xe_gfx_dset *set;
	struct forget_walk *walk;
	uint32_t index;
	int named;

	/* Each descriptor (every binding's every element) that names it lets go of it. */
	set = holder;
	walk = argument;
	named = 0;
	for (index = 0U; index < XE_GFX_MAX_BINDINGS + set->extra_total; index++) {
		descriptor = forget_set_descriptor(set, index);

		/* A view. */
		if ((const void *)descriptor->view == walk->object) {
			descriptor->view = NULL;
			named = 1;
		}

		/* A buffer view. */
		if ((const void *)descriptor->texel == walk->object) {
			descriptor->texel = NULL;
			named = 1;
		}

		/* A sampler. */
		if ((const void *)descriptor->sampler == walk->object) {
			descriptor->sampler = NULL;
			named = 1;
		}

		/* A buffer. */
		if ((const void *)descriptor->buffer == walk->object) {
			descriptor->buffer = NULL;
			named = 1;
		}
	}

	/* One more set that named it. */
	if (named)
		walk->count++;
}

/* Lets a descriptor set go of every view it names that keeps no image (its image was destroyed). */
static void
forget_set_orphans(
	void *holder,
	void *argument)
{
	struct xe_gfx_descriptor *descriptor;
	struct xe_gfx_dset *set;
	struct forget_walk *walk;
	uint32_t index;
	int named;

	/* Each descriptor with such a view lets go of it. */
	set = holder;
	walk = argument;
	named = 0;
	for (index = 0U; index < XE_GFX_MAX_BINDINGS + set->extra_total; index++) {
		descriptor = forget_set_descriptor(set, index);
		if (descriptor->view == NULL)
			continue;
		if (descriptor->view->image != NULL)
			continue;

		/* The view, which lives on, is named by one descriptor fewer. */
		if (descriptor->view->set_names != 0U)
			descriptor->view->set_names--;
		descriptor->view = NULL;
		named = 1;
	}

	/* One more set that named one. */
	if (named)
		walk->count++;
}

/*
 * Gives a set's descriptor by a flat number: the bindings' first elements
 * (slots) from 0, then the other elements kept behind the set.
 */
static struct xe_gfx_descriptor *
forget_set_descriptor(
	struct xe_gfx_dset *set,
	uint32_t index)
{
	/* A binding's first element. */
	if (index < XE_GFX_MAX_BINDINGS)
		return &set->slots[index];

	/* Succeeded: one of the other elements. */
	return &set->extra[index - XE_GFX_MAX_BINDINGS];
}

/* Lets a framebuffer go of the view being destroyed, in every attachment. */
static void
forget_framebuffer(
	void *holder,
	void *argument)
{
	struct xe_gfx_framebuffer *framebuffer;
	struct forget_walk *walk;
	uint32_t index;
	int named;

	/* Each attachment that names it has no view. */
	framebuffer = holder;
	walk = argument;
	named = 0;
	for (index = 0U; index < XE_GFX_MAX_ATTACHMENTS; index++) {
		if ((const void *)framebuffer->views[index] != walk->object)
			continue;
		framebuffer->views[index] = NULL;
		named = 1;
	}

	/* One more framebuffer that named it. */
	if (named)
		walk->count++;
}

/* Lets a framebuffer go of every view it names that keeps no image (its image was destroyed). */
static void
forget_framebuffer_orphans(
	void *holder,
	void *argument)
{
	struct xe_gfx_framebuffer *framebuffer;
	struct forget_walk *walk;
	uint32_t index;
	int named;

	/* Each attachment with such a view has no view. */
	framebuffer = holder;
	walk = argument;
	named = 0;
	for (index = 0U; index < XE_GFX_MAX_ATTACHMENTS; index++) {
		if (framebuffer->views[index] == NULL)
			continue;
		if (framebuffer->views[index]->image != NULL)
			continue;
		framebuffer->views[index] = NULL;
		named = 1;
	}

	/* One more framebuffer that named one. */
	if (named)
		walk->count++;
}

/* Walks the session's objects of one kind with a visit about an object; reports how many let go of it. */
static unsigned
forget_kind(
	struct xe_vk_session *session,
	enum xe_vk_object_kind kind,
	void (*visit)(void *holder, void *argument),
	const void *object)
{
	struct forget_walk walk;

	/* The walk, under the table's lock. */
	walk.object = object;
	walk.count = 0U;
	walk.set_names = 0U;
	drv_xe_vk_object_each(session, kind, visit, &walk);

	/* Succeeded: how many holders let go. */
	return walk.count;
}

/*
 * Lets every view of an image being destroyed go of it; reports how many
 * descriptors name those views (the sets then have views to let go of).
 */
static uint64_t
forget_views_of_image(
	struct xe_vk_session *session,
	const void *image)
{
	struct forget_walk walk;

	/* The walk of the views, under the table's lock. */
	walk.object = image;
	walk.count = 0U;
	walk.set_names = 0U;
	drv_xe_vk_object_each(session, XE_VK_OBJ_IMAGE_VIEW, forget_view_image, &walk);

	/* Succeeded: how many descriptors name the views it left without their image. */
	return walk.set_names;
}

/* Reports how many descriptors of the session's sets name an object of a kind a set can name; 0 for another kind. */
static uint32_t
forget_set_names(
	enum xe_vk_object_kind kind,
	const void *object)
{
	/* The count each kind a descriptor names keeps. */
	switch (kind) {
	case XE_VK_OBJ_BUFFER:
		return ((const struct xe_gfx_buffer *)object)->set_names;
	case XE_VK_OBJ_IMAGE_VIEW:
		return ((const struct xe_gfx_view *)object)->set_names;
	case XE_VK_OBJ_BUFFER_VIEW:
		return ((const struct xe_gfx_buffer_view *)object)->set_names;
	case XE_VK_OBJ_SAMPLER:
		return ((const struct xe_gfx_sampler *)object)->set_names;
	default:
		break;
	}

	/* Succeeded: no descriptor names an object of another kind. */
	return 0U;
}
