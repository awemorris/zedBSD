/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Images that one Vulkan device draws and another reads, without the CPU:
 * the device that makes their memory (which runs no work, so that no shader
 * of a drawer's can lose it, and the pictures on the screen stay when the
 * drawer's device is made again), and the import of that memory by the
 * devices that draw into it and read it.
 *
 * A shared image is R8G8B8A8_UNORM, two-dimensional, of one level and one
 * sample, optimally tiled, usable as a color attachment, a sampled image and
 * the source and destination of copies, and not a dedicated allocation.  Its
 * rows are top to bottom and its colors premultiplied by their alpha.  Who
 * draws it leaves it in the general layout, owned by the external queue
 * family (the release goes from the shader read layout to the general one);
 * who reads it takes it with the same pair of layouts.
 */

#ifndef KEILAND_BROWSER_GPU_SHARE_H
#define KEILAND_BROWSER_GPU_SHARE_H

#include "gpu/share-fd.h"

#include <vulkan/vulkan.h>

#include <stdint.h>

/* The device that makes the shared images, and runs no work. */
struct gpu_share;

/* What a device needs to know to import a shared image: the allocation's bytes and memory type, and the picture's size. */
struct gpu_share_layout {
	uint32_t width;
	uint32_t height;
	uint64_t bytes;
	uint32_t type;
};

/* The device extensions a device that imports is made with (the count is GPU_SHARE_EXTENSIONS). */
#define GPU_SHARE_EXTENSIONS		2U
extern const char *const gpu_share_extensions[GPU_SHARE_EXTENSIONS];

/* The instance extensions such a device needs of its instance (the count is GPU_SHARE_INSTANCE_EXTENSIONS). */
#define GPU_SHARE_INSTANCE_EXTENSIONS	2U
extern const char *const gpu_share_instance_extensions[GPU_SHARE_INSTANCE_EXTENSIONS];

/*
 * Opens the maker of shared images on the physical device a page is drawn
 * with (its deviceUUID and driverUUID).  Reports 0, ENOTSUP when images
 * cannot be shared there, ENOMEM, or EIO.
 */
int gpu_share_open(VkInstance instance, VkPhysicalDevice physical, struct gpu_share **share);
void gpu_share_close(struct gpu_share *share);

/* What tells one physical device from another; free frees it. */
struct gpu_share_identity;
struct gpu_share_identity *gpu_share_identity_make(VkInstance instance, VkPhysicalDevice physical);

/* gpu_share_open by an identity taken before, whose instance may be gone by now. */
int gpu_share_open_identity(const struct gpu_share_identity *identity, struct gpu_share **share);

/*
 * The process's maker of shared images (share-process.c).  expect(1) says a
 * program is about to give a view a device, expect(0) that none comes; note
 * tells of the device a view was given, whose identity alone is kept, and the
 * first one stays the process's.  gpu_share_process opens the maker at the
 * first call and gives the same one after; it waits, two seconds at most,
 * while a device is expected and none was noted.  0, ENOTSUP (no device, or
 * one that cannot share), ENOMEM or EIO.  The maker is never closed.  Any
 * thread may call them.
 */
void gpu_share_expect(int expected);
void gpu_share_note(VkInstance instance, VkPhysicalDevice physical);
int gpu_share_process(struct gpu_share **share);

/*
 * Makes the memory of a shared image and gives its layout and a descriptor
 * of it, which is the caller's to close.  The memory lives while a
 * descriptor or a device that imported it does.  Any thread may call it.
 */
int gpu_share_make(struct gpu_share *share, uint32_t width, uint32_t height, struct gpu_share_layout *layout, int *descriptor);

/* The bytes of the largest heap of the maker's device. */
uint64_t gpu_share_heap_bytes(const struct gpu_share *share);

/* Tells whether the maker is on the physical device of these UUIDs (VK_UUID_SIZE bytes each); 0 when it does not know its own. */
int gpu_share_same_device(const struct gpu_share *share, const uint8_t *device, const uint8_t *driver);

/* Tells whether the system's Vulkan offers the instance extensions gpu_share_instance_extensions names. */
int gpu_share_instance_offered(void);

/* Tells whether a device made with the extensions gpu_share_extensions names can import; and imports: fd is duplicated, and stays the caller's. */
int gpu_share_usable(VkInstance instance, VkPhysicalDevice physical);
int gpu_share_import(VkPhysicalDevice physical, VkDevice device, const struct gpu_share_layout *layout, int descriptor, VkImage *image, VkDeviceMemory *memory);


#endif
