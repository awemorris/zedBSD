/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Immutable single-subpass pass and framebuffer owners bind draw preparation to the exact native targets. */
#ifndef KERN_DRIVERS_GPU_BCM2711_VULKAN_TARGET_H
#define KERN_DRIVERS_GPU_BCM2711_VULKAN_TARGET_H

#include "drivers/gpu/videocore/vk/vulkan-input.h"

#define BCM2711_VULKAN_PASS_DEPENDENCIES 4U

/* The most colour attachments a subpass draws into (the fragment outputs' locations 0 to 3). */
#define BCM2711_VULKAN_PASS_COLOURS 4U

/*
 * The most attachments a pass has: its colour attachments and their
 * resolve attachments, and a depth/stencil one and its resolve attachment.
 */
#define BCM2711_VULKAN_PASS_ATTACHMENTS (BCM2711_VULKAN_PASS_COLOURS * 2U + 2U)

/* The most views a multiview subpass renders (maxMultiviewViewCount): view masks of bits 0 to 7. */
#define BCM2711_VULKAN_VIEWS 8U

/*
 * One single-subpass pass retains its device and exact attachment lifecycle until dependent pipelines and targets retire.
 *
 * The subpass's colour slots are its colour attachment references, which
 * the fragment outputs' locations name: colour_count of them (none for a
 * depth-only pass), each used or not (VK_ATTACHMENT_UNUSED), with the
 * description of the attachment a used one names and that attachment's
 * index.  A pass with depth set also has a depth/stencil attachment (D24S8,
 * X8_D24, D16 or D32_SFLOAT) at depth_attachment, which the subpass uses.
 * The subpass names every attachment once.  Every attachment has samples
 * samples a pixel (1 or 4) but a resolve's: a pass of four samples with
 * depth_resolve set (from vkCreateRenderPass2) also stores sample 0 of its
 * depth/stencil attachment, both aspects of a D24S8 one, into the
 * attachment of one sample in its format at depth_resolve_attachment.
 * In a pass of four samples, a colour slot with colour_resolve set (7.1
 * only) also resolves the slot's attachment at the end of the subpass into
 * the attachment of one sample in its format at
 * colour_resolve_attachment, described by colour_resolved (the subpass's
 * pResolveAttachments).
 *
 * view_mask is the subpass's views under multiview (bit n: view n, drawn
 * into layer n of each attachment's view), zero for a pass of one view.
 *
 * The subpass's input attachments are the attachments it reads at its own
 * pixel as images: bit n of input_mask is attachment n, and of input_only
 * the attachments it names only as inputs (not drawn into), which a
 * framebuffer holds a view of apiece, each from input_initial before the
 * pass to input_final after it.  input_layout is the layout the subpass
 * reads each in; colour_subpass_layout and depth_subpass_layout the layout
 * it uses each colour slot's attachment and its depth/stencil one in.
 */
struct bcm2711_vulkan_pass {
	struct bcm2711_vulkan_input_owner owner;
	uint32_t attachment_count;
	uint32_t samples;
	uint32_t colour_count;
	bool colour_used[BCM2711_VULKAN_PASS_COLOURS];
	VkAttachmentDescription colours[BCM2711_VULKAN_PASS_COLOURS];
	uint32_t colour_attachment[BCM2711_VULKAN_PASS_COLOURS];
	bool colour_resolve[BCM2711_VULKAN_PASS_COLOURS];
	VkAttachmentDescription colour_resolved[BCM2711_VULKAN_PASS_COLOURS];
	uint32_t colour_resolve_attachment[BCM2711_VULKAN_PASS_COLOURS];
	bool depth;
	VkAttachmentDescription depth_stencil;
	uint32_t depth_attachment;
	bool depth_resolve;
	VkAttachmentDescription depth_resolved;
	uint32_t depth_resolve_attachment;
	/*
	 * The subpass's input attachments: bit n of input_mask is attachment n,
	 * of input_only those the subpass names only as inputs; the layout the
	 * subpass reads each in (input_layout), and an input-only one's layouts
	 * before and after the pass.
	 */
	uint32_t input_mask;
	uint32_t input_only;
	VkImageLayout input_layout[BCM2711_VULKAN_PASS_ATTACHMENTS];
	VkImageLayout input_initial[BCM2711_VULKAN_PASS_ATTACHMENTS];
	VkImageLayout input_final[BCM2711_VULKAN_PASS_ATTACHMENTS];
	/* The layout the subpass uses each colour slot's attachment, and the depth/stencil one's, in. */
	VkImageLayout colour_subpass_layout[BCM2711_VULKAN_PASS_COLOURS];
	VkImageLayout depth_subpass_layout;
	uint32_t view_mask;
	uint32_t count;
	VkSubpassDependency dependencies[BCM2711_VULKAN_PASS_DEPENDENCIES];
};

/*
 * One framebuffer retains its pass and attachment views independently of their public handles and memory identities.
 *
 * colours holds the view of each of the pass's colour slots (NULL for an
 * unused one), resolves the view each colour slot is resolved into
 * (NULL for a slot that resolves nothing), and depth the depth/stencil
 * attachment's view when the pass has one, otherwise NULL, and
 * depth_resolve the view its depth/stencil attachment is resolved into
 * when the pass resolves it, otherwise NULL; each is retained.  inputs
 * holds, by attachment index, the view of each attachment the pass names
 * only as an input (NULL for the others), also retained.
 */
struct bcm2711_vulkan_framebuffer {
	struct bcm2711_vulkan_input_owner owner;
	struct bcm2711_vulkan_object *colours[BCM2711_VULKAN_PASS_COLOURS];
	struct bcm2711_vulkan_object *resolves[BCM2711_VULKAN_PASS_COLOURS];
	struct bcm2711_vulkan_object *depth;
	struct bcm2711_vulkan_object *depth_resolve;
	/* The view of each attachment the pass names only as an input (by attachment index), retained; NULL for the others. */
	struct bcm2711_vulkan_object *inputs[BCM2711_VULKAN_PASS_ATTACHMENTS];
	uint32_t width;
	uint32_t height;
};

int bcm2711_vulkan_target_dispatch(struct bcm2711_vulkan_session *session, uint32_t opcode, uint32_t requested, struct i915_wire_reader *reader, struct i915_wire_writer *reply, int *handled);
int bcm2711_vulkan_pass_compatible(const struct bcm2711_vulkan_pass *first, const struct bcm2711_vulkan_pass *second);

#endif
