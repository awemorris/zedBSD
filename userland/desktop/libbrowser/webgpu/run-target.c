/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VkRenderPasses of a run: one for each way the attachments of a pass are
 * formed, begin, end and lie in memory, so that the same way gives the same
 * one.  The run keeps them in the order they were used in and destroys the one
 * used longest ago past WEBGPU_RUN_PASSES_MOST.
 *
 * A pass has one subpass.  Its attachments are the color ones that are there,
 * then the resolve ones, then the depth-stencil one; each begins and ends in
 * the layout it is drawn in, and there are no subpass dependencies, for the
 * barriers of webgpu_run_enter order the work around a pass.
 */

#include "webgpu/run-internal.h"

#include "webgpu/format.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most attachments of a pass: each color target and its resolve, and the depth-stencil one. */
#define RUN_ATTACHMENTS_MOST	(WEBGPU_COLOR_TARGETS_MOST * 2U + 1U)

/* One VkRenderPass the run has made and what it was made of, on the run's list, the one used last first. */
struct webgpu_run_pass {
	struct webgpu_run_pass *next, *previous;
	struct webgpu_run_target target;
	VkRenderPass pass;
};

static struct webgpu_run_pass *run_target_find(const struct webgpu_run *run, const struct webgpu_run_target *target);
static int run_target_create(struct webgpu_run *run, const struct webgpu_run_target *target, VkRenderPass *made);
static void run_target_describe(VkAttachmentDescription *described, VkFormat format, VkSampleCountFlagBits samples, VkImageLayout layout);
static void run_target_link(struct webgpu_run *run, struct webgpu_run_pass *kept);
static void run_target_unlink(struct webgpu_run *run, struct webgpu_run_pass *kept);
static void run_target_trim(struct webgpu_run *run);

/*
 * Gives the VkRenderPass of a way of the attachments, made at its first use.
 * Returns 0, ENOMEM, ENOTSUP or EIO.  A send may happen, so the command buffer
 * is asked for again after this.
 */
int
webgpu_run_target_pass(
	struct webgpu_run *run,
	const struct webgpu_run_target *target,
	VkRenderPass *pass)
{
	struct webgpu_run_pass *kept;
	int error;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* One made already serves and becomes the one used last. */
	kept = run_target_find(run, target);
	if (kept != NULL) {
		run_target_unlink(run, kept);
		run_target_link(run, kept);
		*pass = kept->pass;
		return 0;
	}

	/* The record of the new one. */
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	memcpy(&kept->target, target, sizeof(kept->target));

	/* The pass itself. */
	error = run_target_create(run, target, &kept->pass);
	if (error != 0) {
		free(kept);
		return error;
	}

	/* Keeps it first, and lets the oldest go past the most. */
	run_target_link(run, kept);
	*pass = kept->pass;
	run_target_trim(run);

	/* Succeeded: the pass is the run's. */
	return 0;
}

/*
 * Fills the way of a pass that has a shape of attachments and neither loads nor
 * stores anything: a pipeline made with its VkRenderPass is compatible with
 * every pass of that shape.
 */
void
webgpu_run_target_plain(
	const struct webgpu_target_layout *targets,
	struct webgpu_run_target *target)
{
	struct webgpu_run_attachment *attachment;
	uint32_t index;

	/* All of it is compared, so it starts zeroed. */
	memset(target, 0, sizeof(*target));
	target->targets.count = targets->count;
	target->targets.depth = targets->depth;
	target->targets.samples = targets->samples;

	/* The color places; one without a target stays zeroed. */
	for (index = 0U; index < targets->count; index++) {
		target->targets.formats[index] = targets->formats[index];
		if (targets->formats[index] == WEBGPU_FORMAT_NONE)
			continue;

		attachment = &target->colors[index];
		attachment->load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachment->store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachment->stencil_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachment->stencil_store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachment->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	}

	/* The depth-stencil one. */
	if (targets->depth == WEBGPU_FORMAT_NONE)
		return;

	attachment = &target->depth;
	attachment->load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment->store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment->stencil_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment->stencil_store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

/* Destroys every VkRenderPass of a run; nothing is in flight any more. */
void
webgpu_run_targets_close(
	struct webgpu_run *run)
{
	struct webgpu_run_pass *kept;

	/* Each in turn. */
	while (run->passes != NULL) {
		kept = run->passes;
		vkDestroyRenderPass(run->device, kept->pass, NULL);
		run_target_unlink(run, kept);
		free(kept);
	}
}

/* The record of a way made before, or NULL. */
static struct webgpu_run_pass *
run_target_find(
	const struct webgpu_run *run,
	const struct webgpu_run_target *target)
{
	struct webgpu_run_pass *kept;
	int differs;

	/* Looks from the one used last. */
	for (kept = run->passes; kept != NULL; kept = kept->next) {
		differs = memcmp(&kept->target, target, sizeof(kept->target));
		if (differs == 0)
			return kept;
	}

	/* None yet. */
	return NULL;
}

/* Makes the VkRenderPass of a way of the attachments: 0, ENOMEM, ENOTSUP or EIO. */
static int
run_target_create(
	struct webgpu_run *run,
	const struct webgpu_run_target *target,
	VkRenderPass *made)
{
	VkAttachmentDescription attachments[RUN_ATTACHMENTS_MOST];
	VkAttachmentReference colors[WEBGPU_COLOR_TARGETS_MOST];
	VkAttachmentReference resolves[WEBGPU_COLOR_TARGETS_MOST];
	VkAttachmentReference depth;
	VkSubpassDescription subpass;
	VkRenderPassCreateInfo create;
	const struct webgpu_format_info *info;
	const struct webgpu_run_attachment *attachment;
	VkAttachmentDescription *described;
	VkSampleCountFlagBits samples;
	VkFormat format;
	VkResult result;
	uint32_t count;
	uint32_t index;
	uint32_t resolved;

	samples = VK_SAMPLE_COUNT_1_BIT;
	if (target->targets.samples == 4U)
		samples = VK_SAMPLE_COUNT_4_BIT;

	/* The color attachments that are there, in the order of their places; a place without one is unused. */
	memset(colors, 0, sizeof(colors));
	memset(resolves, 0, sizeof(resolves));
	count = 0U;
	for (index = 0U; index < target->targets.count; index++) {
		colors[index].attachment = VK_ATTACHMENT_UNUSED;
		resolves[index].attachment = VK_ATTACHMENT_UNUSED;
		if (target->targets.formats[index] == WEBGPU_FORMAT_NONE)
			continue;

		format = webgpu_run_format(run, (enum webgpu_format)target->targets.formats[index]);
		if (format == VK_FORMAT_UNDEFINED)
			return ENOTSUP;

		attachment = &target->colors[index];
		described = &attachments[count];
		run_target_describe(described, format, samples, attachment->layout);
		described->loadOp = (VkAttachmentLoadOp)attachment->load;
		described->storeOp = (VkAttachmentStoreOp)attachment->store;
		colors[index].attachment = count;
		colors[index].layout = attachment->layout;
		count++;
	}

	/* The resolve attachments, of one sample, which the pass writes whole. */
	resolved = 0U;
	for (index = 0U; index < target->targets.count; index++) {
		attachment = &target->colors[index];
		if (target->targets.formats[index] == WEBGPU_FORMAT_NONE || attachment->resolved == 0U)
			continue;

		format = webgpu_run_format(run, (enum webgpu_format)target->targets.formats[index]);
		described = &attachments[count];
		run_target_describe(described, format, VK_SAMPLE_COUNT_1_BIT, attachment->resolve_layout);
		described->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		resolves[index].attachment = count;
		resolves[index].layout = attachment->resolve_layout;
		resolved = 1U;
		count++;
	}

	/* The depth-stencil attachment; an aspect the format has not is neither loaded nor stored. */
	memset(&depth, 0, sizeof(depth));
	if (target->targets.depth != WEBGPU_FORMAT_NONE) {
		format = webgpu_run_format(run, (enum webgpu_format)target->targets.depth);
		if (format == VK_FORMAT_UNDEFINED)
			return ENOTSUP;

		info = webgpu_format_info((enum webgpu_format)target->targets.depth);
		attachment = &target->depth;
		described = &attachments[count];
		run_target_describe(described, format, samples, attachment->layout);
		if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U) {
			described->loadOp = (VkAttachmentLoadOp)attachment->load;
			described->storeOp = (VkAttachmentStoreOp)attachment->store;
		}
		if ((info->aspects & WEBGPU_ASPECT_STENCIL) != 0U) {
			described->stencilLoadOp = (VkAttachmentLoadOp)attachment->stencil_load;
			described->stencilStoreOp = (VkAttachmentStoreOp)attachment->stencil_store;
		}

		depth.attachment = count;
		depth.layout = attachment->layout;
		count++;
	}

	/* The one subpass. */
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = target->targets.count;
	subpass.pColorAttachments = colors;
	if (resolved != 0U)
		subpass.pResolveAttachments = resolves;
	if (target->targets.depth != WEBGPU_FORMAT_NONE)
		subpass.pDepthStencilAttachment = &depth;

	/* The pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	create.attachmentCount = count;
	create.pAttachments = attachments;
	create.subpassCount = 1U;
	create.pSubpasses = &subpass;
	result = vkCreateRenderPass(run->device, &create, NULL, made);
	if (result != VK_SUCCESS) {
		*made = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* Succeeded: the pass is made. */
	return 0;
}

/* Describes an attachment that begins and ends in one layout and keeps nothing of its contents. */
static void
run_target_describe(
	VkAttachmentDescription *described,
	VkFormat format,
	VkSampleCountFlagBits samples,
	VkImageLayout layout)
{
	memset(described, 0, sizeof(*described));
	described->format = format;
	described->samples = samples;
	described->loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	described->storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	described->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	described->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	described->initialLayout = layout;
	described->finalLayout = layout;
}

/* Puts a record first on the run's list. */
static void
run_target_link(
	struct webgpu_run *run,
	struct webgpu_run_pass *kept)
{
	kept->previous = NULL;
	kept->next = run->passes;
	if (run->passes != NULL)
		run->passes->previous = kept;
	run->passes = kept;
	run->pass_count++;
}

/* Takes a record off the run's list. */
static void
run_target_unlink(
	struct webgpu_run *run,
	struct webgpu_run_pass *kept)
{
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->passes = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;
	run->pass_count--;
}

/* Lets the passes used longest ago go while there are more than the most; the batches that use them finish first. */
static void
run_target_trim(
	struct webgpu_run *run)
{
	struct webgpu_run_pass *kept;

	/* The oldest is the last on the list. */
	while (run->pass_count > WEBGPU_RUN_PASSES_MOST) {
		kept = run->passes;
		while (kept->next != NULL)
			kept = kept->next;

		run_target_unlink(run, kept);
		webgpu_run_retire(run, WEBGPU_RETIRED_RENDER_PASS, (uint64_t)kept->pass, NULL);
		free(kept);
	}
}
