/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the depth and stencil operations a subpass of the
 * GHCI Vulkan driver begins with (subpass_begin of
 * src/drivers/gpu/ghci/vk/vk-execute.c).
 *
 * Vulkan ignores the stencil's load operation of a format without
 * stencil, and a command processor may write the whole texel for a
 * stencil clear, so neither the render pass description nor the packet may
 * ask for one then.  A format with stencil keeps every operation.
 *
 * The driver's file is compiled within the test, to reach the static
 * function; what the test does not call is left out or left undefined
 * (tests/ghci-stencil-load-host-test.sh).
 *
 * Values referenced: the Vulkan 1.0 specification (section 8.1,
 * VkAttachmentDescription: stencilLoadOp of a format with a stencil
 * component); lumiere-gpu ghci-1.1.md (section 8.4, the operations'
 * fields: [1:0] depth load, [3:2] depth store, [5:4] stencil load, [7:6]
 * stencil store).
 */

#include "drivers/gpu/ghci/vk/vk-execute.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of temporary memory a pass takes from, and the packets' dwords. */
#define TEST_CHUNK_BYTES 4096U
#define TEST_WORDS 64U

/* The dword of a BEGIN_RENDER_PASS that holds its CLEAR_* bits. */
#define TEST_FLAGS_WORD 8U

/* A depth format and whether it has stencil. */
struct depth_format {
	uint32_t format;
	int stencil;
};

/* The checks that failed, and all of them. */
static unsigned failures;
static unsigned checks;

/* The one object the driver finds: the attachment's view. */
static struct ghci_vk_object view_object;

/* The formats of a depth attachment. */
static const struct depth_format depth_formats[] = {
	{ VK_FORMAT_D16_UNORM, 0 },
	{ VK_FORMAT_X8_D24_UNORM_PACK32, 0 },
	{ VK_FORMAT_D32_SFLOAT, 0 },
	{ VK_FORMAT_D24_UNORM_S8_UINT, 1 },
	{ VK_FORMAT_D32_SFLOAT_S8_UINT, 1 }
};

static void check_begin(const struct depth_format *format, uint32_t depth_load, uint32_t stencil_load, int again);
static void expect(uint32_t got, uint32_t want, const char *what, const struct depth_format *format, uint32_t depth_load, uint32_t stencil_load, int again);

int
main(void)
{
	uint32_t depth_load;
	uint32_t stencil_load;
	size_t index;

	/* Each format and pair of load operations, and each pair of aspects vkCmdClearAttachments clears. */
	for (index = 0U; index < sizeof(depth_formats) / sizeof(depth_formats[0]); index++) {
		for (depth_load = 0U; depth_load <= (uint32_t)VK_ATTACHMENT_LOAD_OP_DONT_CARE; depth_load++) {
			for (stencil_load = 0U; stencil_load <= (uint32_t)VK_ATTACHMENT_LOAD_OP_DONT_CARE; stencil_load++) {
				check_begin(&depth_formats[index], depth_load, stencil_load, 0);
				if (depth_load <= (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR && stencil_load <= (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
					check_begin(&depth_formats[index], depth_load, stencil_load, 1);
			}
		}
	}

	/* The count, last. */
	printf("ghci-stencil-load-host-test: %u passed, %u failed\n", checks - failures, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every operation is as its format says. */
	return 0;
}

/* Finds the attachment's view, whatever the identity. */
struct ghci_vk_object *
ghci_vk_object_find(
	struct ghci_vk_session *session,
	enum ghci_vk_kind kind,
	uint64_t identity)
{
	(void)session;
	(void)identity;

	/* The view alone. */
	if (kind != GHCI_VK_IMAGE_VIEW)
		return NULL;

	/* Succeeded: the view. */
	return &view_object;
}

/*
 * Begins a subpass of one depth attachment and checks what it asks for:
 * with the attachment's operations, or (again) as vkCmdClearAttachments
 * begins it, a CLEAR operation standing for an aspect cleared.
 */
static void
check_begin(
	const struct depth_format *format,
	uint32_t depth_load,
	uint32_t stencil_load,
	int again)
{
	static uint64_t memory[TEST_CHUNK_BYTES / 8U];
	static uint32_t words[TEST_WORDS];
	struct ghci_vk_heap_block block;
	struct ghci_mapping mapping;
	struct ghci_allocation allocation;
	struct ghci_vk_submission submission;
	struct ghci_vk_framebuffer framebuffer;
	struct ghci_vk_render_pass pass;
	struct ghci_vk_subpass subpass;
	struct ghci_vk_pass_references references;
	struct ghci_vk_pass_attachment attachment;
	struct pass_clear clear;
	struct exec *exec;
	uint64_t view_identity;
	uint32_t want_load;
	uint32_t want_ops;
	uint32_t want_flags;

	/* The attachment's view. */
	memset(&view_object, 0, sizeof(view_object));
	view_object.as.image_view.va = 0x100000U;
	view_object.as.image_view.row_pitch = 256U;

	/* A pass of one subpass that has the depth attachment alone. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = format->format;
	attachment.samples = 1U;
	attachment.load = again ? (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD : depth_load;
	attachment.stencil_load = again ? (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD : stencil_load;
	memset(&references, 0, sizeof(references));
	references.resolve[0] = VK_ATTACHMENT_UNUSED;
	references.depth_resolve = VK_ATTACHMENT_UNUSED;
	memset(&subpass, 0, sizeof(subpass));
	subpass.samples = 1U;
	memset(&pass, 0, sizeof(pass));
	pass.subpass_count = 1U;
	pass.subpasses = &subpass;
	pass.references = &references;
	pass.attachment_count = 1U;
	pass.attachments = &attachment;
	view_identity = 1U;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.attachment_count = 1U;
	framebuffer.views = &view_identity;
	framebuffer.width = 16U;
	framebuffer.height = 16U;
	framebuffer.layers = 1U;

	/* A submission with its temporary memory and its packets' room. */
	memset(&mapping, 0, sizeof(mapping));
	mapping.va = 0x200000U;
	memset(&allocation, 0, sizeof(allocation));
	allocation.view = (uint8_t *)memory;
	memset(&block, 0, sizeof(block));
	block.mapping = &mapping;
	block.allocation = &allocation;
	memset(&submission, 0, sizeof(submission));
	submission.chunk_bytes = TEST_CHUNK_BYTES;
	submission.words = words;
	submission.capacity = TEST_WORDS;
	memset(words, 0, sizeof(words));

	/* The conversion, in the pass. */
	exec = calloc(1U, sizeof(*exec));
	if (exec == NULL) {
		failures++;
		return;
	}
	exec->quiet = 1;
	exec->submission = &submission;
	exec->chunk_block = &block;
	exec->pass.active = 1;
	exec->pass.pass = &pass;
	exec->pass.framebuffer = &framebuffer;
	exec->pass.area[2] = 16U;
	exec->pass.area[3] = 16U;

	/* The begin. */
	memset(&clear, 0, sizeof(clear));
	clear.depth = depth_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR;
	clear.stencil = stencil_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR;
	subpass_begin(exec, again ? &clear : NULL);
	expect((uint32_t)exec->error, 0U, "error", format, depth_load, stencil_load, again);

	/* No stencil to clear is loaded; the store operations are STORE (0). */
	want_load = stencil_load;
	if (!format->stencil && want_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
		want_load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
	want_ops = depth_load | (want_load << 4);
	expect(exec->pass.desc.depth_stencil.ops, want_ops, "operations", format, depth_load, stencil_load, again);

	/* The packet's bits; a stencil nobody loads clears with the depth. */
	want_flags = 0U;
	if (depth_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
		want_flags |= GHCI_CLEAR_DEPTH;
	if (want_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
		want_flags |= GHCI_CLEAR_STENCIL;
	if (format->stencil && depth_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR && want_load == (uint32_t)VK_ATTACHMENT_LOAD_OP_DONT_CARE)
		want_flags |= GHCI_CLEAR_STENCIL;
	expect(submission.used, GHCI_DW_BEGIN_RENDER_PASS, "packet's dwords", format, depth_load, stencil_load, again);
	expect(words[TEST_FLAGS_WORD], want_flags, "clear bits", format, depth_load, stencil_load, again);

	/* Done with the conversion. */
	free(exec);
}

/* Counts one check, and says in words what failed. */
static void
expect(
	uint32_t got,
	uint32_t want,
	const char *what,
	const struct depth_format *format,
	uint32_t depth_load,
	uint32_t stencil_load,
	int again)
{
	/* One that holds is only counted. */
	checks++;
	if (got == want)
		return;

	/* The case it is. */
	failures++;
	printf("FAIL %s: format %u, depth load %u, stencil load %u, %s: 0x%x, wanted 0x%x\n",
	       what,
	       (unsigned)format->format,
	       (unsigned)depth_load,
	       (unsigned)stencil_load,
	       again ? "clear in the pass" : "begin",
	       (unsigned)got,
	       (unsigned)want);
}
