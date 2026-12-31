/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A picture turned into NV12 by the GPU, for recording the screen.
 *
 * The source (an image of the recorded size, its R, G and B read through its
 * view) is drawn once into a packed picture: an RGBA8 image whose texel holds
 * four bytes of the NV12 picture, coded_width / 4 wide and coded_height * 3 / 2
 * high (the luma rows, then the rows of interleaved CbCr).  The packed picture
 * is then copied into the caller's buffer, one region for each plane, so the
 * plane's offset and row length are the caller's.  Nothing needs a single or
 * two channel colour target, a compute pipeline or a view of one plane, so the
 * same path serves every driver.
 *
 * The colours are BT.709 in limited range (Y 16 to 235, Cb and Cr 16 to 240).
 * The coded size is the visible size rounded up to a multiple of 16; the rows
 * and columns past the visible size repeat the last one.
 *
 * The module knows Vulkan only: the objects it makes belong to one recording
 * and one size, and nothing is shared with the drawing of its caller.
 */

#ifndef KWL_RECORD_NV12_H
#define KWL_RECORD_NV12_H

#include <vulkan/vulkan.h>
#include <stdint.h>

/* The most sources one pass reads (kwl_nv12_source). */
#define KWL_NV12_SOURCES	4U

/* The size a picture is recorded in: what is seen, and the encoder's multiple of 16. */
struct kwl_nv12_size {
	uint32_t width;
	uint32_t height;
	uint32_t coded_width;
	uint32_t coded_height;
};

/*
 * Where the bytes of one picture go: a buffer, and each plane's offset and
 * bytes a row (both multiples of 4; a pitch at least the coded width).
 * external is 1 when the buffer is memory another device owns between uses
 * (it is taken from VK_QUEUE_FAMILY_EXTERNAL and given back to it), 0 when
 * the host reads it after the work.
 */
struct kwl_nv12_target {
	VkBuffer buffer;
	uint64_t offset[2];
	uint64_t pitch[2];
	int external;
};

/*
 * The pass that turns a picture into NV12: its pipeline, the packed picture it
 * draws and that picture's framebuffer.  Everything belongs to one recording
 * and one size.
 */
struct kwl_nv12;

void kwl_nv12_fit(uint32_t width, uint32_t height, uint32_t longest, struct kwl_nv12_size *size);
VkResult kwl_nv12_open(VkPhysicalDevice physical, VkDevice device, uint32_t family, const struct kwl_nv12_size *size, struct kwl_nv12 **out);
VkResult kwl_nv12_source(struct kwl_nv12 *nv12, VkImageView view, VkDescriptorSet *set);
void kwl_nv12_record(struct kwl_nv12 *nv12, VkCommandBuffer command, VkDescriptorSet source, const struct kwl_nv12_target *target);
VkResult kwl_nv12_import(VkPhysicalDevice physical, VkDevice device, int fd, uint64_t bytes, uint32_t type, VkBuffer *buffer, VkDeviceMemory *memory);
void kwl_nv12_close(struct kwl_nv12 *nv12);

#endif
