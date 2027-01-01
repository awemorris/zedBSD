/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the compositor draws an image of a format without
 * alpha (XRGB, whose fourth byte may hold anything) opaque: the quads are
 * recorded by compose.c into its display list, the list replayed on the
 * host's software Vulkan, and the pixels read back.
 *
 *   opaque  the image, its alpha bytes 0, drawn opaque over a background of
 *           alpha 0, a half or 1: its colour, alpha 1; at one texel a pixel
 *           and stretched (the linear set)
 *   switch  the same image drawn by its alpha, opaque, by its alpha again:
 *           the image's own view where it is drawn by its alpha
 *   punch   the hole the overlay punches (kwl_compose_underlay_punch) keeps
 *           the image's alpha, 0, whichever way the image is drawn
 *   once    the view and each set are made the first time they are used and
 *           no more, and go back when the image is released
 *   short   with the descriptor pool empty the image's own view draws it
 *           and a later draw makes the set
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-opaque-view-host-test.c userland/desktop/wayland/shm.c \
 *    userland/desktop/wayland/compose-bind.c userland/desktop/wayland/draw-list.c \
 *    userland/desktop/wayland/batch.c \
 *    userland/desktop/wayland/secret-log.c -lvulkan -lm -pthread -o <out>
 * VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json <out>
 */

#include "userland/desktop/wayland/compose.c"

#include <stdlib.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The size of the picture drawn into, and of the image. */
#define TARGET_SIZE	16U
#define IMAGE_SIZE	4U

/* The image's colour (premultiplied, its alpha bytes 0), as the bytes B, G, R. */
#define TEXEL_BLUE	30U
#define TEXEL_GREEN	60U
#define TEXEL_RED	90U

/* Stops the run when a Vulkan call fails: nothing after it can be checked. */
#define MUST(call) must((call), #call, __LINE__)

/* The compositor's state the quads are drawn with. */
static struct kwl_server server;
static struct kwl_compose compose;

/* The target drawn into: its pass, image, framebuffer, and the buffer the pixels are read through. */
static VkRenderPass target_pass;
static VkImage target;
static VkImageView target_view;
static VkFramebuffer framebuffer;
static VkBuffer readback;
static VkDeviceMemory readback_memory;
static uint8_t *pixels;

/* The command buffer of one check. */
static VkCommandBuffer command;

/* Set while the descriptor pool is taken to have no set left. */
static int pool_empty;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void must(VkResult result, const char *what, int line);
static void check(int condition, const char *name);
static void setup(void);
static void setup_target(void);
static uint32_t memory_for(uint32_t bits, VkMemoryPropertyFlags wanted);
static void make_image(struct kwl_import *image);
static void draw(const struct kwl_import *image, float background, float size, int punch, uint8_t *out);
static void expect(const char *what, const uint8_t *out, int opaque, int punch, float background);
static void case_alpha_and_opaque(float background, float size);
static void case_punch(void);
static void case_shortage(void);

/*
 * The frame's fence type the compositor asks its OS layer for, which this
 * run does not export.
 */
VkExternalFenceHandleTypeFlagBits
kl_backend_gpu_frame_fence_type(
	void)
{
	/* No export. */
	return (VkExternalFenceHandleTypeFlagBits)0;
}

/*
 * The descriptor pool's allocation, as the compositor calls it: the
 * driver's own unless the pool is taken to be empty (the software driver
 * does not hold a pool to its bound).
 */
VkResult
vkAllocateDescriptorSets(
	VkDevice device,
	const VkDescriptorSetAllocateInfo *info,
	VkDescriptorSet *sets)
{
	PFN_vkAllocateDescriptorSets allocate;

	if (pool_empty)
		return VK_ERROR_OUT_OF_POOL_MEMORY;
	allocate = (PFN_vkAllocateDescriptorSets)vkGetDeviceProcAddr(device, "vkAllocateDescriptorSets");
	return allocate(device, info, sets);
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

/* Nothing secret is on the screen here. */
int
kwl_pointer_hidden(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	static const float backgrounds[3] = { 0.0f, 0.5f, 1.0f };
	unsigned index;

	setup();

	/* One texel a pixel (the nearest sets), then stretched at 150 % (the linear sets). */
	for (index = 0U; index < 3U; index++)
		case_alpha_and_opaque(backgrounds[index], 4.0f);
	server.scale120 = 180U;
	server.pixel_width = TARGET_SIZE;
	server.pixel_height = TARGET_SIZE;
	for (index = 0U; index < 3U; index++)
		case_alpha_and_opaque(backgrounds[index], 10.0f);
	server.scale120 = 0U;
	case_punch();
	case_shortage();

	/* Reports the tally. */
	printf("wayland-opaque-view-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* The same image drawn by its alpha, opaque, and by its alpha again, over one background. */
static void
case_alpha_and_opaque(
	float background,
	float size)
{
	static struct kwl_import image;
	VkImageView view;
	VkDescriptorSet set;
	VkDescriptorSet linear_set;
	uint8_t out[4];
	unsigned spare;
	unsigned made;
	int linear;

	make_image(&image);
	linear = size > 4.0f;
	set = image.set;
	linear_set = image.linear_set;

	/* Drawn by its alpha: its own view, and nothing made. */
	image.draw = KWL_DRAW_ALPHA;
	draw(&image, background, size, 0, out);
	expect("alpha first", out, 0, 0, background);
	check(image.opaque->view == VK_NULL_HANDLE, "no view made while drawn by alpha");

	/* Drawn opaque (XRGB): alpha 1 whatever its bytes hold. */
	image.draw = KWL_DRAW_OPAQUE;
	draw(&image, background, size, 0, out);
	expect("opaque", out, 1, 0, background);
	view = image.opaque->view;
	check(view != VK_NULL_HANDLE, "the opaque view made");
	check((linear ? image.opaque->linear_set : image.opaque->set) != VK_NULL_HANDLE, "the set of its sampler made");
	check((linear ? image.opaque->set : image.opaque->linear_set) == VK_NULL_HANDLE, "no set of the other sampler");

	/* Again by its alpha: its own view once more, its sets unchanged. */
	image.draw = KWL_DRAW_ALPHA;
	draw(&image, background, size, 0, out);
	expect("alpha again", out, 0, 0, background);
	check(image.set == set && image.linear_set == linear_set, "the image's own sets kept");

	/* Opaque again: what was made is used again. */
	image.draw = KWL_DRAW_OPAQUE;
	draw(&image, background, size, 0, out);
	expect("opaque again", out, 1, 0, background);
	check(image.opaque->view == view, "the same view");

	/* Released: the image's two sets and the one made go back. */
	spare = compose.spare_count;
	kwl_host_image_release(&compose, &image);
	made = compose.spare_count - spare;
	check(made == 3U, "three sets given back");
	check(image.opaque == NULL, "the record let go");
}

/*
 * No set left in the pool: the image is drawn by its own view (its alpha
 * bytes written as they are), and once there is one a later draw makes the
 * opaque one.
 */
static void
case_shortage(
	void)
{
	static struct kwl_import image;
	uint8_t out[4];
	unsigned spare;

	make_image(&image);
	image.draw = KWL_DRAW_OPAQUE;

	/* Nothing to have: no set given back, and none from the pool. */
	spare = compose.spare_count;
	compose.spare_count = 0U;
	pool_empty = 1;
	draw(&image, 1.0f, 4.0f, 0, out);
	expect("short of sets", out, 0, 1, 1.0f);
	check(!image.opaque->failed && image.opaque->set == VK_NULL_HANDLE, "not given up");

	/* The pool has sets again: the next draw makes one. */
	pool_empty = 0;
	draw(&image, 1.0f, 4.0f, 0, out);
	expect("a set again", out, 1, 0, 1.0f);
	check(image.opaque->set != VK_NULL_HANDLE, "the set made");
	compose.spare_count = spare;
	kwl_host_image_release(&compose, &image);
}

/* The punched hole keeps the window's alpha, drawn by alpha or opaque. */
static void
case_punch(
	void)
{
	static struct kwl_import image;
	static const enum kwl_draw draws[2] = { KWL_DRAW_ALPHA, KWL_DRAW_OPAQUE };
	uint8_t out[4];
	unsigned index;

	make_image(&image);
	for (index = 0U; index < 2U; index++) {
		image.draw = draws[index];
		draw(&image, 1.0f, 16.0f, 1, out);
		expect(index == 0U ? "punch of an alpha window" : "punch of an opaque window", out, 0, 1, 1.0f);
	}
	check(image.opaque->view == VK_NULL_HANDLE, "the punch makes no view");
	kwl_host_image_release(&compose, &image);
}

/*
 * Draws the image, size plane units square at the top left, over a
 * background of the given alpha, as a window's quad or as the overlay's
 * punch, and gives the pixel (2, 2) as the bytes B, G, R, A.
 */
static void
draw(
	const struct kwl_import *image,
	float background,
	float size,
	int punch,
	uint8_t *out)
{
	static struct kwl_list list;
	static const float uv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkDeviceSize offset;
	VkMemoryBarrier barrier;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	float place[4];

	/* The display list of this draw alone, with nothing bound. */
	kwl_list_reset(&list);
	kwl_compose_bind_forget(&compose);
	if (punch) {
		server.overlay_active = 1;
		server.overlay_below = 1;
		server.overlay_log_x = 0;
		server.overlay_log_y = 0;
		server.overlay_log_w = TARGET_SIZE;
		server.overlay_log_h = TARGET_SIZE;
		kwl_compose_underlay_punch(&server, &list, image, 0, 0, (uint32_t)size, (uint32_t)size, NULL, 0.0f, 0.0f);
	} else {
		place[0] = 0.0f;
		place[1] = 0.0f;
		place[2] = size;
		place[3] = size;
		compose_quad_place(&server, &list, image, place, uv);
	}

	/* The target cleared to the premultiplied background, the list drawn, and the pixels copied out. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(&clear, 0, sizeof(clear));
	clear.color.float32[0] = 0.8f * background;
	clear.color.float32[1] = 0.4f * background;
	clear.color.float32[2] = 0.2f * background;
	clear.color.float32[3] = background;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = target_pass;
	pass.framebuffer = framebuffer;
	pass.renderArea.extent.width = TARGET_SIZE;
	pass.renderArea.extent.height = TARGET_SIZE;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)TARGET_SIZE;
	viewport.height = (float)TARGET_SIZE;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(command, 0U, 1U, &viewport);
	scissor = compose.scissor_now;
	vkCmdSetScissor(command, 0U, 1U, &scissor);
	offset = 0U;
	vkCmdBindVertexBuffers(command, 0U, 1U, &compose.corners, &offset);
	kwl_list_replay(&list, command);
	vkCmdEndRenderPass(command);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = TARGET_SIZE;
	copy.imageExtent.height = TARGET_SIZE;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(command, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1U, &copy);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
	memcpy(out, pixels + (2U * TARGET_SIZE + 2U) * 4U, 4U);
}

/*
 * The pixel wanted: the image's colour with alpha 1 drawn opaque, its
 * colour with its alpha 0 in the punched hole (both replace what is under),
 * or, drawn by its alpha of 0, its colour added to the background.
 */
static void
expect(
	const char *what,
	const uint8_t *out,
	int opaque,
	int punch,
	float background)
{
	static const float under[4] = { 0.2f, 0.4f, 0.8f, 1.0f };
	static const unsigned texel[4] = { TEXEL_BLUE, TEXEL_GREEN, TEXEL_RED, 0U };
	int wanted[4];
	unsigned index;
	char name[128];

	for (index = 0U; index < 4U; index++) {
		wanted[index] = (int)texel[index];
		if (!opaque && !punch)
			wanted[index] += (int)(under[index] * background * 255.0f + 0.5f);
		if (wanted[index] > 255)
			wanted[index] = 255;
	}
	if (opaque)
		wanted[3] = 255;

	snprintf(name, sizeof(name), "%s over %.1f: %u %u %u %u, wanted %d %d %d %d", what, background,
	    out[0], out[1], out[2], out[3], wanted[0], wanted[1], wanted[2], wanted[3]);
	check(abs((int)out[0] - wanted[0]) <= 1 && abs((int)out[1] - wanted[1]) <= 1 &&
	    abs((int)out[2] - wanted[2]) <= 1 && abs((int)out[3] - wanted[3]) <= 1, name);
}

/*
 * A host image of the compositor's (shm.c), every texel the colour with
 * its alpha byte 0, copied into the image the shaders sample.
 */
static void
make_image(
	struct kwl_import *image)
{
	VkCommandBufferBeginInfo begin;
	VkMemoryBarrier barrier;
	VkImageCopy copy;
	VkSubmitInfo submit;
	unsigned char *row;
	uint32_t x;
	uint32_t y;

	memset(image, 0, sizeof(*image));
	MUST(kwl_host_image_create(&compose, IMAGE_SIZE, IMAGE_SIZE, compose.sampler, image));
	for (y = 0U; y < IMAGE_SIZE; y++) {
		row = (unsigned char *)image->map + (size_t)y * image->row_pitch;
		for (x = 0U; x < IMAGE_SIZE; x++) {
			row[x * 4U] = TEXEL_BLUE;
			row[x * 4U + 1U] = TEXEL_GREEN;
			row[x * 4U + 2U] = TEXEL_RED;
			row[x * 4U + 3U] = 0U;
		}
	}

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.layerCount = 1U;
	copy.dstSubresource = copy.srcSubresource;
	copy.extent.width = IMAGE_SIZE;
	copy.extent.height = IMAGE_SIZE;
	copy.extent.depth = 1U;
	vkCmdCopyImage(command, image->staging, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1U, &copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
}

/*
 * The host's software Vulkan, and the compositor's own layouts, sets,
 * samplers and pipelines on it.
 */
static void
setup(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_info;
	VkDeviceQueueCreateInfo queue_info;
	VkDeviceCreateInfo device_info;
	VkCommandBufferAllocateInfo allocate;
	VkQueueFamilyProperties families[16];
	uint32_t count;
	uint32_t index;
	float priority;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance_info, 0, sizeof(instance_info));
	instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_info.pApplicationInfo = &application;
	MUST(vkCreateInstance(&instance_info, NULL, &compose.instance));
	count = 1U;
	(void)vkEnumeratePhysicalDevices(compose.instance, &count, &compose.physical);
	if (count == 0U) {
		printf("wayland-opaque-view-host-test: no Vulkan device\n");
		exit(1);
	}

	/* A queue that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(compose.physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U) {
			compose.family = index;
			break;
		}
	}
	priority = 1.0f;
	memset(&queue_info, 0, sizeof(queue_info));
	queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_info.queueFamilyIndex = compose.family;
	queue_info.queueCount = 1U;
	queue_info.pQueuePriorities = &priority;
	memset(&device_info, 0, sizeof(device_info));
	device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_info.queueCreateInfoCount = 1U;
	device_info.pQueueCreateInfos = &queue_info;
	MUST(vkCreateDevice(compose.physical, &device_info, NULL, &compose.device));
	vkGetDeviceQueue(compose.device, compose.family, 0U, &compose.queue);

	/* The compositor's own objects. */
	compose.format = VK_FORMAT_B8G8R8A8_UNORM;
	MUST(compose_objects(&compose));
	MUST(compose_pass(&compose));
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = compose.pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	MUST(vkAllocateCommandBuffers(compose.device, &allocate, &command));

	/* The server's plane is the target, at 100 %. */
	server.compose = &compose;
	server.width = TARGET_SIZE;
	server.height = TARGET_SIZE;
	compose.scissor_now.extent.width = TARGET_SIZE;
	compose.scissor_now.extent.height = TARGET_SIZE;
	compose.pass_area = compose.scissor_now;
	setup_target();
}

/* The image drawn into, in a pass like the compositor's own (so its pipelines are compatible), and its read-back buffer. */
static void
setup_target(
	void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkImageCreateInfo image;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo frame;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkDeviceMemory memory;
	void *map;

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = compose.format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	MUST(vkCreateRenderPass(compose.device, &pass, NULL, &target_pass));

	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = compose.format;
	image.extent.width = TARGET_SIZE;
	image.extent.height = TARGET_SIZE;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	MUST(vkCreateImage(compose.device, &image, NULL, &target));
	vkGetImageMemoryRequirements(compose.device, target, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits, 0U);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &memory));
	MUST(vkBindImageMemory(compose.device, target, memory, 0U));
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = target;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = compose.format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	MUST(vkCreateImageView(compose.device, &view, NULL, &target_view));
	memset(&frame, 0, sizeof(frame));
	frame.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	frame.renderPass = target_pass;
	frame.attachmentCount = 1U;
	frame.pAttachments = &target_view;
	frame.width = TARGET_SIZE;
	frame.height = TARGET_SIZE;
	frame.layers = 1U;
	MUST(vkCreateFramebuffer(compose.device, &frame, NULL, &framebuffer));

	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = TARGET_SIZE * TARGET_SIZE * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	MUST(vkCreateBuffer(compose.device, &buffer, NULL, &readback));
	vkGetBufferMemoryRequirements(compose.device, readback, &requirements);
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &readback_memory));
	MUST(vkBindBufferMemory(compose.device, readback, readback_memory, 0U));
	MUST(vkMapMemory(compose.device, readback_memory, 0U, VK_WHOLE_SIZE, 0U, &map));
	pixels = map;
}

/* A memory type the object accepts with the wanted properties. */
static uint32_t
memory_for(
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(compose.physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}
	printf("wayland-opaque-view-host-test: no memory type\n");
	exit(1);
}

/* Stops the run when a Vulkan call failed. */
static void
must(
	VkResult result,
	const char *what,
	int line)
{
	if (result == VK_SUCCESS)
		return;
	printf("wayland-opaque-view-host-test: %s failed (%d) at line %d\n", what, (int)result, line);
	exit(1);
}

/* Counts a check and names the one that failed. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}
