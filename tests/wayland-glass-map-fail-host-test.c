/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a glass map that cannot be made
 * (userland/desktop/wayland/glass-map.c): the memory runs out at any of the
 * calls that make the maps, and nothing a drawing still to complete names
 * may go before it, nor stay for good after it.
 *
 * The Vulkan calls are stood in for here, each object a number that is
 * live or not.  One run draws a few frames that ask for glass, a picture
 * and shadows, with the frames completing one by one or one behind, and
 * replays each frame's list only when it completes, as the render thread
 * may.  The run is repeated with the first call failing, then the second,
 * until none is left to fail.
 *
 * tests/wayland-glass-map-fail-host-test.sh builds and runs it.
 */

#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/glass.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most objects and descriptor sets one run makes, and the frames it draws. */
#define TEST_OBJECTS	4096U
#define TEST_SETS	64U
#define TEST_FRAMES	12U

/* The output's size. */
#define TEST_WIDTH	640U
#define TEST_HEIGHT	400U

/* The set and the buffer that are not the maps'. */
#define TEST_BLURRED_SET	((VkDescriptorSet)(uintptr_t)0x10000U)
#define TEST_CORNERS		((VkBuffer)(uintptr_t)0x20000U)

/* The objects made: whether each is live, by its number. */
static unsigned object_live[TEST_OBJECTS];
static unsigned object_next;
static unsigned objects_out;

/* The descriptor sets: given out or not, and the view each names. */
static unsigned set_out[TEST_SETS];
static uintptr_t set_view[TEST_SETS];
static unsigned set_next;
static unsigned sets_out;

/* The calls that may fail made in this run, the one that fails (from 1; 0 for none), and whether it did. */
static unsigned calls;
static unsigned call_failing;
static unsigned call_failed;

/* Whether this run's frames complete one behind, for the lines of the checks that failed. */
static unsigned frames_behind;

/* The compositor's records the maps read. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_import blurred;

/* The lists of the frames in flight, the older first. */
static struct kwl_list lists[2];

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void need(int holds, const char *what);
static VkResult make(uintptr_t *made);
static void gone(uintptr_t number, const char *what);
static int live(uintptr_t number);
static void picture_draw(struct kwl_server *drawn, struct kwl_list *command);
static void frame_draw(struct kwl_list *list, unsigned frame);
static void frame_done(void);
static unsigned run(unsigned failing, unsigned behind, unsigned closing);

/* Stands in for the blurred wallpaper. */
const struct kwl_import *
glass_blurred(
	struct kwl_server *asked)
{
	/* The one of the run. */
	(void)asked;
	return &blurred;
}

/* Stands in for the output's size in pixels. */
void
kwl_compose_pass_size(
	const struct kwl_server *asked,
	float *width,
	float *height)
{
	/* The whole output. */
	(void)asked;
	*width = (float)TEST_WIDTH;
	*height = (float)TEST_HEIGHT;
}

/* Stands in for a draw's pipeline and set: the set goes into the list. */
void
kwl_compose_bind(
	struct kwl_server *asked,
	struct kwl_list *command,
	VkPipeline pipeline,
	VkPipelineLayout layout,
	VkDescriptorSet set)
{
	/* The set alone is looked at. */
	(void)asked;
	(void)pipeline;
	kwl_list_bind_descriptor_sets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0U, 1U, &set, 0U, NULL);
}

/* Stands in for the forgetting of what is bound. */
void
kwl_compose_bind_forget(
	struct kwl_compose *asked)
{
	/* Nothing is remembered here. */
	(void)asked;
}

/* Stands in for the end of the joined quads. */
void
kwl_batch_flush(
	struct kwl_server *asked,
	struct kwl_list *command)
{
	/* No quad is joined here. */
	(void)asked;
	(void)command;
}

/* Stands in for giving out a descriptor set, which may fail. */
VkResult
kwl_compose_set_get(
	struct kwl_compose *asked,
	VkDescriptorSet *result)
{
	unsigned index;

	/* The call that fails. */
	(void)asked;
	calls++;
	if (calls == call_failing) {
		call_failed = 1U;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* A set given back first, else a new one. */
	for (index = 0U; index < set_next; index++) {
		if (!set_out[index])
			break;
	}
	if (index == set_next)
		set_next++;
	if (set_next > TEST_SETS)
		abort();
	set_out[index] = 1U;
	set_view[index] = 0U;
	sets_out++;
	*result = (VkDescriptorSet)(uintptr_t)(index + 1U);
	return VK_SUCCESS;
}

/* Stands in for taking a descriptor set back. */
void
kwl_compose_set_put(
	struct kwl_compose *asked,
	VkDescriptorSet set)
{
	uintptr_t number;

	/* One given out, once. */
	(void)asked;
	number = (uintptr_t)set;
	if (number == 0U || number > set_next || !set_out[number - 1U]) {
		need(0, "a set given back is one given out");
		return;
	}
	set_out[number - 1U] = 0U;
	set_view[number - 1U] = 0U;
	sets_out--;
}

/* The calls that make an object: each may be the one that fails. */
VkResult
vkCreateRenderPass(
	VkDevice device,
	const VkRenderPassCreateInfo *create,
	const VkAllocationCallbacks *allocator,
	VkRenderPass *made)
{
	uintptr_t number;
	VkResult result;

	/* A number for it. */
	(void)device;
	(void)create;
	(void)allocator;
	result = make(&number);
	if (result == VK_SUCCESS)
		*made = (VkRenderPass)number;
	return result;
}

VkResult
vkCreateImage(
	VkDevice device,
	const VkImageCreateInfo *create,
	const VkAllocationCallbacks *allocator,
	VkImage *made)
{
	uintptr_t number;
	VkResult result;

	/* A number for it. */
	(void)device;
	(void)create;
	(void)allocator;
	result = make(&number);
	if (result == VK_SUCCESS)
		*made = (VkImage)number;
	return result;
}

VkResult
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *allocate,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *made)
{
	uintptr_t number;
	VkResult result;

	/* A number for it. */
	(void)device;
	(void)allocate;
	(void)allocator;
	result = make(&number);
	if (result == VK_SUCCESS)
		*made = (VkDeviceMemory)number;
	return result;
}

VkResult
vkCreateImageView(
	VkDevice device,
	const VkImageViewCreateInfo *create,
	const VkAllocationCallbacks *allocator,
	VkImageView *made)
{
	uintptr_t number;
	VkResult result;

	/* A number for it. */
	(void)device;
	(void)create;
	(void)allocator;
	result = make(&number);
	if (result == VK_SUCCESS)
		*made = (VkImageView)number;
	return result;
}

VkResult
vkCreateFramebuffer(
	VkDevice device,
	const VkFramebufferCreateInfo *create,
	const VkAllocationCallbacks *allocator,
	VkFramebuffer *made)
{
	uintptr_t number;
	VkResult result;

	/* A number for it. */
	(void)device;
	(void)create;
	(void)allocator;
	result = make(&number);
	if (result == VK_SUCCESS)
		*made = (VkFramebuffer)number;
	return result;
}

VkResult
vkBindImageMemory(
	VkDevice device,
	VkImage image,
	VkDeviceMemory memory,
	VkDeviceSize offset)
{
	/* Makes nothing, and may fail. */
	(void)device;
	(void)image;
	(void)memory;
	(void)offset;
	calls++;
	if (calls == call_failing) {
		call_failed = 1U;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	return VK_SUCCESS;
}

/* The calls that destroy an object: it must be live. */
void
vkDestroyRenderPass(
	VkDevice device,
	VkRenderPass pass,
	const VkAllocationCallbacks *allocator)
{
	/* No longer live. */
	(void)device;
	(void)allocator;
	gone((uintptr_t)pass, "a render pass destroyed is live");
}

void
vkDestroyImage(
	VkDevice device,
	VkImage image,
	const VkAllocationCallbacks *allocator)
{
	/* No longer live. */
	(void)device;
	(void)allocator;
	gone((uintptr_t)image, "an image destroyed is live");
}

void
vkFreeMemory(
	VkDevice device,
	VkDeviceMemory memory,
	const VkAllocationCallbacks *allocator)
{
	/* No longer live. */
	(void)device;
	(void)allocator;
	gone((uintptr_t)memory, "memory freed is live");
}

void
vkDestroyImageView(
	VkDevice device,
	VkImageView view,
	const VkAllocationCallbacks *allocator)
{
	/* No longer live. */
	(void)device;
	(void)allocator;
	gone((uintptr_t)view, "a view destroyed is live");
}

void
vkDestroyFramebuffer(
	VkDevice device,
	VkFramebuffer framebuffer,
	const VkAllocationCallbacks *allocator)
{
	/* No longer live. */
	(void)device;
	(void)allocator;
	gone((uintptr_t)framebuffer, "a framebuffer destroyed is live");
}

/* The calls that answer or write. */
void
vkGetImageMemoryRequirements(
	VkDevice device,
	VkImage image,
	VkMemoryRequirements *requirements)
{
	/* Any type of memory. */
	(void)device;
	(void)image;
	memset(requirements, 0, sizeof(*requirements));
	requirements->size = 4096U;
	requirements->alignment = 1U;
	requirements->memoryTypeBits = 1U;
}

void
vkGetPhysicalDeviceMemoryProperties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceMemoryProperties *memory)
{
	/* One type, the device's own. */
	(void)physical;
	memset(memory, 0, sizeof(*memory));
	memory->memoryTypeCount = 1U;
	memory->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}

void
vkUpdateDescriptorSets(
	VkDevice device,
	uint32_t write_count,
	const VkWriteDescriptorSet *writes,
	uint32_t copy_count,
	const VkCopyDescriptorSet *copies)
{
	uintptr_t number;

	/* The view the set names. */
	(void)device;
	(void)copy_count;
	(void)copies;
	need(write_count == 1U, "one set is written at a time");
	number = (uintptr_t)writes[0].dstSet;
	set_view[number - 1U] = (uintptr_t)writes[0].pImageInfo->imageView;
}

/* The commands a list is replayed into: what each names must be live. */
void
vkCmdBeginRenderPass(
	VkCommandBuffer command,
	const VkRenderPassBeginInfo *begin,
	VkSubpassContents contents)
{
	/* The pass and the framebuffer. */
	(void)command;
	(void)contents;
	need(live((uintptr_t)begin->renderPass), "a replayed pass's render pass is live");
	need(live((uintptr_t)begin->framebuffer), "a replayed pass's framebuffer is live");
}

void
vkCmdBindDescriptorSets(
	VkCommandBuffer command,
	VkPipelineBindPoint point,
	VkPipelineLayout layout,
	uint32_t first,
	uint32_t count,
	const VkDescriptorSet *sets,
	uint32_t dynamic_count,
	const uint32_t *dynamic_offsets)
{
	uintptr_t number;

	/* The blurred wallpaper's set is not the maps'. */
	(void)command;
	(void)point;
	(void)layout;
	(void)first;
	(void)count;
	(void)dynamic_count;
	(void)dynamic_offsets;
	if (sets[0] == TEST_BLURRED_SET)
		return;

	/* A map's set, still given out, and the view it names. */
	number = (uintptr_t)sets[0];
	need(set_out[number - 1U] != 0U, "a replayed set is still the map's");
	need(live(set_view[number - 1U]), "a replayed set's view is live");
}

void
vkCmdEndRenderPass(
	VkCommandBuffer command)
{
	/* Names nothing. */
	(void)command;
}

void
vkCmdSetViewport(
	VkCommandBuffer command,
	uint32_t first,
	uint32_t count,
	const VkViewport *viewports)
{
	/* Names nothing. */
	(void)command;
	(void)first;
	(void)count;
	(void)viewports;
}

void
vkCmdSetScissor(
	VkCommandBuffer command,
	uint32_t first,
	uint32_t count,
	const VkRect2D *scissors)
{
	/* Names nothing. */
	(void)command;
	(void)first;
	(void)count;
	(void)scissors;
}

void
vkCmdBindVertexBuffers(
	VkCommandBuffer command,
	uint32_t first,
	uint32_t count,
	const VkBuffer *buffers,
	const VkDeviceSize *offsets)
{
	/* The corners, which are not the maps'. */
	(void)command;
	(void)first;
	(void)count;
	(void)buffers;
	(void)offsets;
}

void
vkCmdPushConstants(
	VkCommandBuffer command,
	VkPipelineLayout layout,
	VkShaderStageFlags stages,
	uint32_t offset,
	uint32_t size,
	const void *values)
{
	/* Names nothing. */
	(void)command;
	(void)layout;
	(void)stages;
	(void)offset;
	(void)size;
	(void)values;
}

void
vkCmdDraw(
	VkCommandBuffer command,
	uint32_t vertices,
	uint32_t instances,
	uint32_t first_vertex,
	uint32_t first_instance)
{
	/* Names nothing. */
	(void)command;
	(void)vertices;
	(void)instances;
	(void)first_vertex;
	(void)first_instance;
}

/* Runs the frames with every call failing in its turn, and with none. */
int
main(void)
{
	unsigned failing;
	unsigned behind;
	unsigned closing;
	unsigned failed;
	unsigned runs;

	/* The frames completing one by one and one behind; the maps let go in the frames after, or by the output's close. */
	runs = 0U;
	for (behind = 0U; behind < 2U; behind++) {
		for (closing = 0U; closing < 2U; closing++) {
			/* None fails: the maps are used at the end. */
			(void)run(0U, behind, closing);
			runs++;

			/* The first call, the second, until none is left to fail. */
			failing = 1U;
			do {
				failed = run(failing, behind, closing);
				failing++;
				runs++;
			} while (failed);
		}
	}

	/* The result. */
	kwl_list_free(&lists[0]);
	kwl_list_free(&lists[1]);
	fprintf(stderr, "%s: %u checks, %u failed, %u runs\n", failures == 0U ? "PASS" : "FAIL", checks, failures, runs);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check, and tells one that failed (the first few). */
static void
need(
	int holds,
	const char *what)
{
	/* Held. */
	checks++;
	if (holds)
		return;

	/* Failed, with the run it failed in. */
	failures++;
	if (failures <= 20U)
		fprintf(stderr, "FAIL call=%u behind=%u frame=%u: %s\n", call_failing, frames_behind, (unsigned)server.frame, what);
}

/* Makes an object, unless its call is the one that fails. */
static VkResult
make(
	uintptr_t *made)
{
	/* The call that fails. */
	calls++;
	if (calls == call_failing) {
		call_failed = 1U;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* The next number, never used again. */
	object_next++;
	if (object_next == TEST_OBJECTS)
		abort();
	object_live[object_next] = 1U;
	objects_out++;
	*made = object_next;
	return VK_SUCCESS;
}

/* Destroys an object, which must be live. */
static void
gone(
	uintptr_t number,
	const char *what)
{
	int is_live;

	/* Live until now. */
	is_live = live(number);
	need(is_live, what);
	if (!is_live)
		return;
	object_live[number] = 0U;
	objects_out--;
}

/* Tells whether an object is live. */
static int
live(
	uintptr_t number)
{
	/* No object. */
	if (number == 0U || number > object_next)
		return 0;
	if (object_live[number])
		return 1;
	return 0;
}

/* Draws a whole-output picture into its map. */
static void
picture_draw(
	struct kwl_server *drawn,
	struct kwl_list *command)
{
	/* One quad over the blurred wallpaper. */
	kwl_compose_bind(drawn, command, VK_NULL_HANDLE, VK_NULL_HANDLE, blurred.set);
	kwl_list_draw(command, 4U, 1U, 0U, 0U);
}

/*
 * Draws a frame: the maps wanted, then a glass, a picture and four shadows
 * from their maps where they have one.
 */
static void
frame_draw(
	struct kwl_list *list,
	unsigned frame)
{
	VkDescriptorSet set;
	float constants[KWL_PANEL_CONSTANTS];
	float colour[4];
	float origin[2];
	float size[2];
	float box[4];
	unsigned index;
	int mapped;

	/* The maps the frames before asked for. */
	kwl_list_reset(list);
	kwl_glass_maps_inband(&server, list);

	/* A lifted glass; its colour is another from the sixth frame on. */
	memset(constants, 0, sizeof(constants));
	constants[4] = 1.0f;
	constants[12] = 0.25f;
	if (frame >= 6U)
		constants[12] = 0.5f;
	constants[15] = 0.5f;
	constants[20] = (float)TEST_WIDTH;
	constants[21] = (float)TEST_HEIGHT;
	mapped = kwl_glass_map_set(&server, constants, blurred.set, &set);
	need(!mapped || !call_failed, "a glass is drawn as itself after a failure");
	if (mapped)
		kwl_compose_bind(&server, list, VK_NULL_HANDLE, VK_NULL_HANDLE, set);

	/* A picture. */
	mapped = kwl_glass_picture_set(&server, KWL_GLASS_PICTURE_STAGE, picture_draw, &set);
	need(!mapped || !call_failed, "a picture is drawn as itself after a failure");
	if (mapped)
		kwl_compose_bind(&server, list, VK_NULL_HANDLE, VK_NULL_HANDLE, set);

	/* Shadows of boxes of their own sizes. */
	memset(colour, 0, sizeof(colour));
	colour[3] = 0.5f;
	for (index = 0U; index < 4U; index++) {
		box[0] = 40.0f;
		box[1] = 40.0f;
		box[2] = 100.0f + (float)index;
		box[3] = 80.0f;
		mapped = kwl_glass_shadow_set(&server, box, 8.0f, 12.0f, colour, origin, size, &set);
		need(!mapped || !call_failed, "a shadow is drawn as itself after a failure");
		if (mapped)
			kwl_compose_bind(&server, list, VK_NULL_HANDLE, VK_NULL_HANDLE, set);
	}
}

/* Completes the oldest frame in flight: its list is replayed only now, the latest the render thread may. */
static void
frame_done(void)
{
	struct kwl_list done;

	/* Replayed, then done with what it named. */
	kwl_list_replay(&lists[0], VK_NULL_HANDLE);
	compose.in_flight--;

	/* The next one is the oldest now. */
	done = lists[0];
	lists[0] = lists[1];
	lists[1] = done;
}

/*
 * Draws the frames of one run with one call failing (0 for none), the
 * completions one behind or not, and the maps let go by the frames after
 * the failure or by the output's close.  Returns 1 when the call was made.
 */
static unsigned
run(
	unsigned failing,
	unsigned behind,
	unsigned closing)
{
	unsigned frame;
	unsigned calls_then;

	/* Everything afresh. */
	memset(object_live, 0, sizeof(object_live));
	memset(set_out, 0, sizeof(set_out));
	object_next = 0U;
	objects_out = 0U;
	set_next = 0U;
	sets_out = 0U;
	calls = 0U;
	call_failing = failing;
	call_failed = 0U;
	frames_behind = behind;
	memset(&server, 0, sizeof(server));
	memset(&compose, 0, sizeof(compose));
	memset(&blurred, 0, sizeof(blurred));
	server.compose = &compose;
	server.width = TEST_WIDTH;
	server.height = TEST_HEIGHT;
	compose.format = VK_FORMAT_B8G8R8A8_UNORM;
	compose.corners = TEST_CORNERS;
	blurred.set = TEST_BLURRED_SET;
	blurred.generation = 1U;
	blurred.version = 1U;

	/* Each frame, drawn while the one before may still be in flight. */
	calls_then = 0U;
	for (frame = 0U; frame < TEST_FRAMES; frame++) {
		if (compose.in_flight > behind)
			frame_done();
		calls_then = calls;
		frame_draw(&lists[compose.in_flight], frame);
		compose.in_flight++;
		server.frame++;

		/* A frame after the failure asks the device for nothing. */
		if (call_failed && calls_then >= failing)
			need(calls == calls_then, "nothing is made after a failure");
	}

	/* The last frames complete, and the maps are let go of. */
	while (compose.in_flight != 0U)
		frame_done();
	if (!call_failed) {
		need(objects_out != 0U && sets_out != 0U, "the maps are kept without a failure");
		kwl_glass_maps_destroy(&compose);
	} else if (closing) {
		kwl_glass_maps_destroy(&compose);
	} else {
		/* One more frame, which finds none in flight. */
		frame_draw(&lists[0], frame);
		compose.in_flight++;
		frame_done();
	}

	/* Nothing is left, and no set is held. */
	need(objects_out == 0U, "no object is left");
	need(sets_out == 0U, "no set is held");
	need(kwl_glass_maps_wanted(&server) == 0 || !call_failed, "no map is waited for after a failure");
	return call_failed;
}
