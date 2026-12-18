/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Headless offscreen Vulkan render target, BGRA->I420 conversion,
 * libmedia H.264 encoding, and socketpair IPC for wayland --headless.
 */

#include "rdp-headless.h"
#include "rdp-headless-out.h"
#include "kwl.h"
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
	uint32_t width;
	uint32_t height;
	struct media_encoder *encoder;
	uint8_t *y_plane;
	uint8_t *u_plane;
	uint8_t *v_plane;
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
};

static uint32_t find_mem_type(VkPhysicalDevice physical, uint32_t filter, VkMemoryPropertyFlags props);
static void rdp_destroy_targets(struct kwl_rdp *rdp);
static int rdp_create_targets(struct kwl_rdp *rdp, uint32_t width, uint32_t height);
static void bgra_to_i420(const uint8_t *bgra, uint32_t width, uint32_t height, uint8_t *y_out, uint8_t *u_out, uint8_t *v_out);
static uint64_t rdp_frame_hash(const uint8_t *y, size_t y_len, const uint8_t *u, const uint8_t *v, size_t uv_len);
static void rdp_mark_closed(struct kwl_rdp *rdp, const char *site, int error);
static int rdp_flush_locked(struct kwl_rdp *rdp, const char *site);
static int rdp_report_closed(struct kwl_server *server, struct kwl_rdp *rdp);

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
	if (rdp->encoder != NULL) {
		media_encoder_close(rdp->encoder);
		rdp->encoder = NULL;
	}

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

	/* Frees planar I420 conversion buffers. */
	free(rdp->y_plane);
	free(rdp->u_plane);
	free(rdp->v_plane);
	rdp->y_plane = NULL;
	rdp->u_plane = NULL;
	rdp->v_plane = NULL;
}

static int
rdp_create_targets(
	struct kwl_rdp *rdp,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo img_info;
	VkBufferCreateInfo buf_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	struct media_encoder_config cfg;
	uint32_t mem_type;
	VkResult res;
	size_t y_size;
	size_t uv_size;
	kwl_rdp_clamp_size(&width, &height);
	rdp->width = width;
	rdp->height = height;
	rdp->staging_size = (size_t)width * (size_t)height * 4U;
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

	/*
	 * Without a channel to rdpd nothing is encoded: the picture is only
	 * read back, so the encoder and the planes it needs are not made.
	 */
	if (rdp->fd < 0)
		return 0;
	y_size = (size_t)width * (size_t)height;
	uv_size = (size_t)(width / 2U) * (size_t)(height / 2U);
	rdp->y_plane = (uint8_t *)malloc(y_size);
	rdp->u_plane = (uint8_t *)malloc(uv_size);
	rdp->v_plane = (uint8_t *)malloc(uv_size);
	if (rdp->y_plane == NULL || rdp->u_plane == NULL || rdp->v_plane == NULL)
		return ENOMEM;
	memset(&cfg, 0, sizeof(cfg));
	cfg.codec = MEDIA_CODEC_H264;
	cfg.profile = MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE;
	cfg.width = width;
	cfg.height = height;
	cfg.rate_num = 60U;
	cfg.rate_den = 1U;
	cfg.input = MEDIA_ENCODER_INPUT_I420;
	cfg.allow = MEDIA_ENCODER_SOFTWARE | MEDIA_ENCODER_HARDWARE;
	cfg.purpose = MEDIA_ENCODER_LOW_LATENCY;
	cfg.output = MEDIA_ENCODER_ANNEX_B;
	cfg.rate_control = MEDIA_ENCODER_RATE_CQP;
	cfg.qp = 26U;
	res = (VkResult)media_encoder_create(&cfg, &rdp->encoder);
	if ((int)res != 0)
		return EIO;

	/* Which encoder was opened, to tell the software one from a hardware one. */
	printf("KWL RDP encoder backend=%s\n", media_encoder_backend(rdp->encoder));
	rdp->force_key = 1U;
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

/* Recreates offscreen image and encoder for a dynamic resize. */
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
		return 0;
	}

	/* Waits for the GPU to finish before recreating targets. */
	vkDeviceWaitIdle(rdp->device);
	rdp_destroy_targets(rdp);
	err = rdp_create_targets(rdp, width, height);
	if (err != 0)
		return err;
	if (out_image != NULL)
		*(VkImage *)out_image = rdp->image;
	kwl_output_size_set(server, width, height, 0U, server->scale_wanted);
	server->dirty = 1U;
	return 0;
}

static void
bgra_to_i420(
	const uint8_t *bgra,
	uint32_t width,
	uint32_t height,
	uint8_t *y_out,
	uint8_t *u_out,
	uint8_t *v_out)
{
	uint32_t y;
	uint32_t x;
	uint32_t uv_w;
	const uint8_t *row;
	uint8_t *y_row;
	int32_t b;
	int32_t g;
	int32_t r;
	int32_t yy;
	int32_t uu;
	int32_t vv;
	size_t uv_idx;
	uv_w = width / 2U;
	for (y = 0U; y < height; y++) {
		row = bgra + (size_t)y * (size_t)width * 4U;
		y_row = y_out + (size_t)y * (size_t)width;
		for (x = 0U; x < width; x++) {
			b = row[x * 4U + 0U];
			g = row[x * 4U + 1U];
			r = row[x * 4U + 2U];
			yy = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
			if (yy < 0)
				yy = 0;
			if (yy > 255)
				yy = 255;
			y_row[x] = (uint8_t)yy;
			if ((y & 1U) == 0U && (x & 1U) == 0U) {
				uu = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
				vv = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
				uv_idx = (size_t)(y / 2U) * (size_t)uv_w + (size_t)(x / 2U);
				if (uu < 0)
					uu = 0;
				if (uu > 255)
					uu = 255;
				if (vv < 0)
					vv = 0;
				if (vv > 255)
					vv = 255;
				u_out[uv_idx] = (uint8_t)uu;
				v_out[uv_idx] = (uint8_t)vv;
			}
		}
	}
}

static uint64_t
rdp_frame_hash(
	const uint8_t *y,
	size_t y_len,
	const uint8_t *u,
	const uint8_t *v,
	size_t uv_len)
{
	uint64_t h;
	const uint64_t *p;
	size_t n;
	size_t i;

	h = 14695981039346656037ULL;
	p = (const uint64_t *)y;
	n = y_len / sizeof(uint64_t);
	for (i = 0U; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	p = (const uint64_t *)u;
	n = uv_len / sizeof(uint64_t);
	for (i = 0U; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	p = (const uint64_t *)v;
	for (i = 0U; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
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
 * Reads the rendered offscreen image back into the staging buffer.
 *
 * image points to the VkImage rendered into (it is in the presentation
 * layout and is left in it).  On success *pixels is the staging buffer's
 * mapping: width x height pixels of 4 bytes (BGRA), rows packed, valid until
 * the next read back.  queue_lock (NULL for none) is the lock of the queue
 * the copy is submitted on; it is held for the submission only, not for the
 * wait.  Returns 0, EINVAL (the size is not the offscreen image's, or an
 * argument is NULL) or EIO (Vulkan failed).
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

	/* The image and the size must be the ones the staging buffer was made for. */
	if (rdp == NULL || image == NULL || pixels == NULL)
		return EINVAL;
	if (width != rdp->width || height != rdp->height)
		return EINVAL;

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
	struct media_encoder_picture pic;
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
	bgra_to_i420((const uint8_t *)pixels, width, height,
		     rdp->y_plane, rdp->u_plane, rdp->v_plane);
	memset(&pic, 0, sizeof(pic));
	pic.plane[0] = rdp->y_plane;
	pic.plane[1] = rdp->u_plane;
	pic.plane[2] = rdp->v_plane;
	pic.stride[0] = width;
	pic.stride[1] = width / 2U;
	pic.stride[2] = width / 2U;
	send_flags = 0U;
	if (__atomic_exchange_n(&rdp->force_key, 0U, __ATOMIC_ACQ_REL) != 0U)
		send_flags = MEDIA_ENCODE_FORCE_KEY;
	if (__atomic_exchange_n(&rdp->refine_key, 0U, __ATOMIC_ACQ_REL) != 0U) {
		send_flags |= MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY;
		__atomic_store_n(&rdp->need_refine, 0U, __ATOMIC_RELEASE);
	}
	err = media_encoder_send(rdp->encoder, &pic, (int64_t)pts_us, send_flags);
	if (err != 0)
		return err;
	memset(&pkt, 0, sizeof(pkt));
	err = media_encoder_receive(rdp->encoder, 0U, &pkt);
	if (err != 0 || pkt.data == NULL || pkt.size == 0U)
		return err;
	if ((send_flags & MEDIA_ENCODE_HIGH_QUALITY) == 0U) {
		unsigned was_refine;
		uint64_t h;
		size_t y_len;
		size_t uv_len;
		y_len = (size_t)width * (size_t)height;
		uv_len = y_len / 4U;
		h = rdp_frame_hash(rdp->y_plane, y_len, rdp->u_plane, rdp->v_plane, uv_len);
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
	rdp = server->rdp;
	if (rdp == NULL || rdp->fd < 0)
		return;

	/* The channel was lost on the render thread. */
	if (rdp_report_closed(server, rdp))
		return;
	for (;;) {
		n = read(rdp->fd, rdp->ctrl_buf + rdp->ctrl_used,
			 sizeof(rdp->ctrl_buf) - rdp->ctrl_used);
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

		/* Accumulates and dispatches complete 12-byte control messages. */
		rdp->ctrl_used += (size_t)n;
		if (rdp->ctrl_used == sizeof(rdp->ctrl_buf)) {
			kwl_rdp_unpack_ctrl(rdp->ctrl_buf, &type, &arg1, &arg2);
			rdp->ctrl_used = 0U;
			if (type == KWL_RDP_MSG_RESIZE)
				kwl_compose_headless_resize(server, arg1, arg2);
			else if (type == KWL_RDP_MSG_FORCE_KEY)
				__atomic_store_n(&rdp->force_key, 1U, __ATOMIC_RELEASE);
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

	if (rdp_report_closed(server, rdp))
		return;

	/* The counters, every 5 seconds and only when they moved. */
	now_ms = (uint32_t)kwl_milliseconds();
	if (now_ms - rdp->stat_ms >= 5000U) {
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
	kwl_rdp_out_free(&rdp->out);
	pthread_mutex_destroy(&rdp->out_lock);
	if (rdp->copy_fence != VK_NULL_HANDLE)
		vkDestroyFence(rdp->device, rdp->copy_fence, NULL);
	if (rdp->cmd_pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(rdp->device, rdp->cmd_pool, NULL);
	free(rdp);
	server->rdp = NULL;
}
