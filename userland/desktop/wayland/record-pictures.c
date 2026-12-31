/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of a screen recording (record-pictures.h): the grabs' images,
 * the recorder's slots, and the lane that turns one grab into NV12 in one
 * slot.  The frame's copy into a grab is a blit recorded into the frame's
 * list; the conversion is a submission of its own on the lane's thread, with
 * its own command buffer and fence.
 */

#include "record-pictures.h"
#include "lane.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* The longest the lane waits for one conversion, in nanoseconds; a device that takes longer is taken as lost. */
#define PICTURES_WAIT_NS	5000000000ULL

/* The longest the close waits once more for a conversion that did not finish in time (the main thread waits). */
#define PICTURES_CLOSE_WAIT_NS	100000000ULL

/* The largest memory of one slot taken from the recorder, in bytes. */
#define PICTURES_SLOT_BYTES_MAX	(256U * 1024U * 1024U)

/* Where a grab is: free, in the frame being drawn, ready for a slot, on the lane, or kept as the last one sent. */
enum pictures_grab_state {
	PICTURES_GRAB_FREE = 0,
	PICTURES_GRAB_FRAME,
	PICTURES_GRAB_READY,
	PICTURES_GRAB_LANE,
	PICTURES_GRAB_KEPT
};

/* Where a slot is: not given yet, the compositor's, on the lane, or the recorder's. */
enum pictures_slot_state {
	PICTURES_SLOT_ABSENT = 0,
	PICTURES_SLOT_FREE,
	PICTURES_SLOT_LANE,
	PICTURES_SLOT_LENT
};

/*
 * One image the drawn frames are copied into, with the lane's job that turns
 * it into NV12 (first, so that the lane's job is the grab).  slot, time_ns
 * and error are the job's while the grab is on the lane.
 */
struct pictures_grab {
	struct kwl_lane_job lane;
	struct kwl_record_pictures *pictures;
	enum pictures_grab_state state;
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkDescriptorSet set;
	int64_t time_ns;
	uint32_t slot;
	int error;
};

/*
 * One slot the recorder gave: where the NV12 goes (the recorder's GPU memory
 * imported, or a host buffer of our own whose planes are then copied into
 * the recorder's shared memory).
 */
struct pictures_slot {
	enum pictures_slot_state state;
	uint32_t kind;
	struct kwl_nv12_target target;
	VkBuffer buffer;
	VkDeviceMemory memory;
	uint8_t *host;
	uint8_t *shared;
	size_t bytes;
	int coherent;
};

/*
 * The pictures of one recording.  The command pool, its buffer and the fence
 * are the lane thread's while a job runs; the rest is the main thread's.
 * error is the first failure of a conversion, after which no more are made.
 * stalled is the lane thread's: a conversion's fence did not signal in time,
 * so the device may still use the command buffer and what it names.
 * replaced counts the pictures a newer one pushed out while they waited for
 * a slot, since it was last asked.
 * send and context are what the taking of the lane's results calls.
 */
struct kwl_record_pictures {
	struct kwl_record_device device;
	struct kwl_nv12 *nv12;
	struct kwl_nv12_size size;
	VkFormat format;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	struct kwl_lane lane;
	struct pictures_grab grabs[KWL_RECORD_GRABS];
	struct pictures_slot slots[RECORD_SLOTS_MAX];
	kwl_record_send_fn *send;
	void *context;
	int error;
	int stalled;
	unsigned replaced;
};

static VkFormat pictures_view_format(VkFormat format);
static int pictures_format_check(VkPhysicalDevice physical, VkFormat format);
static int pictures_memory_type(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags wanted, uint32_t *type);
static int pictures_grab_create(struct kwl_record_pictures *pictures, struct pictures_grab *grab);
static int pictures_commands_create(struct kwl_record_pictures *pictures);
static int pictures_slot_check(const struct kwl_record_pictures *pictures, const struct record_slot *slot, int descriptor);
static int pictures_slot_shared(struct kwl_record_pictures *pictures, struct pictures_slot *memory, int descriptor);
static void pictures_slot_destroy(struct kwl_record_pictures *pictures, struct pictures_slot *memory);
static void pictures_barrier(struct kwl_list *command, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags source_access, VkAccessFlags destination_access, VkPipelineStageFlags source_stage, VkPipelineStageFlags destination_stage);
static int pictures_slot_find(const struct kwl_record_pictures *pictures, uint32_t *index);
static void pictures_give(struct kwl_record_pictures *pictures, struct pictures_grab *grab, uint32_t index);
static void pictures_dispatch(struct kwl_record_pictures *pictures);
static int pictures_convert(struct kwl_record_pictures *pictures, struct pictures_grab *grab, struct pictures_slot *memory);
static void pictures_run(struct kwl_lane_job *lane);
static void pictures_done(void *context, struct kwl_lane_job *lane);
static void pictures_drop(struct kwl_lane_job *lane);
static int pictures_error_of(VkResult result);

/* What the lane does with a grab, and what the main thread does after. */
static const struct kwl_lane_ops pictures_ops = {
	pictures_run,
	pictures_done,
	pictures_drop
};

/*
 * Makes the grabs, the NV12 pass, the lane's command buffer and the lane for
 * pictures of a size in the drawn frames' format.  Returns 0, ENOTSUP when
 * the device cannot copy and read that format, or another errno value; on a
 * failure nothing is kept.
 */
int
kwl_record_pictures_open(
	const struct kwl_record_device *device,
	const struct kwl_nv12_size *size,
	VkFormat format,
	int wake_main,
	struct kwl_record_pictures **out)
{
	struct kwl_record_pictures *pictures;
	VkResult result;
	unsigned index;
	int error;

	/* Nothing is handed out on a failure. */
	*out = NULL;

	/* A format the frame cannot be copied from, or the pass cannot read, cannot be recorded. */
	error = pictures_format_check(device->physical, format);
	if (error != 0)
		return error;

	/* The record of this recording's pictures. */
	pictures = calloc(1U, sizeof(*pictures));
	if (pictures == NULL)
		return ENOMEM;

	/* The device, size and format the pictures keep. */
	pictures->device = *device;
	pictures->size = *size;
	pictures->format = format;
	for (index = 0U; index < KWL_RECORD_GRABS; index++)
		pictures->grabs[index].pictures = pictures;

	/* The NV12 pass of this size. */
	result = kwl_nv12_open(device->physical, device->device, device->family, size, &pictures->nv12);
	if (result != VK_SUCCESS) {
		error = pictures_error_of(result);
		kwl_record_pictures_close(pictures);
		return error;
	}

	/* The grabs, each with the set the pass reads it through. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		error = pictures_grab_create(pictures, &pictures->grabs[index]);
		if (error != 0) {
			kwl_record_pictures_close(pictures);
			return error;
		}
	}

	/* The lane's command buffer and fence. */
	error = pictures_commands_create(pictures);
	if (error != 0) {
		kwl_record_pictures_close(pictures);
		return error;
	}

	/* The thread that converts, one picture at a time. */
	error = kwl_lane_start(&pictures->lane, "recording", 1U, wake_main);
	if (error != 0) {
		kwl_record_pictures_close(pictures);
		return error;
	}

	/* Succeeded: the slots are next. */
	*out = pictures;
	return 0;
}

/*
 * Takes one slot the recorder gave.  The descriptor stays the caller's.
 * Returns 0, EPROTO when the message does not describe a slot of these
 * pictures, or another errno value when its memory could not be had.
 */
int
kwl_record_pictures_slot(
	struct kwl_record_pictures *pictures,
	const struct record_slot *slot,
	int descriptor)
{
	struct pictures_slot *memory;
	VkResult result;
	int error;

	/* Only a whole slot of these pictures' size, once. */
	error = pictures_slot_check(pictures, slot, descriptor);
	if (error != 0)
		return error;

	/* Where the planes are, and how large the memory is. */
	memory = &pictures->slots[slot->index];
	memory->kind = slot->kind;
	memory->bytes = (size_t)slot->bytes;
	memory->target.offset[0] = slot->offset[0];
	memory->target.offset[1] = slot->offset[1];
	memory->target.pitch[0] = slot->pitch[0];
	memory->target.pitch[1] = slot->pitch[1];

	/* The recorder's GPU memory is written by the pass itself; shared memory goes through a buffer of our own. */
	if (slot->kind == RECORD_SLOT_GPU) {
		result = kwl_nv12_import(pictures->device.physical, pictures->device.device, descriptor, slot->bytes, slot->memory_type, &memory->buffer, &memory->memory);
		if (result != VK_SUCCESS)
			return pictures_error_of(result);

		/* The pass writes the recorder's memory itself. */
		memory->target.external = 1;
	} else {
		error = pictures_slot_shared(pictures, memory, descriptor);
		if (error != 0) {
			pictures_slot_destroy(pictures, memory);
			return error;
		}

		/* The pass writes our own buffer. */
		memory->target.external = 0;
	}

	/* The buffer the pass writes into. */
	memory->target.buffer = memory->buffer;

	/* Succeeded: the slot is the compositor's. */
	memory->state = PICTURES_SLOT_FREE;
	return 0;
}

/*
 * Takes back a slot the recorder is done with, and gives a picture waiting
 * for one to the lane.  Returns 0, or EPROTO for a slot the recorder did
 * not have.
 */
int
kwl_record_pictures_release(
	struct kwl_record_pictures *pictures,
	uint32_t index)
{
	/* Only a slot lent to the recorder comes back. */
	if (index >= RECORD_SLOTS_MAX || pictures->slots[index].state != PICTURES_SLOT_LENT)
		return EPROTO;

	/* The slot is the compositor's again. */
	pictures->slots[index].state = PICTURES_SLOT_FREE;

	/* A picture that waited for a slot goes now. */
	pictures_dispatch(pictures);
	return 0;
}

/*
 * Records into a frame's list the copy of a rectangle of the drawn image (in
 * layout; the whole image when the whole screen is recorded) into a grab,
 * scaled to the recorded size.  Returns the grab's number plus 1, or 0 when
 * no grab can take it.
 */
unsigned
kwl_record_pictures_draw(
	struct kwl_record_pictures *pictures,
	struct kwl_list *command,
	VkImage source,
	VkImageLayout layout,
	const VkRect2D *area)
{
	struct pictures_grab *grab;
	VkImageBlit blit;
	VkPipelineStageFlags written;
	VkAccessFlags read_back;
	unsigned index;
	unsigned chosen;

	/* A free grab, or else the one kept from the last picture sent. */
	chosen = KWL_RECORD_GRABS;
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_FREE) {
			chosen = index;
			break;
		}

		/* The kept one only when none is free. */
		if (pictures->grabs[index].state == PICTURES_GRAB_KEPT)
			chosen = index;
	}

	/* Both grabs are on their way: this picture is dropped. */
	if (chosen == KWL_RECORD_GRABS)
		return 0U;

	/* The grab the frame copies into. */
	grab = &pictures->grabs[chosen];

	/* The stages the drawn image was last used in: the passes, the turn pass's sampling, and the copies before this one. */
	written = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	read_back = 0U;
	if (layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
		written |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		read_back = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	}

	/* The drawn image becomes the copy's source, the grab its destination; what the grab held goes. */
	pictures_barrier(command, source, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, written, VK_PIPELINE_STAGE_TRANSFER_BIT);
	pictures_barrier(command, grab->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	    0U, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

	/* The rectangle of the drawn image into the recorded size. */
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = 1U;
	blit.srcOffsets[0].x = area->offset.x;
	blit.srcOffsets[0].y = area->offset.y;
	blit.srcOffsets[1].x = area->offset.x + (int32_t)area->extent.width;
	blit.srcOffsets[1].y = area->offset.y + (int32_t)area->extent.height;
	blit.srcOffsets[1].z = 1;
	blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.dstSubresource.layerCount = 1U;
	blit.dstOffsets[1].x = (int32_t)pictures->size.width;
	blit.dstOffsets[1].y = (int32_t)pictures->size.height;
	blit.dstOffsets[1].z = 1;
	kwl_list_blit_image(command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &blit, VK_FILTER_LINEAR);

	/* The drawn image as it was; the grab for the lane's later submission to read. */
	pictures_barrier(command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout,
	    VK_ACCESS_TRANSFER_READ_BIT, read_back, VK_PIPELINE_STAGE_TRANSFER_BIT, written);
	pictures_barrier(command, grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

	/* The grab is the frame's until the frame completes. */
	grab->state = PICTURES_GRAB_FRAME;
	return chosen + 1U;
}

/*
 * Says the frame that copied into a grab (number plus 1) completed, or
 * failed.  A whole picture takes time_ns and goes to the lane when a slot is
 * free; an older one still waiting is dropped.
 */
void
kwl_record_pictures_drawn(
	struct kwl_record_pictures *pictures,
	unsigned grab,
	int failed,
	int64_t time_ns)
{
	struct pictures_grab *drawn;
	unsigned index;

	/* Only a grab a frame holds. */
	if (grab == 0U || grab > KWL_RECORD_GRABS)
		return;

	/* The grab the frame copied into. */
	drawn = &pictures->grabs[grab - 1U];
	if (drawn->state != PICTURES_GRAB_FRAME)
		return;

	/* A frame that failed wrote nothing that is kept. */
	if (failed) {
		drawn->state = PICTURES_GRAB_FREE;
		return;
	}

	/* The newest picture waiting replaces an older one. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_READY) {
			pictures->grabs[index].state = PICTURES_GRAB_FREE;
			pictures->replaced++;
		}
	}

	/* The frame's picture waits for a slot. */
	drawn->state = PICTURES_GRAB_READY;
	drawn->time_ns = time_ns;

	/* It goes at once when a slot is free. */
	pictures_dispatch(pictures);
}

/*
 * Applies what the lane finished: each picture a slot now holds is given to
 * send, its grab kept as the last one sent.  A picture waiting for a slot
 * goes next.
 */
void
kwl_record_pictures_take(
	struct kwl_record_pictures *pictures,
	kwl_record_send_fn *send,
	void *context)
{
	/* What the lane's results call, for this taking. */
	pictures->send = send;
	pictures->context = context;
	(void)kwl_lane_take(&pictures->lane, pictures);
	pictures->send = NULL;
	pictures->context = NULL;

	/* A picture that waited goes now. */
	pictures_dispatch(pictures);
}

/*
 * Sends the last picture again, with a new time, when nothing newer is on
 * its way and a slot is free.  Returns 1 when it went to the lane, 0
 * otherwise.
 */
int
kwl_record_pictures_resend(
	struct kwl_record_pictures *pictures,
	int64_t time_ns)
{
	struct pictures_grab *kept;
	uint32_t slot;
	unsigned index;
	int found;

	/* A failed conversion ends the pictures. */
	if (pictures->error != 0)
		return 0;

	/* Only the kept one, and only while nothing newer is coming. */
	kept = NULL;
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_KEPT) {
			kept = &pictures->grabs[index];
			continue;
		}

		/* A picture newer than the kept one is coming. */
		if (pictures->grabs[index].state != PICTURES_GRAB_FREE)
			return 0;
	}

	/* No picture was sent yet to repeat. */
	if (kept == NULL)
		return 0;

	/* A slot the compositor has. */
	found = pictures_slot_find(pictures, &slot);
	if (!found)
		return 0;

	/* Succeeded: the same picture, at the new time. */
	kept->time_ns = time_ns;
	pictures_give(pictures, kept, slot);
	return 1;
}

/*
 * Tells whether a frame drawn now could copy into a grab (one is free or
 * kept).
 */
unsigned
kwl_record_pictures_drawable(
	const struct kwl_record_pictures *pictures)
{
	unsigned index;

	/* Any grab not on its way. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_FREE || pictures->grabs[index].state == PICTURES_GRAB_KEPT)
			return 1U;
	}

	/* No grab can take a frame. */
	return 0U;
}

/*
 * Counts the grabs a frame or the lane still holds: while any is held the
 * pictures must not be closed (but where waiting is allowed).
 */
unsigned
kwl_record_pictures_in_flight(
	const struct kwl_record_pictures *pictures)
{
	unsigned count;
	unsigned index;

	/* A grab in a frame or on the lane. */
	count = 0U;
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_FRAME || pictures->grabs[index].state == PICTURES_GRAB_LANE)
			count++;
	}

	/* Succeeded: the grabs held. */
	return count;
}

/*
 * Counts the grabs ready for a slot the recorder has not given back; none
 * once a conversion failed, after which nothing more goes.
 */
unsigned
kwl_record_pictures_waiting(
	const struct kwl_record_pictures *pictures)
{
	unsigned count;
	unsigned index;

	/* A failed conversion ends the pictures. */
	if (pictures->error != 0)
		return 0U;

	/* A grab whose frame completed, not yet on the lane. */
	count = 0U;
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_READY)
			count++;
	}

	/* Succeeded: the pictures that wait. */
	return count;
}

/*
 * Gives how many pictures a newer one pushed out while they waited for a
 * slot, since the last call.
 */
unsigned
kwl_record_pictures_replaced(
	struct kwl_record_pictures *pictures)
{
	unsigned replaced;

	/* The count, then from none again. */
	replaced = pictures->replaced;
	pictures->replaced = 0U;
	return replaced;
}

/*
 * Gives the errno value of the first conversion that failed, or 0.
 */
int
kwl_record_pictures_error(
	const struct kwl_record_pictures *pictures)
{
	/* Succeeded: what the lane's results left. */
	return pictures->error;
}

/*
 * Waits for the lane, then destroys everything of the recording's pictures.
 * No frame may still hold a grab (its copy is recorded into the frame's own
 * submission).
 */
void
kwl_record_pictures_close(
	struct kwl_record_pictures *pictures)
{
	VkDevice device;
	VkResult result;
	unsigned index;

	/* Nothing made. */
	if (pictures == NULL)
		return;

	/* The device the objects were made on. */
	device = pictures->device.device;

	/* The lane's last conversion ends; its result is not sent. */
	pictures->send = NULL;
	if (pictures->lane.started) {
		kwl_lane_wait(&pictures->lane);
		(void)kwl_lane_take(&pictures->lane, pictures);
		kwl_lane_stop(&pictures->lane);
	}

	/*
	 * A conversion that did not finish in time is waited for once more; a
	 * device still at it keeps its objects, which are left (only our maps of
	 * the recorder's shared memory go, which the device does not use).
	 */
	if (pictures->stalled) {
		result = vkWaitForFences(device, 1U, &pictures->fence, VK_TRUE, PICTURES_CLOSE_WAIT_NS);
		if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
			printf("KWL RECORD conversion unfinished result=%d\n", (int)result);
			for (index = 0U; index < RECORD_SLOTS_MAX; index++) {
				if (pictures->slots[index].shared != NULL)
					(void)munmap(pictures->slots[index].shared, pictures->slots[index].bytes);
			}

			/* Only the record itself goes. */
			free(pictures);
			return;
		}
	}

	/* The slots' memory and mappings. */
	for (index = 0U; index < RECORD_SLOTS_MAX; index++)
		pictures_slot_destroy(pictures, &pictures->slots[index]);

	/* The grabs; the sets go with the pass's pool. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].view != VK_NULL_HANDLE)
			vkDestroyImageView(device, pictures->grabs[index].view, NULL);

		/* The image. */
		if (pictures->grabs[index].image != VK_NULL_HANDLE)
			vkDestroyImage(device, pictures->grabs[index].image, NULL);

		/* Its memory. */
		if (pictures->grabs[index].memory != VK_NULL_HANDLE)
			vkFreeMemory(device, pictures->grabs[index].memory, NULL);
	}

	/* The lane's command buffer and fence, and the pass. */
	if (pictures->fence != VK_NULL_HANDLE)
		vkDestroyFence(device, pictures->fence, NULL);

	/* The pool, with its buffer. */
	if (pictures->pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(device, pictures->pool, NULL);

	/* The NV12 pass. */
	if (pictures->nv12 != NULL)
		kwl_nv12_close(pictures->nv12);

	/* The record of the pictures. */
	free(pictures);
}

/* Gives the format a grab of an sRGB format is read through, so that its bytes are read as they are. */
static VkFormat
pictures_view_format(
	VkFormat format)
{
	/* The linear twin of each sRGB format a swapchain may have. */
	if (format == VK_FORMAT_B8G8R8A8_SRGB)
		return VK_FORMAT_B8G8R8A8_UNORM;

	/* The other channel order. */
	if (format == VK_FORMAT_R8G8B8A8_SRGB)
		return VK_FORMAT_R8G8B8A8_UNORM;

	/* The packed one. */
	if (format == VK_FORMAT_A8B8G8R8_SRGB_PACK32)
		return VK_FORMAT_A8B8G8R8_UNORM_PACK32;

	/* The other formats are read as they are. */
	return format;
}

/* Tells whether the device can copy a frame of a format into a grab, scaled, and sample it: 0 or ENOTSUP. */
static int
pictures_format_check(
	VkPhysicalDevice physical,
	VkFormat format)
{
	VkFormatProperties properties;
	VkFormatProperties viewed;
	VkFormatFeatureFlags copies;
	VkFormatFeatureFlags sampled;
	VkFormat viewed_format;

	/* The image's format is copied from and into, scaled with a linear filter. */
	vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
	copies = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	if ((properties.optimalTilingFeatures & copies) != copies)
		return ENOTSUP;

	/* The view's format is sampled by the NV12 pass. */
	viewed_format = pictures_view_format(format);
	vkGetPhysicalDeviceFormatProperties(physical, viewed_format, &viewed);
	sampled = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	if ((viewed.optimalTilingFeatures & sampled) != sampled)
		return ENOTSUP;

	/* Succeeded: the device can. */
	return 0;
}

/* Finds a memory type of the device among bits that has every wanted property. */
static int
pictures_memory_type(
	VkPhysicalDevice physical,
	uint32_t bits,
	VkMemoryPropertyFlags wanted,
	uint32_t *type)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	/* The first type that fits and has them all. */
	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;

		/* Every wanted property. */
		if ((properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}

	/* The device has no such type. */
	if (index == properties.memoryTypeCount)
		return ENOTSUP;

	/* Succeeded: the type found. */
	*type = index;
	return 0;
}

/* Makes one grab's image of the recorded size, its view, and the set the NV12 pass reads it through. */
static int
pictures_grab_create(
	struct kwl_record_pictures *pictures,
	struct pictures_grab *grab)
{
	VkImageCreateInfo image;
	VkImageViewCreateInfo view;
	VkMemoryAllocateInfo allocate;
	VkMemoryRequirements requirements;
	VkFormat viewed_format;
	VkDevice device;
	VkResult result;
	uint32_t type;
	int error;

	/* The image the frames are blitted into and the pass samples; an sRGB one is also viewed as its linear twin. */
	device = pictures->device.device;
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	viewed_format = pictures_view_format(pictures->format);
	if (viewed_format != pictures->format)
		image.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

	/* The image's shape and uses. */
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = pictures->format;
	image.extent.width = pictures->size.width;
	image.extent.height = pictures->size.height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(device, &image, NULL, &grab->image);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Its memory, on the device when there is such a type. */
	vkGetImageMemoryRequirements(device, grab->image, &requirements);
	error = pictures_memory_type(pictures->device.physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type);
	if (error != 0)
		error = pictures_memory_type(pictures->device.physical, requirements.memoryTypeBits, 0U, &type);

	/* No memory type fits the image. */
	if (error != 0)
		return error;

	/* The allocation of what the image asks. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(device, &allocate, NULL, &grab->memory);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The image's one memory. */
	result = vkBindImageMemory(device, grab->image, grab->memory, 0U);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The view the pass samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = grab->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = viewed_format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(device, &view, NULL, &grab->view);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The pass's set of this grab. */
	result = kwl_nv12_source(pictures->nv12, grab->view, &grab->set);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Succeeded: the grab is made. */
	return 0;
}

/* Makes the command pool, buffer and fence the lane's thread records and waits with. */
static int
pictures_commands_create(
	struct kwl_record_pictures *pictures)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	VkResult result;

	/* A pool of the lane's own, whose buffer is recorded again for each picture. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = pictures->device.family;
	result = vkCreateCommandPool(pictures->device.device, &pool, NULL, &pictures->pool);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The one command buffer of the lane. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pictures->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(pictures->device.device, &allocate, &pictures->command);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The fence of the conversion. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(pictures->device.device, &fence, NULL, &pictures->fence);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Succeeded: the pool, the buffer and the fence are made. */
	return 0;
}

/* Checks a SLOT message: a new slot whose planes of the coded size lie inside its memory: 0 or EPROTO. */
static int
pictures_slot_check(
	const struct kwl_record_pictures *pictures,
	const struct record_slot *slot,
	int descriptor)
{
	uint64_t rows[2];
	unsigned plane;

	/* A new index, a known kind, a memory with a descriptor and a sensible size. */
	if (slot->index >= RECORD_SLOTS_MAX || pictures->slots[slot->index].state != PICTURES_SLOT_ABSENT)
		return EPROTO;

	/* A kind the compositor knows. */
	if (slot->kind != RECORD_SLOT_GPU && slot->kind != RECORD_SLOT_SHARED)
		return EPROTO;

	/* A memory that can be taken. */
	if (descriptor < 0 ||
	    slot->bytes == 0U ||
	    slot->bytes > PICTURES_SLOT_BYTES_MAX)
		return EPROTO;

	/* Each plane's rows at multiples of 4, whole inside the memory (the CbCr rows are half as many). */
	rows[0] = pictures->size.coded_height;
	rows[1] = pictures->size.coded_height / 2U;
	for (plane = 0U; plane < 2U; plane++) {
		if ((slot->offset[plane] % 4U) != 0U || (slot->pitch[plane] % 4U) != 0U)
			return EPROTO;

		/* Rows wide enough for the coded picture. */
		if (slot->pitch[plane] < pictures->size.coded_width || slot->pitch[plane] > PICTURES_SLOT_BYTES_MAX)
			return EPROTO;

		/* Both planes wholly inside. */
		if (slot->offset[plane] > slot->bytes || slot->pitch[plane] * rows[plane] > slot->bytes - slot->offset[plane])
			return EPROTO;
	}

	/* Succeeded: the planes lie inside. */
	return 0;
}

/* Maps the recorder's shared memory and makes the host buffer the pass writes, whose planes are copied over. */
static int
pictures_slot_shared(
	struct kwl_record_pictures *pictures,
	struct pictures_slot *memory,
	int descriptor)
{
	VkBufferCreateInfo buffer;
	VkMemoryAllocateInfo allocate;
	VkMemoryRequirements requirements;
	VkDevice device;
	VkResult result;
	uint32_t type;
	void *map;
	int error;

	/* The recorder's memory. */
	map = mmap(NULL, memory->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
	if (map == MAP_FAILED)
		return errno;

	/* The mapping is the slot's to give back. */
	memory->shared = map;

	/* A buffer of the same size. */
	device = pictures->device.device;
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = memory->bytes;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(device, &buffer, NULL, &memory->buffer);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Cached host memory reads fast; coherent otherwise. */
	vkGetBufferMemoryRequirements(device, memory->buffer, &requirements);
	memory->coherent = 0;
	error = pictures_memory_type(pictures->device.physical, requirements.memoryTypeBits,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &type);
	if (error != 0) {
		memory->coherent = 1;
		error = pictures_memory_type(pictures->device.physical, requirements.memoryTypeBits,
		    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &type);
		if (error != 0)
			return error;
	}

	/* The memory, bound and mapped for the recording's life. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(device, &allocate, NULL, &memory->memory);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Bound to the buffer. */
	result = vkBindBufferMemory(device, memory->buffer, memory->memory, 0U);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Mapped to be read for as long as the slot lives. */
	result = vkMapMemory(device, memory->memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Succeeded: the pass's output is mapped. */
	memory->host = map;
	return 0;
}

/* Gives back a slot's buffer, memory and mapping. */
static void
pictures_slot_destroy(
	struct kwl_record_pictures *pictures,
	struct pictures_slot *memory)
{
	/* The buffer and its memory (a mapping of it goes with it). */
	if (memory->buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(pictures->device.device, memory->buffer, NULL);

	/* Then its memory. */
	if (memory->memory != VK_NULL_HANDLE)
		vkFreeMemory(pictures->device.device, memory->memory, NULL);

	/* The recorder's shared memory. */
	if (memory->shared != NULL)
		(void)munmap(memory->shared, memory->bytes);

	/* Nothing of the slot is left. */
	memset(memory, 0, sizeof(*memory));
}

/* Records one image layout change of a whole colour image into the frame's list. */
static void
pictures_barrier(
	struct kwl_list *command,
	VkImage image,
	VkImageLayout from,
	VkImageLayout to,
	VkAccessFlags source_access,
	VkAccessFlags destination_access,
	VkPipelineStageFlags source_stage,
	VkPipelineStageFlags destination_stage)
{
	VkImageMemoryBarrier barrier;

	/* The whole colour image. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = source_access;
	barrier.dstAccessMask = destination_access;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	kwl_list_pipeline_barrier(command, source_stage, destination_stage, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/* Finds a slot the compositor has: 1 with its index, 0 when none. */
static int
pictures_slot_find(
	const struct kwl_record_pictures *pictures,
	uint32_t *index)
{
	uint32_t slot;

	/* The first free one. */
	for (slot = 0U; slot < RECORD_SLOTS_MAX; slot++) {
		if (pictures->slots[slot].state == PICTURES_SLOT_FREE)
			break;
	}

	/* The recorder holds them all. */
	if (slot == RECORD_SLOTS_MAX)
		return 0;

	/* Succeeded: the free one found. */
	*index = slot;
	return 1;
}

/* Gives a grab and a slot to the lane. */
static void
pictures_give(
	struct kwl_record_pictures *pictures,
	struct pictures_grab *grab,
	uint32_t index)
{
	/* Both are the lane's until the job is taken back. */
	grab->state = PICTURES_GRAB_LANE;
	grab->slot = index;
	grab->error = 0;
	pictures->slots[index].state = PICTURES_SLOT_LANE;
	kwl_lane_submit(&pictures->lane, &grab->lane, &pictures_ops, 0U);
}

/* Gives the picture waiting for a slot to the lane when one is free. */
static void
pictures_dispatch(
	struct kwl_record_pictures *pictures)
{
	uint32_t slot;
	unsigned index;
	int found;

	/* A failed conversion ends the pictures. */
	if (pictures->error != 0)
		return;

	/* The one picture waiting, if any, and a slot for it. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state != PICTURES_GRAB_READY)
			continue;

		/* The first that waits, and a slot for it. */
		found = pictures_slot_find(pictures, &slot);
		if (found)
			pictures_give(pictures, &pictures->grabs[index], slot);

		/* Only one picture waits at a time. */
		return;
	}
}

/* Converts a grab into a slot and waits for it (on the lane's thread): 0 or an errno value. */
static int
pictures_convert(
	struct kwl_record_pictures *pictures,
	struct pictures_grab *grab,
	struct pictures_slot *memory)
{
	VkCommandBufferBeginInfo begin;
	VkSubmitInfo submit;
	VkMappedMemoryRange range;
	VkDevice device;
	VkResult result;
	uint32_t rows;
	unsigned plane;

	/* A conversion before this one still holds the command buffer. */
	if (pictures->stalled)
		return EIO;

	/* The NV12 pass of the grab into the slot's buffer. */
	device = pictures->device.device;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(pictures->command, &begin);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The pass of the grab. */
	kwl_nv12_record(pictures->nv12, pictures->command, grab->set, &memory->target);
	result = vkEndCommandBuffer(pictures->command);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* Submitted under the queue's lock, then waited for without it. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &pictures->command;
	(void)pthread_mutex_lock(pictures->device.queue_lock);

	result = vkQueueSubmit(pictures->device.queue, 1U, &submit, pictures->fence);

	(void)pthread_mutex_unlock(pictures->device.queue_lock);

	/* A refused submission or a device that does not finish ends the pictures. */
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The fence's wait, with a limit. */
	result = vkWaitForFences(device, 1U, &pictures->fence, VK_TRUE, PICTURES_WAIT_NS);
	if (result != VK_SUCCESS) {
		pictures->stalled = 1;
		return EIO;
	}

	/* For the next conversion. */
	result = vkResetFences(device, 1U, &pictures->fence);
	if (result != VK_SUCCESS)
		return pictures_error_of(result);

	/* The recorder's GPU memory holds the picture already. */
	if (memory->kind != RECORD_SLOT_SHARED)
		return 0;

	/* What the device wrote is made visible to the CPU. */
	if (!memory->coherent) {
		memset(&range, 0, sizeof(range));
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = memory->memory;
		range.size = VK_WHOLE_SIZE;
		result = vkInvalidateMappedMemoryRanges(device, 1U, &range);
		if (result != VK_SUCCESS)
			return pictures_error_of(result);
	}

	/* Each plane's rows into the recorder's memory. */
	rows = pictures->size.coded_height;
	for (plane = 0U; plane < 2U; plane++) {
		memcpy(memory->shared + memory->target.offset[plane], memory->host + memory->target.offset[plane],
		    (size_t)memory->target.pitch[plane] * rows);
		rows /= 2U;
	}

	/* Succeeded: the picture is in the recorder's memory. */
	return 0;
}

/* Converts one picture, on the lane's thread. */
static void
pictures_run(
	struct kwl_lane_job *lane)
{
	struct pictures_grab *grab;
	struct kwl_record_pictures *pictures;

	/* The job is the grab's first member. */
	grab = (struct pictures_grab *)lane;
	pictures = grab->pictures;
	grab->error = pictures_convert(pictures, grab, &pictures->slots[grab->slot]);
}

/* Takes a converted picture back on the main thread: sends its slot and keeps its grab. */
static void
pictures_done(
	void *context,
	struct kwl_lane_job *lane)
{
	struct kwl_record_pictures *pictures;
	struct pictures_grab *grab;
	struct pictures_slot *memory;
	unsigned index;

	/* The job is the grab's first member. */
	pictures = context;
	grab = (struct pictures_grab *)lane;
	memory = &pictures->slots[grab->slot];

	/* A failed conversion gives both back and ends the pictures. */
	if (grab->error != 0) {
		if (pictures->error == 0)
			pictures->error = grab->error;

		/* The slot goes back and the grab is free. */
		memory->state = PICTURES_SLOT_FREE;
		grab->state = PICTURES_GRAB_FREE;
		return;
	}

	/* The older kept picture is not needed any more. */
	for (index = 0U; index < KWL_RECORD_GRABS; index++) {
		if (pictures->grabs[index].state == PICTURES_GRAB_KEPT)
			pictures->grabs[index].state = PICTURES_GRAB_FREE;
	}

	/* The newest picture is kept to be sent again. */
	grab->state = PICTURES_GRAB_KEPT;

	/* At the close nothing is sent. */
	if (pictures->send == NULL) {
		memory->state = PICTURES_SLOT_FREE;
		return;
	}

	/* The slot is the recorder's from its PICTURE. */
	memory->state = PICTURES_SLOT_LENT;
	pictures->send(pictures->context, grab->slot, grab->time_ns);
}

/* Takes back a job the lane did not run (only at its stop): the grab is part of the pictures, so nothing is freed. */
static void
pictures_drop(
	struct kwl_lane_job *lane)
{
	struct pictures_grab *grab;

	/* The grab is free again. */
	grab = (struct pictures_grab *)lane;
	grab->state = PICTURES_GRAB_FREE;
}

/* Gives the errno value of a Vulkan result. */
static int
pictures_error_of(
	VkResult result)
{
	/* Memory is told apart from every other failure. */
	if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return ENOMEM;

	/* Every other failure. */
	return EIO;
}
