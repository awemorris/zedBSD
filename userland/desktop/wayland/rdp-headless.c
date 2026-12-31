/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Headless offscreen Vulkan render target, H.264 encoding of its picture
 * (remote-encoder.h), and socketpair IPC for wayland --headless.
 */

#include "rdp-headless.h"
#include "rdp-headless-out.h"
#include "host-read-rules.h"
#include "kwl.h"
#include "data.h"
#include "remote-encoder.h"
#include "userland/desktop/libmedia/media-encoder.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

struct kwl_rdp {
	int fd;
	int wake_fd;
	VkDevice device;
	VkPhysicalDevice physical;
	VkQueue queue;
	uint32_t queue_family;
	VkCommandPool cmd_pool;
	VkCommandBuffer cmd_buf;
	VkFence copy_fence;
	VkImage image;
	VkDeviceMemory image_mem;
	VkBuffer staging;
	VkDeviceMemory staging_mem;
	void *mapped;
	size_t staging_size;
	/* 1 when the compositor is in the bridge's form, which is the only form that reads the picture in place. */
	unsigned bridge;
	/* How the picture is read back: KWL_READBACK_COPY or KWL_READBACK_MAP. */
	unsigned mode;
	/* MAP only: the image's own memory mapped (the image's first pixel, past its layout offset), and the bytes between rows. */
	void *image_map;
	void *image_base;
	VkDeviceSize image_offset;
	VkDeviceSize image_pitch;
	/* MAP only: the picture with its rows packed, which is what the caller is given; the render thread writes it. */
	uint8_t *packed;
	/* MAP only: the recorded barriers that make the image readable by the processor and give it back to the compositor, and the fences of their submissions (made signaled). */
	VkCommandBuffer to_host;
	VkCommandBuffer to_present;
	VkFence host_fence;
	VkFence present_fence;
	/* MAP only: 1 while the image is in the general layout (the host's barrier went through and the restoring one has not been submitted). */
	unsigned layout_general;
	/* MAP only: set when a fence could not be made again after a failed submission; every read back then fails. */
	unsigned map_failed;
	uint32_t width;
	uint32_t height;
	/* The encoder of the picture and its NV12 copy, made only with a channel to rdpd. */
	struct kwl_remote_encoder remote;
	unsigned force_key;
	unsigned refine_key;
	unsigned need_refine;
	unsigned pending_frame;
	/* When the last frame went out, in kwl_milliseconds' clock cut to 32 bits (read with wrapping differences; a 32 bit platform has no lock-free 64 bit atomic). */
	uint32_t last_send_ms;
	uint64_t last_hash;
	/* Set once the channel to rdpd is lost; read and written atomically from both threads. */
	int closed;
	/* Why and where the channel was lost, kept for the log (written under out_lock before closed is set). */
	int close_errno;
	const char *close_site;
	/* The frame being sent to rdpd, which the render thread fills and either thread sends; out_lock guards it and the counters. */
	struct kwl_rdp_out out;
	pthread_mutex_t out_lock;
	/* Frames sent and dropped, and the KiB sent, for the log (under out_lock). */
	uint32_t stat_sent;
	uint32_t stat_dropped;
	uint32_t stat_kib;
	/* When the counters were last logged (the main thread only), and what they were then. */
	uint32_t stat_ms;
	uint32_t stat_shown_sent;
	uint32_t stat_shown_dropped;
	/* Whether the loss of the channel has been logged (the main thread only). */
	int closed_logged;
	uint8_t ctrl_buf[KWL_RDP_CTRL_HDR_SIZE];
	size_t ctrl_used;
	/* The clipboard, the main thread's alone: the desktop's text waiting for the send buffer (NULL for none). */
	char *clip_text;
	size_t clip_text_length;
	/* The text rdpd is sending: clip_in_length bytes are due, 0 between messages. */
	size_t clip_in_length;
	size_t clip_in_used;
	/* Set while rdpd's text is put on the desktop's clipboard, so that it is not sent back. */
	unsigned clip_quiet;
	char clip_in[KWL_RDP_CLIP_MAX];
};

static uint32_t find_mem_type(VkPhysicalDevice physical, uint32_t filter, VkMemoryPropertyFlags props);
static void rdp_destroy_targets(struct kwl_rdp *rdp);
static int rdp_create_targets(struct kwl_rdp *rdp, uint32_t width, uint32_t height);
static int rdp_create_copy_targets(struct kwl_rdp *rdp, uint32_t width, uint32_t height);
static void rdp_image_release(struct kwl_rdp *rdp);
static void rdp_map_release(struct kwl_rdp *rdp);
static void rdp_probe_linear(struct kwl_rdp *rdp, uint32_t width, uint32_t height, int *linear_ok, int *picked, uint32_t *type_index, int *pitch_ok);
static int rdp_map_start(struct kwl_rdp *rdp, uint32_t width, uint32_t height, uint32_t type_index);
static int rdp_map_record(struct kwl_rdp *rdp);
static int rdp_fence_make(struct kwl_rdp *rdp, VkFence *fence);
static int rdp_fence_submit(struct kwl_rdp *rdp, pthread_mutex_t *queue_lock, VkCommandBuffer command, VkFence *fence);
static int rdp_restore_layout(struct kwl_rdp *rdp, pthread_mutex_t *queue_lock);
static int rdp_read_back_map(struct kwl_rdp *rdp, pthread_mutex_t *queue_lock, uint32_t width, uint32_t height, const void **pixels);
static void rdp_mark_closed(struct kwl_rdp *rdp, const char *site, int error);
static int rdp_flush_locked(struct kwl_rdp *rdp, const char *site);
static int rdp_report_closed(struct kwl_server *server, struct kwl_rdp *rdp);
static void rdp_clip_flush(struct kwl_rdp *rdp);
static void rdp_clip_take(struct kwl_server *server, struct kwl_rdp *rdp);
static void rdp_clip_drop(struct kwl_rdp *rdp);
static void rdp_erase(char *bytes, size_t length);

static uint32_t
find_mem_type(
	VkPhysicalDevice physical,
	uint32_t filter,
	VkMemoryPropertyFlags props)
{
	VkPhysicalDeviceMemoryProperties mem_props;
	uint32_t i;
	vkGetPhysicalDeviceMemoryProperties(physical, &mem_props);
	for (i = 0U; i < mem_props.memoryTypeCount; i++) {
		if ((filter & (1U << i)) != 0U &&
		    (mem_props.memoryTypes[i].propertyFlags & props) == props)
			return i;
	}

	/* No matching memory type was found. */
	return UINT32_MAX;
}

static void
rdp_destroy_targets(
	struct kwl_rdp *rdp)
{
	/* Closes the encoder first, and frees its picture. */
	kwl_remote_encoder_close(&rdp->remote);

	/* Releases what the in-place readback made: the mapping, the packed picture, the barriers and their fences. */
	rdp_map_release(rdp);

	/* Unmaps and releases the host staging buffer. */
	if (rdp->mapped != NULL && rdp->staging_mem != VK_NULL_HANDLE) {
		vkUnmapMemory(rdp->device, rdp->staging_mem);
		rdp->mapped = NULL;
	}

	/* Destroys the Vulkan staging buffer. */
	if (rdp->staging != VK_NULL_HANDLE) {
		vkDestroyBuffer(rdp->device, rdp->staging, NULL);
		rdp->staging = VK_NULL_HANDLE;
	}

	/* Frees staging buffer memory. */
	if (rdp->staging_mem != VK_NULL_HANDLE) {
		vkFreeMemory(rdp->device, rdp->staging_mem, NULL);
		rdp->staging_mem = VK_NULL_HANDLE;
	}

	/* Destroys the offscreen render target image and frees its memory. */
	rdp_image_release(rdp);
}

/* Destroys the offscreen image and frees its memory; the image's mapping, if any, must already be gone. */
static void
rdp_image_release(
	struct kwl_rdp *rdp)
{
	/* Destroys the offscreen render target image. */
	if (rdp->image != VK_NULL_HANDLE) {
		vkDestroyImage(rdp->device, rdp->image, NULL);
		rdp->image = VK_NULL_HANDLE;
	}

	/* Frees offscreen image device memory. */
	if (rdp->image_mem != VK_NULL_HANDLE) {
		vkFreeMemory(rdp->device, rdp->image_mem, NULL);
		rdp->image_mem = VK_NULL_HANDLE;
	}
}

/*
 * Releases what the in-place readback made, each part only if it was made
 * (an open that failed part way through reaches here too).  The device is
 * idle: open's own failure never submitted anything, and a resize or a close
 * waits for the device first, so the fences are not waited for.
 */
static void
rdp_map_release(
	struct kwl_rdp *rdp)
{
	/* Unmaps the image's memory. */
	if (rdp->image_base != NULL && rdp->image_mem != VK_NULL_HANDLE) {
		vkUnmapMemory(rdp->device, rdp->image_mem);
	}
	rdp->image_base = NULL;
	rdp->image_map = NULL;
	rdp->image_pitch = 0U;
	rdp->image_offset = 0U;

	/* Frees the packed picture. */
	free(rdp->packed);
	rdp->packed = NULL;

	/* Frees the two recorded barriers. */
	if (rdp->to_host != VK_NULL_HANDLE) {
		vkFreeCommandBuffers(rdp->device, rdp->cmd_pool, 1U, &rdp->to_host);
		rdp->to_host = VK_NULL_HANDLE;
	}
	if (rdp->to_present != VK_NULL_HANDLE) {
		vkFreeCommandBuffers(rdp->device, rdp->cmd_pool, 1U, &rdp->to_present);
		rdp->to_present = VK_NULL_HANDLE;
	}

	/* Destroys their fences. */
	if (rdp->host_fence != VK_NULL_HANDLE) {
		vkDestroyFence(rdp->device, rdp->host_fence, NULL);
		rdp->host_fence = VK_NULL_HANDLE;
	}
	if (rdp->present_fence != VK_NULL_HANDLE) {
		vkDestroyFence(rdp->device, rdp->present_fence, NULL);
		rdp->present_fence = VK_NULL_HANDLE;
	}

	/* The image is back in the layout the compositor draws from, as it is made. */
	rdp->layout_general = 0U;
	rdp->map_failed = 0U;
	rdp->mode = KWL_READBACK_COPY;
}

/*
 * Makes a fence that is already signaled, so that the first wait on it
 * returns at once.
 */
static int
rdp_fence_make(
	struct kwl_rdp *rdp,
	VkFence *fence)
{
	VkFenceCreateInfo info;
	VkResult result;

	/* The fence starts signaled. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
	result = vkCreateFence(rdp->device, &info, NULL, fence);
	if (result != VK_SUCCESS) {
		*fence = VK_NULL_HANDLE;
		return EIO;
	}

	/* Succeeded: *fence is a signaled fence. */
	return 0;
}

/*
 * Finds out whether the picture can be read in place and what that takes.
 *
 * Makes the output image as a linear one (rdp->image; the caller destroys it
 * if the picture is read another way), then reports whether the device makes
 * such an image (*linear_ok), whether a memory type lets the processor use
 * it in place (*picked and *type_index, by kwl_host_read_type_pick) and
 * whether its rows are at least as long as the picture's (*pitch_ok).  The
 * row pitch and the offset of the first row are kept in the rdp's
 * image_pitch and image_offset.
 *
 * Procedure referenced: the Vulkan 1.0 specification, the rules for a host's
 * access to a linear image (vkGetImageSubresourceLayout and the image
 * layouts that allow it).
 */
static void
rdp_probe_linear(
	struct kwl_rdp *rdp,
	uint32_t width,
	uint32_t height,
	int *linear_ok,
	int *picked,
	uint32_t *type_index,
	int *pitch_ok)
{
	VkImageCreateInfo img_info;
	VkImageFormatProperties props;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkMemoryRequirements req;
	VkPhysicalDeviceMemoryProperties mem_props;
	uint32_t flags[KWL_MEMORY_TYPES_MAX];
	uint32_t count;
	uint32_t index;
	VkResult result;
	int error;

	/* Nothing is known to work yet. */
	*linear_ok = 0;
	*picked = 0;
	*type_index = 0U;
	*pitch_ok = 0;

	/* Asks whether the device makes a linear image of the output's format and usage. */
	result = vkGetPhysicalDeviceImageFormatProperties(rdp->physical,
							   VK_FORMAT_B8G8R8A8_UNORM,
							   VK_IMAGE_TYPE_2D,
							   VK_IMAGE_TILING_LINEAR,
							   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
							   VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
							   0U,
							   &props);
	if (result != VK_SUCCESS)
		return;
	if (props.maxExtent.width < width || props.maxExtent.height < height)
		return;

	/* Makes the image. */
	memset(&img_info, 0, sizeof(img_info));
	img_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	img_info.imageType = VK_IMAGE_TYPE_2D;
	img_info.format = VK_FORMAT_B8G8R8A8_UNORM;
	img_info.extent.width = width;
	img_info.extent.height = height;
	img_info.extent.depth = 1U;
	img_info.mipLevels = 1U;
	img_info.arrayLayers = 1U;
	img_info.samples = VK_SAMPLE_COUNT_1_BIT;
	img_info.tiling = VK_IMAGE_TILING_LINEAR;
	img_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
			 VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	img_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(rdp->device, &img_info, NULL, &rdp->image);
	if (result != VK_SUCCESS) {
		rdp->image = VK_NULL_HANDLE;
		return;
	}
	*linear_ok = 1;

	/* The memory types the image accepts, among the device's, and which of them the processor can use in place. */
	vkGetImageMemoryRequirements(rdp->device, rdp->image, &req);
	vkGetPhysicalDeviceMemoryProperties(rdp->physical, &mem_props);
	count = mem_props.memoryTypeCount;
	if (count > KWL_MEMORY_TYPES_MAX)
		count = KWL_MEMORY_TYPES_MAX;
	for (index = 0U;
	     index < count;
	     index++)
		flags[index] = (uint32_t)mem_props.memoryTypes[index].propertyFlags;
	error = kwl_host_read_type_pick(flags, count, mem_props.memoryHeapCount, req.memoryTypeBits, type_index);
	if (error == 0)
		*picked = 1;

	/* Where the rows are, which the layout of a linear image says. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	memset(&layout, 0, sizeof(layout));
	vkGetImageSubresourceLayout(rdp->device, rdp->image, &subresource, &layout);
	rdp->image_pitch = layout.rowPitch;
	rdp->image_offset = layout.offset;
	if (layout.rowPitch >= (VkDeviceSize)width * 4U)
		*pitch_ok = 1;
}

/*
 * Gives the linear output image its memory and maps it, and makes what each
 * read back needs: the packed picture, the two barriers and their fences.
 *
 * Returns 0, ENOMEM (the packed picture) or EIO (a Vulkan call failed; the
 * caller reads the picture the other way).  The caller releases whatever was
 * made on an error.
 */
static int
rdp_map_start(
	struct kwl_rdp *rdp,
	uint32_t width,
	uint32_t height,
	uint32_t type_index)
{
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	void *base;
	VkResult result;
	int error;

	/* Allocates the image's memory in the type picked. */
	vkGetImageMemoryRequirements(rdp->device, rdp->image, &req);
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = type_index;
	result = vkAllocateMemory(rdp->device, &alloc, NULL, &rdp->image_mem);
	if (result != VK_SUCCESS) {
		rdp->image_mem = VK_NULL_HANDLE;
		return EIO;
	}

	/* Binds the memory to the image. */
	result = vkBindImageMemory(rdp->device, rdp->image, rdp->image_mem, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	/* Maps all of it; the picture's first row is the layout's offset into the mapping. */
	base = NULL;
	result = vkMapMemory(rdp->device, rdp->image_mem, 0U, VK_WHOLE_SIZE, 0U, &base);
	if (result != VK_SUCCESS)
		return EIO;
	rdp->image_base = base;
	rdp->image_map = (uint8_t *)base + rdp->image_offset;

	/* The packed picture, which the caller reads. */
	rdp->packed = (uint8_t *)malloc((size_t)width * (size_t)height * 4U);
	if (rdp->packed == NULL)
		return ENOMEM;

	/* The fences, signaled, and the barriers. */
	error = rdp_fence_make(rdp, &rdp->host_fence);
	if (error != 0)
		return error;
	error = rdp_fence_make(rdp, &rdp->present_fence);
	if (error != 0)
		return error;
	error = rdp_map_record(rdp);
	if (error != 0)
		return error;

	/* Succeeded: the picture can be read in place. */
	rdp->mode = KWL_READBACK_MAP;
	return 0;
}

/*
 * Records the two barriers of the in-place readback, once, for the image's
 * life.
 *
 * to_host moves the image from the layout the compositor leaves it in
 * (presentation) to the general layout, which a host may read a linear image
 * in, and makes the GPU's writes visible to the host.  The source covers all
 * commands and every kind of write, because the frame's last write can be a
 * transfer (a restored picture, a capture) as well as a draw.  to_present
 * moves the image back, for the frame that draws next.
 *
 * Procedure referenced: the Vulkan 1.0 specification, the rules for a host's
 * access to a linear image (the general layout and the host read access of
 * a memory barrier).
 */
static int
rdp_map_record(
	struct kwl_rdp *rdp)
{
	VkCommandBufferAllocateInfo cmd_info;
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkResult result;

	/* Allocates the barrier to the host's side. */
	memset(&cmd_info, 0, sizeof(cmd_info));
	cmd_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmd_info.commandPool = rdp->cmd_pool;
	cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmd_info.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(rdp->device, &cmd_info, &rdp->to_host);
	if (result != VK_SUCCESS) {
		rdp->to_host = VK_NULL_HANDLE;
		return EIO;
	}

	/* Records it: presentation to general, the GPU's writes made visible to the host's reads. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	result = vkBeginCommandBuffer(rdp->to_host, &begin);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = rdp->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(rdp->to_host,
			     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			     VK_PIPELINE_STAGE_HOST_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	result = vkEndCommandBuffer(rdp->to_host);
	if (result != VK_SUCCESS)
		return EIO;

	/* Allocates the barrier that gives the image back. */
	result = vkAllocateCommandBuffers(rdp->device, &cmd_info, &rdp->to_present);
	if (result != VK_SUCCESS) {
		rdp->to_present = VK_NULL_HANDLE;
		return EIO;
	}

	/* Records it: general back to presentation, for the next frame to draw into. */
	result = vkBeginCommandBuffer(rdp->to_present, &begin);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.srcAccessMask = 0U;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = rdp->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(rdp->to_present,
			     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	result = vkEndCommandBuffer(rdp->to_present);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: both barriers are recorded. */
	return 0;
}

/*
 * Makes the output image the other way: an optimal image the GPU copies into
 * the staging buffer, which is host memory the processor reads.
 */
static int
rdp_create_copy_targets(
	struct kwl_rdp *rdp,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo img_info;
	VkBufferCreateInfo buf_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	uint32_t mem_type;
	VkResult res;
	memset(&img_info, 0, sizeof(img_info));
	img_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	img_info.imageType = VK_IMAGE_TYPE_2D;
	img_info.format = VK_FORMAT_B8G8R8A8_UNORM;
	img_info.extent.width = width;
	img_info.extent.height = height;
	img_info.extent.depth = 1U;
	img_info.mipLevels = 1U;
	img_info.arrayLayers = 1U;
	img_info.samples = VK_SAMPLE_COUNT_1_BIT;
	img_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	img_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
			 VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	img_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	res = vkCreateImage(rdp->device, &img_info, NULL, &rdp->image);
	if (res != VK_SUCCESS)
		return EIO;
	vkGetImageMemoryRequirements(rdp->device, rdp->image, &req);
	mem_type = find_mem_type(rdp->physical, req.memoryTypeBits,
				 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (mem_type == UINT32_MAX)
		return EIO;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_type;
	res = vkAllocateMemory(rdp->device, &alloc, NULL, &rdp->image_mem);
	if (res != VK_SUCCESS)
		return EIO;
	res = vkBindImageMemory(rdp->device, rdp->image, rdp->image_mem, 0U);
	if (res != VK_SUCCESS)
		return EIO;
	memset(&buf_info, 0, sizeof(buf_info));
	buf_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buf_info.size = rdp->staging_size;
	buf_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	res = vkCreateBuffer(rdp->device, &buf_info, NULL, &rdp->staging);
	if (res != VK_SUCCESS)
		return EIO;
	vkGetBufferMemoryRequirements(rdp->device, rdp->staging, &req);
	mem_type = find_mem_type(rdp->physical, req.memoryTypeBits,
				 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
				 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (mem_type == UINT32_MAX)
		return EIO;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_type;
	res = vkAllocateMemory(rdp->device, &alloc, NULL, &rdp->staging_mem);
	if (res != VK_SUCCESS)
		return EIO;
	res = vkBindBufferMemory(rdp->device, rdp->staging, rdp->staging_mem, 0U);
	if (res != VK_SUCCESS)
		return EIO;
	res = vkMapMemory(rdp->device, rdp->staging_mem, 0U, rdp->staging_size,
			  0U, &rdp->mapped);
	if (res != VK_SUCCESS)
		return EIO;
	return 0;
}

static int
rdp_create_targets(
	struct kwl_rdp *rdp,
	uint32_t width,
	uint32_t height)
{
	const char *env;
	const char *reason;
	uint32_t type_index;
	unsigned mode;
	int linear_ok;
	int picked;
	int pitch_ok;
	int bad_env;
	int error;
	kwl_rdp_clamp_size(&width, &height);
	rdp->width = width;
	rdp->height = height;
	rdp->staging_size = (size_t)width * (size_t)height * 4U;

	/*
	 * In the bridge's form the picture is read in place when the device
	 * allows it: a linear image in memory the processor reads at memory
	 * speed.  KWL_RDP_READBACK=copy (a diagnostic) keeps the copy through a
	 * buffer, to compare the two.  Other forms never read in place.
	 */
	rdp->mode = KWL_READBACK_COPY;
	linear_ok = 0;
	picked = 0;
	pitch_ok = 0;
	type_index = 0U;
	env = NULL;
	if (rdp->bridge) {
		env = getenv("KWL_RDP_READBACK");
		rdp_probe_linear(rdp, width, height, &linear_ok, &picked, &type_index, &pitch_ok);
	}
	bad_env = 0;
	mode = kwl_readback_mode_pick(rdp->bridge, env, picked, linear_ok, &reason, &bad_env);

	/* A row shorter than the picture's cannot be read in place. */
	if (mode == KWL_READBACK_MAP && !pitch_ok) {
		mode = KWL_READBACK_COPY;
		reason = "pitch";
	}

	/* Gives the linear image its memory and maps it; if that fails, the picture is copied after all. */
	if (mode == KWL_READBACK_MAP) {
		error = rdp_map_start(rdp, width, height, type_index);
		if (error == ENOMEM)
			return error;
		if (error != 0) {
			rdp_map_release(rdp);
			rdp_image_release(rdp);
			mode = KWL_READBACK_COPY;
			reason = "map-failed";
		}
	}

	/* A linear image made only to look at is not the output's image when the picture is copied. */
	if (mode == KWL_READBACK_COPY)
		rdp_image_release(rdp);

	/* Says how the picture is read back. */
	if (mode == KWL_READBACK_MAP) {
		printf("KWL RDP readback mode=map reason=%s pitch=%llu bad_env=%d\n", reason, (unsigned long long)rdp->image_pitch, bad_env);
	} else {
		printf("KWL RDP readback mode=copy reason=%s pitch=0 bad_env=%d\n", reason, bad_env);
	}

	/* The copy's image and staging buffer. */
	if (mode == KWL_READBACK_COPY) {
		error = rdp_create_copy_targets(rdp, width, height);
		if (error != 0)
			return error;
	}

	/*
	 * Without a channel to rdpd nothing is encoded: the picture is only
	 * read back, so the encoder and its picture are not made.
	 */
	if (rdp->fd < 0)
		return 0;

	/* Opens the encoder, the hardware one when the machine has one. */
	error = kwl_remote_encoder_open(&rdp->remote, "RDP", width, height);
	if (error != 0)
		return error;

	/* The first picture the new encoder is given is a key frame. */
	__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);
	return 0;
}

/* Initializes headless Vulkan offscreen image, staging buffer, and H.264 encoder. */
int
kwl_rdp_open(
	struct kwl_server *server,
	void *device,
	void *physical,
	void *queue,
	uint32_t queue_family,
	uint32_t width,
	uint32_t height,
	int bridge,
	void *out_image)
{
	struct kwl_rdp *rdp;
	VkCommandPoolCreateInfo pool_info;
	VkCommandBufferAllocateInfo cmd_info;
	VkFenceCreateInfo fence_info;
	VkResult res;
	int err;
	rdp = (struct kwl_rdp *)calloc(1U, sizeof(*rdp));
	if (rdp == NULL)
		return ENOMEM;
	rdp->fd = server->rdp_fd;
	rdp->wake_fd = server->wake[1];
	rdp->device = (VkDevice)device;
	rdp->physical = (VkPhysicalDevice)physical;
	rdp->queue = (VkQueue)queue;
	rdp->queue_family = queue_family;
	rdp->bridge = (bridge != 0) ? 1U : 0U;
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool_info.queueFamilyIndex = queue_family;
	res = vkCreateCommandPool(rdp->device, &pool_info, NULL, &rdp->cmd_pool);
	if (res != VK_SUCCESS) {
		free(rdp);
		return EIO;
	}

	/* Allocates the primary copy command buffer. */
	memset(&cmd_info, 0, sizeof(cmd_info));
	cmd_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmd_info.commandPool = rdp->cmd_pool;
	cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmd_info.commandBufferCount = 1U;
	res = vkAllocateCommandBuffers(rdp->device, &cmd_info, &rdp->cmd_buf);
	if (res != VK_SUCCESS) {
		vkDestroyCommandPool(rdp->device, rdp->cmd_pool, NULL);
		free(rdp);
		return EIO;
	}

	/* Creates the fence used to wait on staging readback. */
	memset(&fence_info, 0, sizeof(fence_info));
	fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	res = vkCreateFence(rdp->device, &fence_info, NULL, &rdp->copy_fence);
	if (res != VK_SUCCESS) {
		vkDestroyCommandPool(rdp->device, rdp->cmd_pool, NULL);
		free(rdp);
		return EIO;
	}

	/* Allocates the offscreen image, staging buffer, and H.264 encoder. */
	err = rdp_create_targets(rdp, width, height);

	/* The frame buffer toward rdpd and the lock that guards it. */
	if (err == 0) {
		kwl_rdp_out_init(&rdp->out);
		err = pthread_mutex_init(&rdp->out_lock, NULL);
		if (err != 0)
			kwl_rdp_out_free(&rdp->out);
	}
	if (err != 0) {
		rdp_destroy_targets(rdp);
		vkDestroyFence(rdp->device, rdp->copy_fence, NULL);
		vkDestroyCommandPool(rdp->device, rdp->cmd_pool, NULL);
		free(rdp);
		return err;
	}

	/* Publishes the headless state on the compositor server. */
	server->rdp = rdp;
	if (out_image != NULL)
		*(VkImage *)out_image = rdp->image;
	return 0;
}

/*
 * Recreates offscreen image and encoder for a dynamic resize, the old ones
 * gone first; *out_image is the image there is now.  An error leaves none
 * (VK_NULL_HANDLE) and no size, so that the next call makes them whatever
 * its size.
 */
int
kwl_rdp_resize(
	struct kwl_server *server,
	uint32_t width,
	uint32_t height,
	void *out_image)
{
	struct kwl_rdp *rdp;
	int err;
	rdp = server->rdp;
	if (rdp == NULL)
		return EINVAL;
	kwl_rdp_clamp_size(&width, &height);
	if (width == rdp->width && height == rdp->height) {
		__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);
		if (out_image != NULL)
			*(VkImage *)out_image = rdp->image;
		return 0;
	}

	/* Waits for the GPU to finish before recreating targets. */
	vkDeviceWaitIdle(rdp->device);
	rdp_destroy_targets(rdp);
	err = rdp_create_targets(rdp, width, height);
	if (err != 0) {
		rdp_destroy_targets(rdp);
		rdp->width = 0U;
		rdp->height = 0U;
		if (out_image != NULL)
			*(VkImage *)out_image = VK_NULL_HANDLE;
		return err;
	}
	if (out_image != NULL)
		*(VkImage *)out_image = rdp->image;
	kwl_output_size_set(server, width, height, 0U, server->scale_wanted);
	server->dirty = 1U;
	return 0;
}

/* Records that the channel to rdpd is lost; the caller holds out_lock, and the first cause is the one kept. */
static void
rdp_mark_closed(
	struct kwl_rdp *rdp,
	const char *site,
	int error)
{
	if (__atomic_load_n(&rdp->closed, __ATOMIC_ACQUIRE) != 0)
		return;
	rdp->close_errno = error;
	rdp->close_site = site;
	__atomic_store_n(&rdp->closed, 1, __ATOMIC_RELEASE);
}

/*
 * Sends what remains of the frame in flight without waiting; the caller holds out_lock.
 * Returns 0 when nothing remains, EAGAIN when the socket is full, or the error
 * that lost the channel (which is then marked closed).
 */
static int
rdp_flush_locked(
	struct kwl_rdp *rdp,
	const char *site)
{
	int err;
	err = kwl_rdp_out_flush(&rdp->out, rdp->fd);
	if (err != 0 && err != EAGAIN)
		rdp_mark_closed(rdp, site, err);
	return err;
}

/*
 * Ends the session when the channel to rdpd was lost (here or on the render
 * thread): says so once, shuts the socket down so rdpd sees the end and stops,
 * and fails the compositor.  Returns 1 when the channel is lost.
 */
static int
rdp_report_closed(
	struct kwl_server *server,
	struct kwl_rdp *rdp)
{
	if (__atomic_load_n(&rdp->closed, __ATOMIC_ACQUIRE) == 0)
		return 0;
	if (!rdp->closed_logged) {
		rdp->closed_logged = 1;
		printf("KWL RDP closed site=%s errno=%d\n", rdp->close_site != NULL ? rdp->close_site : "?", rdp->close_errno);
		(void)shutdown(rdp->fd, SHUT_RDWR);
	}
	server->failed = 1;
	return 1;
}

/*
 * Reads the rendered offscreen image back to host memory.
 *
 * image points to the VkImage rendered into (it is in the presentation
 * layout and is left in it).  On success *pixels is width x height pixels of
 * 4 bytes (BGRA), rows packed, valid until the next read back: the staging
 * buffer's mapping when the picture is copied, or the packed picture when it
 * is read in place (the image is then read through its own mapping and the
 * rows are packed from it).  queue_lock (NULL for none) is the lock of the
 * queue the submissions are made on; it is held for a submission only, not
 * for a wait.  Returns 0, EINVAL (the size is not the offscreen image's, or
 * an argument is NULL) or EIO (Vulkan failed).
 */
int
kwl_rdp_read_back(
	struct kwl_rdp *rdp,
	pthread_mutex_t *queue_lock,
	const void *image,
	uint32_t width,
	uint32_t height,
	const void **pixels)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy region;
	VkSubmitInfo submit;
	VkResult result;
	int error;

	/* The image and the size must be the ones the staging buffer was made for. */
	if (rdp == NULL || image == NULL || pixels == NULL)
		return EINVAL;
	if (width != rdp->width || height != rdp->height)
		return EINVAL;

	/* The picture read in place has its own path; its barriers were recorded for the image the rdp made. */
	if (rdp->mode == KWL_READBACK_MAP) {
		if (*(const VkImage *)image != rdp->image)
			return EINVAL;
		error = rdp_read_back_map(rdp, queue_lock, width, height, pixels);
		if (error != 0)
			return error;

		/* Succeeded: the packed picture is in *pixels. */
		return 0;
	}

	/* The copy's fence and command buffer are free again. */
	vkResetFences(rdp->device, 1U, &rdp->copy_fence);
	vkResetCommandBuffer(rdp->cmd_buf, 0U);

	/* Starts recording the copy. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(rdp->cmd_buf, &begin);
	if (result != VK_SUCCESS)
		return EIO;

	/* The image goes from presentation to a copy's source. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.image = *(const VkImage *)image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(rdp->cmd_buf,
			     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			     VK_PIPELINE_STAGE_TRANSFER_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The whole image into the staging buffer, rows packed. */
	memset(&region, 0, sizeof(region));
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = width;
	region.imageExtent.height = height;
	region.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(rdp->cmd_buf, *(const VkImage *)image,
			       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			       rdp->staging, 1U, &region);

	/* Restores PRESENT_SRC_KHR so subsequent partial-damage passes can load it. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.image = *(const VkImage *)image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(rdp->cmd_buf,
			     VK_PIPELINE_STAGE_TRANSFER_BIT,
			     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* Ends the recording. */
	result = vkEndCommandBuffer(rdp->cmd_buf);
	if (result != VK_SUCCESS)
		return EIO;

	/* Submits the copy while holding the queue's lock, which every other submission to that queue takes too. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &rdp->cmd_buf;
	if (queue_lock != NULL)
		pthread_mutex_lock(queue_lock);
	result = vkQueueSubmit(rdp->queue, 1U, &submit, rdp->copy_fence);
	if (queue_lock != NULL)
		pthread_mutex_unlock(queue_lock);
	if (result != VK_SUCCESS)
		return EIO;

	/* Waits for the copy to finish, so that the staging buffer holds the picture. */
	result = vkWaitForFences(rdp->device, 1U, &rdp->copy_fence, VK_TRUE, UINT64_MAX);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the mapping holds the picture. */
	*pixels = rdp->mapped;
	return 0;
}

/*
 * Submits a recorded barrier with a fence of its own, for the in-place
 * readback.
 *
 * Waits for the fence's last submission (the fence is signaled when made, so
 * the first wait returns at once), makes it unsignaled just before the
 * submission, and submits under the queue's lock.  If the submission fails
 * the fence would stay unsignaled for ever, so it is made again; if that
 * fails too, the readback is marked failed.  Returns 0 or EIO.
 */
static int
rdp_fence_submit(
	struct kwl_rdp *rdp,
	pthread_mutex_t *queue_lock,
	VkCommandBuffer command,
	VkFence *fence)
{
	VkSubmitInfo submit;
	VkResult result;
	int error;

	/* Waits until the fence's last submission is over. */
	result = vkWaitForFences(rdp->device, 1U, fence, VK_TRUE, UINT64_MAX);
	if (result != VK_SUCCESS)
		return EIO;

	/* Makes the fence unsignaled, as late as possible. */
	result = vkResetFences(rdp->device, 1U, fence);
	if (result != VK_SUCCESS)
		return EIO;

	/* Submits under the lock every other submission to the queue takes too. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	if (queue_lock != NULL)
		pthread_mutex_lock(queue_lock);
	result = vkQueueSubmit(rdp->queue, 1U, &submit, *fence);
	if (queue_lock != NULL)
		pthread_mutex_unlock(queue_lock);
	if (result == VK_SUCCESS) {
		/* Succeeded: the fence signals when the barrier is through. */
		return 0;
	}

	/* The fence will never signal, and the next wait on it would hang; makes it again. */
	vkDestroyFence(rdp->device, *fence, NULL);
	*fence = VK_NULL_HANDLE;
	error = rdp_fence_make(rdp, fence);
	if (error != 0)
		rdp->map_failed = 1U;

	/* Reports the failed submission. */
	return EIO;
}

/*
 * Gives the image back to the layout the compositor draws from.
 *
 * Does nothing unless the image is in the general layout.  The barrier is
 * submitted and not waited for: the next frame's submission is made after it,
 * on the same queue, so it runs first.  Returns 0 or EIO (the barrier could
 * not be submitted; the image stays marked as general so that the next call
 * tries again).
 */
static int
rdp_restore_layout(
	struct kwl_rdp *rdp,
	pthread_mutex_t *queue_lock)
{
	int error;

	/* The image is already where the compositor expects it. */
	if (rdp->layout_general == 0U)
		return 0;

	/* Submits the barrier back to the presentation layout. */
	error = rdp_fence_submit(rdp, queue_lock, rdp->to_present, &rdp->present_fence);
	if (error != 0)
		return error;

	/* Succeeded: the image is in the presentation layout once the queue gets there. */
	rdp->layout_general = 0U;
	return 0;
}

/*
 * Reads the picture through the image's own mapping.
 *
 * The image goes to the general layout with a host read barrier (to_host)
 * and the host waits for it; the rows are then packed into the buffer the
 * caller reads, and only then is the image given back (to_present), so that
 * the caller never reads while the image is being moved.
 *
 * Procedure referenced: the Vulkan 1.0 specification, the rules for a host's
 * access to a linear image (the general layout, the host read access of a
 * memory barrier, and a fence's signal making the GPU's writes visible to the
 * host).
 */
static int
rdp_read_back_map(
	struct kwl_rdp *rdp,
	pthread_mutex_t *queue_lock,
	uint32_t width,
	uint32_t height,
	const void **pixels)
{
	VkResult result;
	int error;
	int wait_error;
	int pack_error;

	/* A readback whose fences could not be made again does not go on. */
	if (rdp->map_failed != 0U)
		return EIO;

	/* The last picture's restoring barrier did not go out; sends it again first, and refuses to read if it cannot. */
	error = rdp_restore_layout(rdp, queue_lock);
	if (error != 0) {
		printf("KWL RDP readback restore-failed result=%d\n", error);
		return EIO;
	}

	/* Submits the barrier that makes the picture readable by the host. */
	error = rdp_fence_submit(rdp, queue_lock, rdp->to_host, &rdp->host_fence);
	if (error != 0)
		return EIO;

	/* Waits for it: the lock is not held, so other submissions go on. */
	wait_error = 0;
	result = vkWaitForFences(rdp->device, 1U, &rdp->host_fence, VK_TRUE, UINT64_MAX);
	if (result == VK_SUCCESS) {
		rdp->layout_general = 1U;
	} else {
		wait_error = EIO;
	}

	/* Packs the rows into the buffer the caller reads. */
	pack_error = 0;
	if (wait_error == 0) {
		pack_error = kwl_rows_pack(rdp->packed, (const uint8_t *)rdp->image_map, width, height, (size_t)rdp->image_pitch);
	}

	/* Gives the image back; the picture is already copied, so a failure here costs the next read back, not this one. */
	error = rdp_restore_layout(rdp, queue_lock);
	if (error != 0) {
		printf("KWL RDP readback restore-failed result=%d\n", error);
	}

	/* The wait or the packing failed: there is no picture. */
	if (wait_error != 0)
		return EIO;
	if (pack_error != 0)
		return EIO;

	/* Succeeded: the packed picture is valid until the next read back. */
	*pixels = rdp->packed;
	return 0;
}

/* Reads back the rendered offscreen image, encodes H.264 Annex-B AU, and sends it on rdp_fd. */
int
kwl_rdp_encode_and_send(
	struct kwl_rdp *rdp,
	pthread_mutex_t *queue_lock,
	const void *image,
	uint32_t width,
	uint32_t height,
	uint64_t pts_us)
{
	const void *pixels;
	struct media_encoded pkt;
	uint32_t send_flags;
	uint32_t out_flags;
	int err;
	if (rdp == NULL || __atomic_load_n(&rdp->closed, __ATOMIC_ACQUIRE) != 0 || rdp->fd < 0)
		return 0;
	if (width != rdp->width || height != rdp->height)
		return 0;

	/* A frame still in flight is sent on first; while it remains, this one is not made. */
	pthread_mutex_lock(&rdp->out_lock);
	if (kwl_rdp_out_busy(&rdp->out)) {
		err = rdp_flush_locked(rdp, "encode");
		if (err != 0 && err != EAGAIN) {
			pthread_mutex_unlock(&rdp->out_lock);
			if (rdp->wake_fd >= 0)
				kwl_thread_wake(rdp->wake_fd);
			return err;
		}
		if (err == EAGAIN) {
			rdp->stat_dropped++;
			pthread_mutex_unlock(&rdp->out_lock);
			__atomic_store_n(&rdp->pending_frame, 1U, __ATOMIC_RELEASE);
			if (rdp->wake_fd >= 0)
				kwl_thread_wake(rdp->wake_fd);
			return 0;
		}
	}
	pthread_mutex_unlock(&rdp->out_lock);

	/*
	 * A frame is not made while the socket cannot take it.  It is not
	 * encoded, so the encoder's reference is still the last frame sent and
	 * no key frame is needed afterward.
	 */
	{
		struct pollfd pfd;
		pfd.fd = rdp->fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		if (poll(&pfd, 1, 0) == 0) {
			pthread_mutex_lock(&rdp->out_lock);
			rdp->stat_dropped++;
			pthread_mutex_unlock(&rdp->out_lock);
			__atomic_store_n(&rdp->pending_frame, 1U, __ATOMIC_RELEASE);
			if (rdp->wake_fd >= 0)
				kwl_thread_wake(rdp->wake_fd);
			return 0;
		}
	}
	__atomic_store_n(&rdp->pending_frame, 0U, __ATOMIC_RELEASE);

	/* The frame is read back into the staging buffer, then converted for the encoder. */
	err = kwl_rdp_read_back(rdp, queue_lock, image, width, height, &pixels);
	if (err != 0)
		return err;
	kwl_remote_encoder_load(&rdp->remote, (const uint8_t *)pixels, 0);
	send_flags = 0U;
	if (__atomic_exchange_n(&rdp->force_key, 0U, __ATOMIC_ACQ_REL) != 0U)
		send_flags = MEDIA_ENCODE_FORCE_KEY;
	if (__atomic_exchange_n(&rdp->refine_key, 0U, __ATOMIC_ACQ_REL) != 0U) {
		send_flags |= MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY;
		__atomic_store_n(&rdp->need_refine, 0U, __ATOMIC_RELEASE);
	}

	/* Encodes it; a frame that is not made is not sent, so the next one starts over. */
	err = kwl_remote_encoder_encode(&rdp->remote, (int64_t)pts_us, send_flags, &pkt);
	if (err != 0) {
		__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);
		return err;
	}
	if ((send_flags & MEDIA_ENCODE_HIGH_QUALITY) == 0U) {
		unsigned was_refine;
		uint64_t h;
		h = kwl_remote_encoder_hash(&rdp->remote);
		was_refine = __atomic_load_n(&rdp->need_refine, __ATOMIC_ACQUIRE);
		if (was_refine == 0U || h != rdp->last_hash) {
			rdp->last_hash = h;
			__atomic_store_n(&rdp->last_send_ms, (uint32_t)kwl_milliseconds(), __ATOMIC_RELEASE);
			__atomic_store_n(&rdp->need_refine, 1U, __ATOMIC_RELEASE);
			if (was_refine == 0U && rdp->wake_fd >= 0)
				kwl_thread_wake(rdp->wake_fd);
		}
	}
	out_flags = 0U;
	if ((pkt.flags & MEDIA_ENCODED_KEY) != 0U)
		out_flags = KWL_RDP_FRAME_KEY;

	/* Hands the frame to the send buffer, then sends what the socket takes now. */
	pthread_mutex_lock(&rdp->out_lock);
	err = kwl_rdp_out_put(&rdp->out, out_flags, pts_us, (const uint8_t *)pkt.data, pkt.size);
	if (err != 0) {

		/* The encoder's reference includes a frame that is not sent, so the next one starts over. */
		pthread_mutex_unlock(&rdp->out_lock);
		__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);

		/* The clipboard's text took the buffer after it was found free: the picture is drawn again once it went. */
		if (err == EBUSY) {
			__atomic_store_n(&rdp->pending_frame, 1U, __ATOMIC_RELEASE);
			if (rdp->wake_fd >= 0)
				kwl_thread_wake(rdp->wake_fd);
		}
		return err;
	}
	rdp->stat_sent++;
	rdp->stat_kib += (uint32_t)((pkt.size + 1023U) / 1024U);
	err = rdp_flush_locked(rdp, "encode");
	pthread_mutex_unlock(&rdp->out_lock);

	/* The rest of the frame goes when the socket takes more; the main thread is woken to do it. */
	if (err == EAGAIN) {
		__atomic_store_n(&rdp->pending_frame, 1U, __ATOMIC_RELEASE);
		err = 0;
		if (rdp->wake_fd >= 0)
			kwl_thread_wake(rdp->wake_fd);
		return 0;
	}

	/* The channel is lost; the main thread is woken to close the session. */
	if (err != 0 && rdp->wake_fd >= 0)
		kwl_thread_wake(rdp->wake_fd);
	return err;
}

/* Polls rdp_fd for RESIZE / FORCE_KEY control messages from rdpd. */
void
kwl_rdp_poll(
	struct kwl_server *server)
{
	struct kwl_rdp *rdp;
	ssize_t n;
	uint32_t type;
	uint32_t arg1;
	uint32_t arg2;
	uint32_t now_ms;
	uint32_t sent;
	uint32_t dropped;
	uint32_t kib;
	int busy;
	int err;
	int secret;
	void *into;
	size_t room;
	rdp = server->rdp;
	if (rdp == NULL || rdp->fd < 0)
		return;

	/* The channel was lost on the render thread. */
	if (rdp_report_closed(server, rdp))
		return;
	for (;;) {
		/* The text of a clipboard message follows its 12 bytes, in as many reads as it takes. */
		if (rdp->clip_in_length != 0U) {
			into = rdp->clip_in + rdp->clip_in_used;
			room = rdp->clip_in_length - rdp->clip_in_used;
		} else {
			into = rdp->ctrl_buf + rdp->ctrl_used;
			room = sizeof(rdp->ctrl_buf) - rdp->ctrl_used;
		}
		n = read(rdp->fd, into, room);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			err = errno;
			pthread_mutex_lock(&rdp->out_lock);
			rdp_mark_closed(rdp, "read", err);
			pthread_mutex_unlock(&rdp->out_lock);
			break;
		}

		/* Stops compositor if the rdpd IPC peer closed the socket. */
		if (n == 0) {
			pthread_mutex_lock(&rdp->out_lock);
			rdp_mark_closed(rdp, "eof", 0);
			pthread_mutex_unlock(&rdp->out_lock);
			break;
		}

		/* Gathers a clipboard's text; the whole of it goes on the desktop's clipboard. */
		if (rdp->clip_in_length != 0U) {
			rdp->clip_in_used += (size_t)n;
			if (rdp->clip_in_used == rdp->clip_in_length)
				rdp_clip_take(server, rdp);
			continue;
		}

		/* Accumulates and dispatches complete 12-byte control messages. */
		rdp->ctrl_used += (size_t)n;
		if (rdp->ctrl_used == sizeof(rdp->ctrl_buf)) {
			kwl_rdp_unpack_ctrl(rdp->ctrl_buf, &type, &arg1, &arg2);
			rdp->ctrl_used = 0U;
			if (type == KWL_RDP_MSG_RESIZE)
				kwl_compose_headless_resize(server, arg1, arg2);
			else if (type == KWL_RDP_MSG_FORCE_KEY)
				__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);
			else if (type == KWL_RDP_MSG_CLIP) {
				/* A length no side sends means the stream is broken. */
				if (arg1 == 0U || arg1 > KWL_RDP_CLIP_MAX) {
					pthread_mutex_lock(&rdp->out_lock);
					rdp_mark_closed(rdp, "clip", EMSGSIZE);
					pthread_mutex_unlock(&rdp->out_lock);
					break;
				}
				rdp->clip_in_length = arg1;
				rdp->clip_in_used = 0U;
			}
		}
	}

	/* A frame left half sent is finished here, and only then is the next one drawn. */
	if (__atomic_load_n(&rdp->pending_frame, __ATOMIC_ACQUIRE) != 0U) {
		struct pollfd pfd;
		pthread_mutex_lock(&rdp->out_lock);
		busy = kwl_rdp_out_busy(&rdp->out);
		if (busy) {
			(void)rdp_flush_locked(rdp, "poll");
			busy = kwl_rdp_out_busy(&rdp->out);
		}
		pthread_mutex_unlock(&rdp->out_lock);
		pfd.fd = rdp->fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		if (!busy && poll(&pfd, 1, 0) > 0) {
			__atomic_store_n(&rdp->pending_frame, 0U, __ATOMIC_RELEASE);
			server->dirty = 1U;
		}
	}

	/* A clipboard text that waited for the frame before it goes now. */
	rdp_clip_flush(rdp);

	if (rdp_report_closed(server, rdp))
		return;

	/* The counters, every 5 seconds and only when they moved. */
	now_ms = (uint32_t)kwl_milliseconds();
	secret = kwl_input_secret(server);
	if (now_ms - rdp->stat_ms >= 5000U && !secret) {
		rdp->stat_ms = now_ms;
		pthread_mutex_lock(&rdp->out_lock);
		sent = rdp->stat_sent;
		dropped = rdp->stat_dropped;
		kib = rdp->stat_kib;
		pthread_mutex_unlock(&rdp->out_lock);
		if (sent != rdp->stat_shown_sent || dropped != rdp->stat_shown_dropped) {
			rdp->stat_shown_sent = sent;
			rdp->stat_shown_dropped = dropped;
			printf("KWL RDP stat sent=%u dropped=%u kib=%u\n", sent, dropped, kib);
		}
	}
	if (__atomic_load_n(&rdp->need_refine, __ATOMIC_ACQUIRE) != 0U) {
		uint32_t elapsed;
		elapsed = (uint32_t)kwl_milliseconds() - __atomic_load_n(&rdp->last_send_ms, __ATOMIC_ACQUIRE);
		/* Past 350 ms; a difference with the top bit set is a clock not past the send. */
		if (elapsed >= 350U && elapsed < 0x80000000U) {
			__atomic_store_n(&rdp->need_refine, 0U, __ATOMIC_RELEASE);
			__atomic_store_n(&rdp->refine_key, 1U, __ATOMIC_RELEASE);
			server->dirty = 1U;
		}
	}
}

/*
 * Sends the desktop's new clipboard text to rdpd, after any frame that is on
 * its way.  Without a channel to rdpd, while the text is rdpd's own, or for an
 * empty or too long text, nothing is sent.
 */
void
kwl_rdp_clip_changed(
	struct kwl_server *server,
	const char *text,
	size_t length)
{
	struct kwl_rdp *rdp;
	char *copy;

	/* Only a headless target with a channel to rdpd sends. */
	rdp = server->rdp;
	if (rdp == NULL || rdp->fd < 0)
		return;

	/* The text rdpd gave is not told back. */
	if (rdp->clip_quiet != 0U)
		return;

	/* A text neither side carries is left: rdpd keeps the one before. */
	if (length == 0U || length > KWL_RDP_CLIP_MAX)
		return;

	/* A copy of its own, in place of one still waiting. */
	copy = malloc(length);
	if (copy == NULL)
		return;
	memcpy(copy, text, length);
	rdp_clip_drop(rdp);
	rdp->clip_text = copy;
	rdp->clip_text_length = length;

	/* Sends it now if the send buffer is free. */
	rdp_clip_flush(rdp);
}

/*
 * Drops the counts of the frames sent without saying them: what a secret's
 * typing sent is left out of the log (input-secret.c).
 */
void
kwl_rdp_forget(
	struct kwl_server *server)
{
	struct kwl_rdp *rdp;

	/* Only a headless target counts. */
	rdp = server->rdp;
	if (rdp == NULL)
		return;

	pthread_mutex_lock(&rdp->out_lock);

	rdp->stat_sent = 0U;
	rdp->stat_dropped = 0U;
	rdp->stat_kib = 0U;
	rdp->stat_shown_sent = 0U;
	rdp->stat_shown_dropped = 0U;

	pthread_mutex_unlock(&rdp->out_lock);
}

/* Returns ms until the idle high-quality refinement frame, or -1 if none pending. */
int
kwl_rdp_idle_timeout(
	const struct kwl_server *server)
{
	const struct kwl_rdp *rdp;
	uint32_t elapsed;
	if (server == NULL || !server->headless || server->rdp == NULL)
		return -1;
	rdp = server->rdp;
	if (__atomic_load_n(&rdp->closed, __ATOMIC_ACQUIRE) != 0)
		return -1;
	if (__atomic_load_n(&rdp->pending_frame, __ATOMIC_ACQUIRE) != 0U)
		return 10;
	if (__atomic_load_n(&rdp->need_refine, __ATOMIC_ACQUIRE) == 0U)
		return -1;
	elapsed = (uint32_t)kwl_milliseconds() - __atomic_load_n(&rdp->last_send_ms, __ATOMIC_ACQUIRE);
	/* Not past the send (the difference is zero or has the top bit set). */
	if (elapsed == 0U || elapsed >= 0x80000000U)
		return 350;
	if (elapsed >= 350U)
		return 0;
	return (int)(350U - elapsed);
}

/* Releases all headless Vulkan and encoder resources. */
void
kwl_rdp_close(
	struct kwl_server *server)
{
	struct kwl_rdp *rdp;
	rdp = server->rdp;
	if (rdp == NULL)
		return;
	rdp_destroy_targets(rdp);
	rdp_clip_drop(rdp);
	rdp_erase(rdp->clip_in, sizeof(rdp->clip_in));
	kwl_rdp_out_free(&rdp->out);
	pthread_mutex_destroy(&rdp->out_lock);
	if (rdp->copy_fence != VK_NULL_HANDLE)
		vkDestroyFence(rdp->device, rdp->copy_fence, NULL);
	if (rdp->cmd_pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(rdp->device, rdp->cmd_pool, NULL);
	free(rdp);
	server->rdp = NULL;
}

/*
 * Puts the waiting clipboard text in the send buffer and sends what the socket
 * takes; while a frame is on its way, the text stays waiting.
 */
static void
rdp_clip_flush(
	struct kwl_rdp *rdp)
{
	int busy;
	int put;
	int sent;

	/* Nothing waits, or the channel is lost. */
	if (rdp->clip_text == NULL)
		return;
	if (__atomic_load_n(&rdp->closed, __ATOMIC_ACQUIRE) != 0)
		return;

	/* The text is a frame of its own, so it never breaks into a picture. */
	put = EBUSY;
	sent = 0;
	pthread_mutex_lock(&rdp->out_lock);
	busy = kwl_rdp_out_busy(&rdp->out);
	if (busy == 0)
		put = kwl_rdp_out_put(&rdp->out, KWL_RDP_FRAME_CLIP, 0U, (const uint8_t *)rdp->clip_text, rdp->clip_text_length);
	if (put == 0)
		sent = rdp_flush_locked(rdp, "clip");
	pthread_mutex_unlock(&rdp->out_lock);
	if (put != 0)
		return;

	/* The buffer holds the text now; the rest of it goes as the socket takes it. */
	rdp_clip_drop(rdp);
	if (sent == EAGAIN)
		__atomic_store_n(&rdp->pending_frame, 1U, __ATOMIC_RELEASE);
}

/* Puts rdpd's whole text on the desktop's clipboard, without sending it back. */
static void
rdp_clip_take(
	struct kwl_server *server,
	struct kwl_rdp *rdp)
{
	/* A desktop text still waiting is older than this one. */
	rdp_clip_drop(rdp);

	/* A text the clipboard cannot take leaves the one there was. */
	rdp->clip_quiet = 1U;
	(void)kwl_clipboard_offer_text(server, rdp->clip_in, rdp->clip_in_length);
	rdp->clip_quiet = 0U;

	/* The text may be a password, so it does not stay here. */
	rdp_erase(rdp->clip_in, rdp->clip_in_length);
	rdp->clip_in_length = 0U;
	rdp->clip_in_used = 0U;
}

/* Erases and frees the waiting clipboard text, if any. */
static void
rdp_clip_drop(
	struct kwl_rdp *rdp)
{
	/* Nothing waits. */
	if (rdp->clip_text == NULL)
		return;

	rdp_erase(rdp->clip_text, rdp->clip_text_length);
	free(rdp->clip_text);
	rdp->clip_text = NULL;
	rdp->clip_text_length = 0U;
}

/* Writes zeros through a volatile pointer, so that the compiler keeps them. */
static void
rdp_erase(
	char *bytes,
	size_t length)
{
	volatile char *byte;
	size_t index;

	byte = bytes;
	for (index = 0U; index < length; index++)
		byte[index] = 0;
}
