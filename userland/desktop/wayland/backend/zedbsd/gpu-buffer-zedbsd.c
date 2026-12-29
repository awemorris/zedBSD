/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Handles zedBSD's GPU buffer protocol and imports kernel image capabilities
 * (libkeiland-backend's GPU buffers, keiland-backend-gpu.h).
 * The request retains its fd; Vulkan consumes a duplicate on a successful
 * dedicated import.  The compositor adopts the image and its memory through
 * the protocol host it lends.
 *
 * A buffer whose description or fd cannot be imported ends the client with
 * a protocol error.  A buffer that could not be imported only for want of
 * the compositor's own memory (host or device) is kept without an image:
 * the client goes on, and a commit of that buffer shows the surface's
 * earlier content and gives the buffer back (protocol.c).
 */

#include "userland/desktop/wayland/backend/zedbsd/gpu-zedbsd.h"

#include <sys/stat.h>
#include <sys/sysctl.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The first GPU node, which a usable GPU always has. */
#define GPU_FIRST_NODE		"/dev/gpu0"

/* The count of GPU devices the kernel holds until root starts them (a 64-bit word). */
#define GPU_START_SYSCTL	"hw.gpu.start"

/* The most supplementary groups a process has (the kernel's credential). */
#define GPU_GROUPS_MAX		16

/* The node's mode bits that give its group read and write. */
#define GPU_GROUP_RW		0060U

static uint32_t word_at(const unsigned char *bytes, size_t offset);
static int factory_fence(const struct kl_backend_protocol_host *host, struct kl_backend_resource *factory, const unsigned char *bytes, size_t size);
static int factory_alpha(const struct kl_backend_protocol_host *host, struct kl_backend_resource *factory, const unsigned char *bytes, size_t size);
static int buffer_import(const struct kl_backend_protocol_host *host, struct kl_backend_resource *buffer, const struct kwl_buffer_layout *layout, int descriptor);
static int buffer_refusal(VkResult status);
static void buffer_import_error(const struct kl_backend_protocol_host *host, struct kl_backend_resource *buffer, const struct kwl_buffer_layout *layout, VkResult status);
static VkResult buffer_image(const struct kl_backend_gpu_device *device, const struct kwl_buffer_layout *image, int descriptor, VkImage *created, VkDeviceMemory *memory);
static void buffer_image_release(const struct kl_backend_gpu_device *device, VkImage *image, VkDeviceMemory *memory);
static int node_group_member(gid_t group);

/*
 * Names the zedBSD GPU buffer global.
 */
const char *
kl_backend_gpu_global_interface(
	void)
{
	/* Succeeded: zedBSD clients share kernel image capabilities. */
	return "kl_gpu_buffer_v1";
}

/*
 * Reports the supported GPU buffer protocol version.
 */
uint32_t
kl_backend_gpu_global_version(
	void)
{
	/* Succeeded: revision three adds premultiplied alpha, four the overlay's capabilities. */
	return 4U;
}

/*
 * Creates a GPU buffer or updates its alpha and acquire fences.
 */
int
kl_backend_gpu_request(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	const struct kl_backend_gpu_device *device;
	struct kl_backend_resource *buffer;
	struct kwl_buffer_layout layout;
	struct kwl_gpu_limits limits;
	unsigned role;
	size_t wire_bytes;
	uint32_t id;
	uint32_t length;
	int descriptor;
	int error;

	/* zedBSD has no GPU protocol objects beyond the factory and ordinary buffers. */
	role = host->resource_role(factory);
	if (role == KL_BACKEND_ROLE_GPU_OBJECT)
		return EPROTO;

	/* Destroying a binding does not destroy buffers it previously created. */
	if (opcode == 0 && size == 0) {
		host->resource_destroy(factory);
		return 0;
	}

	/* Revision two: the acquire fence of a surface's next commit. */
	if (opcode == 2U) {
		error = factory_fence(host, factory, bytes, size);
		if (error != 0)
			return error;

		/* Succeeded: the buffer protocol update is applied. */
		return 0;
	}

	/* Revision three: how a buffer's alpha is read. */
	if (opcode == 3U) {
		error = factory_alpha(host, factory, bytes, size);
		if (error != 0)
			return error;

		/* Succeeded: the buffer protocol update is applied. */
		return 0;
	}

	/* The nha signature has new_id and array bytes; h contributes no wire word. */
	wire_bytes = kwl_gpu_buffer_wire_bytes();
	if (opcode != 1U || size != 8U + wire_bytes)
		return EPROTO;

	/* The array describes one complete immutable image record. */
	length = word_at(bytes, 4);
	if (length != wire_bytes)
		return EPROTO;

	/* Consume the fd only after the complete byte payload has passed framing checks. */
	descriptor = host->take_fd(factory);
	if (descriptor < 0)
		return EAGAIN;

	/* Creation failure still closes the request-owned descriptor immediately. */
	id = word_at(bytes, 0);
	buffer = host->resource_create(factory, id, KL_BACKEND_ROLE_BUFFER, 1);
	if (buffer == NULL) {
		close(descriptor);
		return EPROTO;
	}

	/* The compositor's device; without one there is nothing to import into. */
	device = host->device(factory);
	if (device == NULL) {
		close(descriptor);
		host->resource_destroy(buffer);
		return EPROTO;
	}

	/* The description's values, each checked before any reaches Vulkan (gpu-zedbsd.c). */
	limits.max_dimension = device->max_dimension;
	limits.memory_type_count = device->memory_type_count;
	error = kwl_gpu_buffer_decode(bytes + 8U, length, &limits, &layout);

	/*
	 * Window mode's Vulkan image, made once for the buffer's lifetime.
	 * Its memory is imported for that image alone, and libvulkan checks
	 * the description against the kernel's record of the fd.
	 */
	if (error == 0)
		error = buffer_import(host, buffer, &layout, descriptor);

	/* A picture the overlay plane can show is also lent to the compositor for that import. */
	if (error == 0 && kwl_overlay_scanout_nv12(bytes + 8U, length))
		host->buffer_scanout(buffer, descriptor, bytes + 8U, length);

	/* Closes the request-owned descriptor before reporting an import failure. */
	close(descriptor);

	/* A buffer the compositor's own memory could not take stays, without an image, and the client goes on. */
	if (error == ENOMEM || error == ENOSPC) {
		printf("KWL IMPORT_ERROR client=%llu buffer=%u errno=%d kept=1\n", (unsigned long long)host->client_number(factory), host->resource_id(buffer), error);
		return 0;
	}

	/* A buffer that cannot be imported is the client's error, which ends it. */
	if (error != 0) {
		printf("KWL IMPORT_ERROR client=%llu buffer=%u errno=%d kept=0\n", (unsigned long long)host->client_number(factory), host->resource_id(buffer), error);
		host->resource_destroy(buffer);
		return EPROTO;
	}

	/* The machine log counts the imports. */
	printf("KWL IMPORT client=%llu buffer=%u width=%u height=%u bytes=%llu tiling=0x%x parameter=0x%x usage=0x%x\n", (unsigned long long)host->client_number(factory), host->resource_id(buffer), layout.width, layout.height, (unsigned long long)layout.allocation_bytes, layout.tiling, layout.parameter, (unsigned)layout.usage);

	/* Succeeded: the wl_buffer owns its independently imported resource. */
	return 0;
}

/*
 * Keeps the explicit acquire fences supplied by zedBSD clients.
 */
void
kl_backend_gpu_commit(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *surface,
	struct kl_backend_resource *buffer)
{
	/* zedBSD fences arrive with set_acquire_fence before the commit. */
	(void)host;
	(void)surface;
	(void)buffer;

	/* Succeeded: the explicit zedBSD fences remain available to the common commit. */
	return;
}

/*
 * Reports the additional instance extensions needed by zedBSD: the
 * extensible display queries and the displays' EDID chained to them, by
 * which the compositor tells one monitor from another.
 */
uint32_t
kl_backend_gpu_instance_extensions(
	const char **names,
	uint32_t capacity)
{
	/* Both, while there is room (the device fails with fewer). */
	if (capacity >= 1U)
		names[0] = VK_KHR_GET_DISPLAY_PROPERTIES_2_EXTENSION_NAME;
	if (capacity >= 2U)
		names[1] = VK_ZEDBSD_DISPLAY_EDID_EXTENSION_NAME;

	/* Succeeded: the two extensions. */
	return 2U;
}

/*
 * Reports the additional device extensions needed by zedBSD.
 */
uint32_t
kl_backend_gpu_device_extensions(
	VkPhysicalDevice physical,
	const char **names,
	uint32_t capacity)
{
	/* The common device extensions already cover zedBSD. */
	(void)physical;
	(void)names;
	(void)capacity;

	/* Succeeded: no additional device extension is needed. */
	return 0U;
}

/*
 * Reports how zedBSD exports the compositor frame fence.
 */
VkExternalFenceHandleTypeFlagBits
kl_backend_gpu_frame_fence_type(
	void)
{
	/* Succeeded: an OPAQUE_FD fence can be polled without resetting it. */
	return VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT;
}

/*
 * Reports that zedBSD's Vulkan library serializes queue presentation itself.
 */
int
kl_backend_gpu_present_serialized(
	void)
{
	/* Succeeded: holding the queue lock during present would block main-thread submits. */
	return 1;
}

/*
 * Explains why the compositor has no usable GPU: the kernel holds the GPU
 * until root starts it (no node yet), the node belongs to the graphical
 * login's user and this user is neither that user nor root, or no one has
 * the seat and this user is neither root nor in the video group.
 */
int
kl_backend_gpu_unavailable_reason(
	char *text,
	size_t size)
{
	struct stat node;
	uint64_t held;
	size_t held_size;
	uid_t euid;
	int error;

	/* Refuses a buffer that cannot hold a sentence. */
	if (text == NULL || size == 0U)
		return EINVAL;

	/* Looks for the first node; a system without it may hold its GPU. */
	error = stat(GPU_FIRST_NODE, &node);
	if (error != 0) {
		/* Asks the kernel how many GPU devices wait for root's start. */
		held = 0U;
		held_size = sizeof(held);
		error = sysctlbyname(GPU_START_SYSCTL, &held, &held_size, NULL, 0);
		if (error != 0 || held_size != sizeof(held) || held == 0U)
			return ENOENT;

		/* Says how to start it. */
		(void)snprintf(text, size, "the GPU is held until root starts it: run 'sysctl hw.gpu.start=1' as root, then start the desktop again");

		/* Succeeded: the reason is the held GPU. */
		return 0;
	}

	/*
	 * Decides as the GPU driver's open does, from the node's owner, group
	 * and mode, without opening it: root, the node's owner, and a member
	 * of its group while the mode gives the group read and write may open
	 * it.  Anyone of them has no reason of the system's to be told.
	 */
	euid = geteuid();
	if (euid == 0 || euid == node.st_uid)
		return ENOENT;
	if ((node.st_mode & GPU_GROUP_RW) == GPU_GROUP_RW && node_group_member(node.st_gid))
		return ENOENT;

	/* A node a user has is the graphical login's. */
	if (node.st_uid != 0) {
		(void)snprintf(text, size, "%s belongs to the graphical login's user; while that login runs only that user and root may open it", GPU_FIRST_NODE);
		return 0;
	}

	/* Otherwise the node is root's and its group's: says how to join the group. */
	(void)snprintf(text, size, "only root and the video group may open %s: ask an administrator to run 'usermod -G video -a' for this account, then log in again", GPU_FIRST_NODE);

	/* Succeeded: the reason is the node's group. */
	return 0;
}

/*
 * Reports whether the process's effective group or one of its
 * supplementary groups is a group.
 */
static int
node_group_member(
	gid_t group)
{
	gid_t groups[GPU_GROUPS_MAX];
	int count;
	int i;

	/* The effective group. */
	if (getegid() == group)
		return 1;

	/* The supplementary groups; a list that cannot be read counts as none. */
	count = getgroups(GPU_GROUPS_MAX, groups);
	for (i = 0; i < count; i++) {
		/* One group. */
		if (groups[i] == group)
			return 1;
	}

	/* Not a member. */
	return 0;
}

/*
 * Preserves zedBSD's factory protocol without initial format events.
 */
int
kl_backend_gpu_bind(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory)
{
	/* zedBSD clients know the kernel image description without a format snapshot. */
	(void)host;
	(void)factory;

	/* Succeeded: this factory needs no bind event. */
	return 0;
}

/*
 * Tells a factory bound at revision four or later what the overlay can
 * show: the overlay_caps event (formats, flags, the largest source and
 * destination).  An earlier factory is told nothing.
 */
int
kl_backend_gpu_overlay_caps(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	const struct kl_backend_gpu_overlay_caps *caps)
{
	uint32_t words[6];
	uint32_t version;
	int error;

	/* A factory of revision three or earlier has no such event. */
	version = host->resource_version(factory);
	if (version < 4U)
		return 0;

	/* The event's arguments in wire order. */
	words[0] = caps->formats;
	words[1] = caps->flags;
	words[2] = caps->max_src_width;
	words[3] = caps->max_src_height;
	words[4] = caps->max_dst_width;
	words[5] = caps->max_dst_height;

	/* The factory's first event (opcode 0), queued for the client. */
	error = host->emit(factory, 0U, words, sizeof(words));
	if (error != 0)
		return error;

	/* Succeeded: the client is told. */
	return 0;
}

/*
 * Retires a buffer's backend state: zedBSD keeps none beside the
 * compositor's image.
 */
void
kl_backend_gpu_resource_free(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *resource)
{
	/* Nothing of the buffer is the backend's. */
	(void)host;
	(void)resource;
}

/* Takes a surface's next acquire fence and its nonzero generation. */
static int
factory_fence(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	const unsigned char *bytes,
	size_t size)
{
	struct kl_backend_resource *surface;
	uint64_t generation;
	int descriptor;
	int full;
	uint32_t version;
	int logging;
	int error;

	/* The surface and the generation in two words; the fd beside them. */
	version = host->resource_version(factory);
	if (version < 2U || size != 12U)
		return EPROTO;

	/* Waits until the request-owned acquire-fence descriptor has arrived. */
	descriptor = host->take_fd(factory);
	if (descriptor < 0)
		return EAGAIN;

	/* The surface must be the client's own, with room for another fence. */
	surface = host->resource_find(factory, word_at(bytes, 0), KL_BACKEND_ROLE_SURFACE);
	if (surface == NULL) {
		close(descriptor);
		return EPROTO;
	}

	/* A surface with as many fences as a commit takes refuses another. */
	full = host->surface_fence_full(surface);
	if (full) {
		close(descriptor);
		return EPROTO;
	}

	/* The generation must be a real one (a fence's first is 1); readiness is the fd's own. */
	generation = ((uint64_t)word_at(bytes, 4) << 32) | word_at(bytes, 8);
	if (generation == 0) {
		close(descriptor);
		return EPROTO;
	}

	/* The fence joins the others of the next commit. */
	error = host->surface_fence(surface, descriptor, generation);
	if (error != 0) {
		close(descriptor);
		return EPROTO;
	}

	/* Names the fence when the per-frame lines were asked for (a present's own fence is at its first generation). */
	logging = host->log_frames(factory);
	if (logging)
		printf("KWL ACQUIRE_FENCE client=%llu surface=%u generation=%llu\n", (unsigned long long)host->client_number(factory), host->resource_id(surface), (unsigned long long)generation);

	/* Succeeded: the next commit waits for this fence too. */
	return 0;
}

/* Sets whether an imported GPU buffer is opaque or premultiplied alpha. */
static int
factory_alpha(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	const unsigned char *bytes,
	size_t size)
{
	struct kl_backend_resource *buffer;
	uint32_t alpha;
	uint32_t version;

	/* The buffer and the alpha in two words. */
	version = host->resource_version(factory);
	if (version < 3U || size != 8U)
		return EPROTO;

	/* Refuses a drawing mode outside opaque and premultiplied alpha. */
	alpha = word_at(bytes, 4);
	if (alpha > 1U)
		return EPROTO;

	/* The buffer must be one of the client's GPU buffers. */
	buffer = host->resource_find(factory, word_at(bytes, 0), KL_BACKEND_ROLE_BUFFER);
	if (buffer == NULL)
		return EPROTO;

	/* The window's drawing blends the buffer by its alpha, or covers what is under it; the next frame shows it. */
	host->buffer_set_alpha(buffer, alpha);

	/* Succeeded: the next frame uses the requested buffer blending mode. */
	return 0;
}

/*
 * Imports a copy of the buffer fd and gives its image to the compositor.
 * ENOMEM or ENOSPC: the compositor's host or device memory, or its
 * descriptor sets, could not take it; EINVAL: the buffer cannot be imported.
 */
static int
buffer_import(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *buffer,
	const struct kwl_buffer_layout *layout,
	int descriptor)
{
	const struct kl_backend_gpu_device *device;
	VkImage image;
	VkDeviceMemory memory;
	int copy;
	int logging;
	int error;
	VkResult status;

	/* The compositor's Vulkan device the image is imported into. */
	device = host->device(buffer);
	if (device == NULL)
		return EINVAL;

	/* Vulkan consumes the fd it imports, so it gets its own. */
	copy = dup(descriptor);
	if (copy < 0)
		return errno;

	/* The image bound to the imported memory (the copy is consumed or closed). */
	status = buffer_image(device, layout, copy, &image, &memory);
	if (status != VK_SUCCESS) {
		buffer_import_error(host, buffer, layout, status);
		error = buffer_refusal(status);
		return error;
	}

	/* Its view and descriptor sets and the buffer's import record (the compositor's); the image and memory go on failure. */
	status = host->buffer_adopt(buffer, image, memory, layout->width, layout->height, layout->format);
	if (status != VK_SUCCESS) {
		buffer_import_error(host, buffer, layout, status);
		error = buffer_refusal(status);
		return error;
	}

	/* The per-frame log names the import. */
	logging = host->log_frames(buffer);
	if (logging)
		printf("KWL VULKAN_IMPORT client=%llu buffer=%u width=%u height=%u\n", (unsigned long long)host->client_number(buffer), host->resource_id(buffer), layout->width, layout->height);

	/* Succeeded: the buffer can be drawn in window mode. */
	return 0;
}

/*
 * Tells why an import failed, as an errno: a shortage of the compositor's
 * host or device memory or of its descriptor sets, which may pass, or a
 * buffer that cannot be imported.
 */
static int
buffer_refusal(
	VkResult status)
{
	/* The compositor's host memory. */
	if (status == VK_ERROR_OUT_OF_HOST_MEMORY)
		return ENOMEM;

	/* The device's memory or address space, or a descriptor pool with no set left. */
	if (status == VK_ERROR_OUT_OF_DEVICE_MEMORY || status == VK_ERROR_OUT_OF_POOL_MEMORY)
		return ENOSPC;

	/* Succeeded: any other failure is the buffer's. */
	return EINVAL;
}

/* Logs a failed import with the description the client gave. */
static void
buffer_import_error(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *buffer,
	const struct kwl_buffer_layout *layout,
	VkResult status)
{
	/* The result, and the size, format, rows, memory type and allocation the buffer claimed. */
	printf("KWL VULKAN_IMPORT_ERROR client=%llu buffer=%u result=%d width=%u height=%u format=%d stride=%u offset=%llu type=%u bytes=%llu linear=%u tiling=%u\n",
	       (unsigned long long)host->client_number(buffer),
	       host->resource_id(buffer),
	       (int)status,
	       layout->width,
	       layout->height,
	       (int)layout->format,
	       layout->stride,
	       (unsigned long long)layout->offset,
	       layout->memory_type,
	       (unsigned long long)layout->allocation_bytes,
	       layout->linear,
	       layout->tiling);

	/* Succeeded: the failure is in the compositor's log. */
	return;
}

/* Creates a linear image and binds the imported fd as dedicated memory. */
static VkResult
buffer_image(
	const struct kl_backend_gpu_device *device,
	const struct kwl_buffer_layout *image,
	int descriptor,
	VkImage *created,
	VkDeviceMemory *memory)
{
	VkExternalMemoryImageCreateInfo external;
	VkImageLayoutZEDBSD placed;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkMemoryDedicatedAllocateInfo dedicated;
	VkImportMemoryFdInfoKHR import_info;
	VkMemoryAllocateInfo allocate;
	VkFormat format;
	VkResult status;

	/* No Vulkan objects exist until their creation succeeds. */
	*created = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;

	/* The channel order is the client's (a linear four-channel format, checked by kwl_gpu_buffer_decode). */
	format = image->format;

	/* The image, sampled, with external memory. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external.handleTypes = kwl_gpu_buffer_handle_type();

	/* An image of another layout than linear rows is placed as its maker placed it (libvulkan's record). */
	memset(&placed, 0, sizeof(placed));
	placed.sType = VK_STRUCTURE_TYPE_IMAGE_LAYOUT_ZEDBSD;
	placed.tiling = image->tiling;
	placed.parameter = image->parameter;
	if (!image->linear)
		external.pNext = &placed;

	/* Describe the image whose dedicated allocation is imported. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.pNext = &external;
	if (format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
		create.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = format;
	create.extent.width = image->width;
	create.extent.height = image->height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_LINEAR;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	if (!image->linear) {
		create.tiling = VK_IMAGE_TILING_OPTIMAL;
		create.usage = image->usage;
	}
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	/* Creates the sampled image before any dedicated memory is imported. */
	status = vkCreateImage(device->device, &create, NULL, created);
	if (status != VK_SUCCESS) {
		close(descriptor);
		buffer_image_release(device, created, memory);
		return status;
	}

	/* The client's layout must be the one this image has: same memory type, rows and offset. */
	vkGetImageMemoryRequirements(device->device, *created, &requirements);

	/* Selects the color or primary luma plane whose rows must match the client description. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = (format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) ?
				 VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

	/* Queries a linear image's rows (an optimal image has none to ask) and refuses a mismatched client allocation. */
	memset(&layout, 0, sizeof(layout));
	if (image->linear)
		vkGetImageSubresourceLayout(device->device, *created, &subresource, &layout);
	if ((requirements.memoryTypeBits & (1U << image->memory_type)) == 0U ||
	    requirements.size > image->allocation_bytes ||
	    (image->linear &&
	     (layout.offset != image->offset ||
	      layout.rowPitch != image->stride))) {
		printf("KWL VULKAN_IMPORT_LAYOUT types=0x%x type=%u size=%llu bytes=%llu offset=%llu/%llu pitch=%llu/%u\n",
		       requirements.memoryTypeBits,
		       image->memory_type,
		       (unsigned long long)requirements.size,
		       (unsigned long long)image->allocation_bytes,
		       (unsigned long long)layout.offset,
		       (unsigned long long)image->offset,
		       (unsigned long long)layout.rowPitch,
		       image->stride);
		close(descriptor);
		buffer_image_release(device, created, memory);
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}

	/*
	 * The memory is the client's allocation, imported through its fd
	 * (consumed on success) for this image alone: a dedicated import, which
	 * libvulkan checks against the kernel's record of the fd, so that the
	 * description the client sent cannot make this image read the allocation
	 * as another one.
	 */
	memset(&dedicated, 0, sizeof(dedicated));
	dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicated.image = *created;

	/* The duplicated fd supplies the allocation for that one image. */
	memset(&import_info, 0, sizeof(import_info));
	import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	import_info.pNext = &dedicated;
	import_info.handleType = kwl_gpu_buffer_handle_type();
	import_info.fd = descriptor;

	/* Allocate the memory with the dedicated import chained to it. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &import_info;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = image->memory_type;

	/* Imports dedicated memory and transfers its descriptor only on success. */
	status = vkAllocateMemory(device->device, &allocate, NULL, memory);
	if (status != VK_SUCCESS) {
		close(descriptor);
		buffer_image_release(device, created, memory);
		return status;
	}

	/* The image uses that memory. */
	status = vkBindImageMemory(device->device, *created, *memory, 0U);
	if (status != VK_SUCCESS) {
		buffer_image_release(device, created, memory);
		return status;
	}

	/* Succeeded: the image is bound to the client's memory. */
	return VK_SUCCESS;
}

/* Destroys what buffer_image made, whatever part of it was made, in import_release's order. */
static void
buffer_image_release(
	const struct kl_backend_gpu_device *device,
	VkImage *image,
	VkDeviceMemory *memory)
{
	/* The image, then its memory. */
	if (*image != VK_NULL_HANDLE)
		vkDestroyImage(device->device, *image, NULL);

	/* Releases memory after no image can reference it. */
	if (*memory != VK_NULL_HANDLE)
		vkFreeMemory(device->device, *memory, NULL);

	/* Leaves both output handles safe for another cleanup attempt. */
	*image = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;

	/* Succeeded: the imported image and memory handles are cleared. */
	return;
}

/* Reads one possibly unaligned native-endian protocol word. */
static uint32_t
word_at(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* Callers validate the containing payload before requesting a word. */
	memcpy(&word, bytes + offset, sizeof(word));

	/* Succeeded: return the decoded scalar without pointer-alignment assumptions. */
	return word;
}
