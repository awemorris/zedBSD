/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU pass that turns a picture into NV12 (record-nv12.h): one draw of a
 * quad into a packed RGBA8 picture, then a copy of its two parts into the
 * caller's buffer.  The shaders are shaders/nv12-out.vert and .frag.
 */

#include "record-nv12.h"
#include "shaders.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The vertices of the quad, two triangles, and the bytes of one (two floats). */
#define NV12_VERTICES		6U
#define NV12_VERTEX_BYTES	8U

/* The bytes of one texel of the packed picture, which holds four bytes of NV12. */
#define NV12_TEXEL_BYTES	4U

/* The push constants of both shaders: the picture's sizes, then the packed picture's. */
struct nv12_constants {
	float picture[4];
	float packed[4];
};

/*
 * The pass of one recording: every object is made by kwl_nv12_open for one
 * size and destroyed by kwl_nv12_close.  sources counts the descriptor sets
 * handed out of the pool.
 */
struct kwl_nv12 {
	VkPhysicalDevice physical;
	VkDevice device;
	uint32_t family;
	struct kwl_nv12_size size;
	uint32_t packed_width;
	uint32_t packed_height;
	uint32_t sources;
	VkImage packed;
	VkDeviceMemory packed_memory;
	VkImageView packed_view;
	VkRenderPass pass;
	VkFramebuffer framebuffer;
	VkSampler sampler;
	VkDescriptorSetLayout set_layout;
	VkDescriptorPool pool;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkBuffer vertices;
	VkDeviceMemory vertex_memory;
};

static int nv12_memory_type(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags wanted, uint32_t *type);
static VkResult nv12_allocate(struct kwl_nv12 *nv12, const VkMemoryRequirements *requirements, VkMemoryPropertyFlags wanted, VkDeviceMemory *memory);
static VkResult nv12_packed_create(struct kwl_nv12 *nv12);
static VkResult nv12_pass_create(struct kwl_nv12 *nv12);
static VkResult nv12_framebuffer_create(struct kwl_nv12 *nv12);
static VkResult nv12_layouts_create(struct kwl_nv12 *nv12);
static VkResult nv12_pipeline_create(struct kwl_nv12 *nv12);
static VkResult nv12_vertices_create(struct kwl_nv12 *nv12);
static void nv12_record_barrier(VkCommandBuffer command, VkBuffer buffer, uint32_t from, uint32_t to, VkAccessFlags before, VkAccessFlags after, VkPipelineStageFlags stage, VkPipelineStageFlags next);

/*
 * Fits a picture of width by height into the size it is recorded in.
 *
 * A longest side above `longest` (0: no limit) shrinks to it, keeping the
 * ratio; both sides are cut to even, and the coded size rounds them up to a
 * multiple of 16.
 */
void
kwl_nv12_fit(
	uint32_t width,
	uint32_t height,
	uint32_t longest,
	struct kwl_nv12_size *size)
{
	uint64_t seen_width;
	uint64_t seen_height;

	/* The size as it is, unless a limit shrinks it. */
	seen_width = width;
	seen_height = height;
	if (longest != 0U &&
	    (width > longest ||
	     height > longest)) {
		if (width >= height) {
			seen_width = longest;
			seen_height = ((uint64_t)height * longest) / width;
		} else {
			seen_height = longest;
			seen_width = ((uint64_t)width * longest) / height;
		}
	}

	/* The encoder takes even sides, and NV12's chroma is half each way. */
	size->width = (uint32_t)(seen_width & ~(uint64_t)1U);
	size->height = (uint32_t)(seen_height & ~(uint64_t)1U);

	/* The encoder codes whole macroblocks. */
	size->coded_width = (size->width + 15U) & ~15U;
	size->coded_height = (size->height + 15U) & ~15U;
}

/*
 * Makes the pass of one size on a device, for work on the queue family
 * `family` (which gives external targets back to their owner).
 *
 * On failure nothing is left behind and *out is NULL.
 */
VkResult
kwl_nv12_open(
	VkPhysicalDevice physical,
	VkDevice device,
	uint32_t family,
	const struct kwl_nv12_size *size,
	struct kwl_nv12 **out)
{
	struct kwl_nv12 *nv12;
	VkResult result;

	/* No pass until all of it is made. */
	*out = NULL;

	/* A size that does not give whole packed texels cannot be drawn. */
	if (size->width < 2U || size->height < 2U)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The coded size holds the visible one. */
	if (size->coded_width < size->width || size->coded_height < size->height)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The packed texels and the chroma rows need even counts. */
	if ((size->coded_width % NV12_TEXEL_BYTES) != 0U || (size->coded_height % 2U) != 0U)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The state lives until kwl_nv12_close. */
	nv12 = calloc(1, sizeof(*nv12));
	if (nv12 == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* What the pass works on, and the sizes of the two pictures. */
	nv12->physical = physical;
	nv12->device = device;
	nv12->family = family;
	nv12->size = *size;
	nv12->packed_width = size->coded_width / NV12_TEXEL_BYTES;
	nv12->packed_height = size->coded_height + size->coded_height / 2U;

	/* The packed picture, the pass into it, and what the draw reads. */
	result = nv12_packed_create(nv12);
	if (result == VK_SUCCESS)
		result = nv12_pass_create(nv12);

	/* The framebuffer of the packed picture. */
	if (result == VK_SUCCESS)
		result = nv12_framebuffer_create(nv12);

	/* The layouts of what the draw reads. */
	if (result == VK_SUCCESS)
		result = nv12_layouts_create(nv12);

	/* The pipeline of the two shaders. */
	if (result == VK_SUCCESS)
		result = nv12_pipeline_create(nv12);

	/* The triangle it draws. */
	if (result == VK_SUCCESS)
		result = nv12_vertices_create(nv12);

	/* A failed pass takes everything it made with it. */
	if (result != VK_SUCCESS) {
		kwl_nv12_close(nv12);
		return result;
	}

	/* Succeeded: the pass is the caller's. */
	*out = nv12;
	return VK_SUCCESS;
}

/*
 * Makes the descriptor set of one picture to read (at most
 * KWL_NV12_SOURCES).  The view shows the picture's R, G and B, and the
 * picture is in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL when it is read.
 */
VkResult
kwl_nv12_source(
	struct kwl_nv12 *nv12,
	VkImageView view,
	VkDescriptorSet *set)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;
	VkResult result;

	/* The pool holds a fixed number of sets, which close frees with it. */
	*set = VK_NULL_HANDLE;
	if (nv12->sources >= KWL_NV12_SOURCES)
		return VK_ERROR_TOO_MANY_OBJECTS;

	/* A set of the pass's one binding. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = nv12->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &nv12->set_layout;
	result = vkAllocateDescriptorSets(nv12->device, &allocate, set);
	if (result != VK_SUCCESS)
		return result;

	/* The set reads the picture through the linear sampler. */
	memset(&image, 0, sizeof(image));
	image.sampler = nv12->sampler;
	image.imageView = view;
	image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = *set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image;
	vkUpdateDescriptorSets(nv12->device, 1U, &write, 0U, NULL);

	/* Succeeded: one more set is in use. */
	nv12->sources++;
	return VK_SUCCESS;
}

/*
 * Records the conversion of a source into a target.
 *
 * The source is in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL with its writes
 * visible to the fragment shader.  The work ends with the target given back to
 * VK_QUEUE_FAMILY_EXTERNAL (target->external), or visible to the host.
 */
void
kwl_nv12_record(
	struct kwl_nv12 *nv12,
	VkCommandBuffer command,
	VkDescriptorSet source,
	const struct kwl_nv12_target *target)
{
	struct nv12_constants constants;
	VkRenderPassBeginInfo begin;
	VkBufferImageCopy regions[2];
	VkDeviceSize offset;
	uint32_t plane;

	/* A target another device owns is taken from it first. */
	if (target->external) {
		nv12_record_barrier(command,
				    target->buffer,
				    VK_QUEUE_FAMILY_EXTERNAL,
				    nv12->family,
				    0,
				    VK_ACCESS_TRANSFER_WRITE_BIT,
				    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				    VK_PIPELINE_STAGE_TRANSFER_BIT);
	}

	/* The packed picture is wholly drawn, so nothing of it is kept or cleared. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = nv12->pass;
	begin.framebuffer = nv12->framebuffer;
	begin.renderArea.extent.width = nv12->packed_width;
	begin.renderArea.extent.height = nv12->packed_height;
	vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);

	/* The sizes both shaders read. */
	memset(&constants, 0, sizeof(constants));
	constants.picture[0] = (float)nv12->size.width;
	constants.picture[1] = (float)nv12->size.height;
	constants.picture[2] = (float)nv12->size.coded_height;
	constants.packed[0] = (float)nv12->packed_width;
	constants.packed[1] = (float)nv12->packed_height;

	/* One quad over the packed picture. */
	offset = 0;
	vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, nv12->pipeline);
	vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, nv12->layout, 0U, 1U, &source, 0U, NULL);
	vkCmdPushConstants(command,
			   nv12->layout,
			   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			   0U,
			   sizeof(constants),
			   &constants);
	vkCmdBindVertexBuffers(command, 0U, 1U, &nv12->vertices, &offset);
	vkCmdDraw(command, NV12_VERTICES, 1U, 0U, 0U);
	vkCmdEndRenderPass(command);

	/* The luma rows of the packed picture, then the CbCr rows below them. */
	memset(regions, 0, sizeof(regions));
	for (plane = 0U; plane < 2U; plane++) {
		regions[plane].bufferOffset = target->offset[plane];
		regions[plane].bufferRowLength = (uint32_t)(target->pitch[plane] / NV12_TEXEL_BYTES);
		regions[plane].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		regions[plane].imageSubresource.layerCount = 1U;
		regions[plane].imageExtent.width = nv12->packed_width;
		regions[plane].imageExtent.depth = 1U;
	}

	/* The luma region is the coded height, the CbCr region half of it below. */
	regions[0].imageExtent.height = nv12->size.coded_height;
	regions[1].imageOffset.y = (int32_t)nv12->size.coded_height;
	regions[1].imageExtent.height = nv12->size.coded_height / 2U;
	vkCmdCopyImageToBuffer(command,
			       nv12->packed,
			       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			       target->buffer,
			       2U,
			       regions);

	/* The written buffer goes back to its owner, or to the host's reads. */
	if (target->external) {
		nv12_record_barrier(command,
				    target->buffer,
				    nv12->family,
				    VK_QUEUE_FAMILY_EXTERNAL,
				    VK_ACCESS_TRANSFER_WRITE_BIT,
				    0,
				    VK_PIPELINE_STAGE_TRANSFER_BIT,
				    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
		return;
	}

	/* A buffer the host reads is made visible to it. */
	nv12_record_barrier(command,
			    target->buffer,
			    VK_QUEUE_FAMILY_IGNORED,
			    VK_QUEUE_FAMILY_IGNORED,
			    VK_ACCESS_TRANSFER_WRITE_BIT,
			    VK_ACCESS_HOST_READ_BIT,
			    VK_PIPELINE_STAGE_TRANSFER_BIT,
			    VK_PIPELINE_STAGE_HOST_BIT);
}

/*
 * Imports the memory of an fd (an encoder's slot, a shared buffer) as a
 * transfer destination buffer of `bytes` bytes and memory type `type`.
 *
 * The fd stays the caller's: a duplicate of it goes to the import.  On
 * success the caller destroys *buffer and frees *memory.
 */
VkResult
kwl_nv12_import(
	VkPhysicalDevice physical,
	VkDevice device,
	int fd,
	uint64_t bytes,
	uint32_t type,
	VkBuffer *buffer,
	VkDeviceMemory *memory)
{
	VkExternalMemoryBufferCreateInfo external;
	VkBufferCreateInfo info;
	VkImportMemoryFdInfoKHR import;
	VkMemoryAllocateInfo allocate;
	VkPhysicalDeviceMemoryProperties properties;
	VkMemoryRequirements requirements;
	VkResult result;
	int own;

	/* Nothing is handed out until the memory is bound. */
	*buffer = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;

	/* A memory type the device does not have cannot be named. */
	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	if (type >= properties.memoryTypeCount)
		return VK_ERROR_INVALID_EXTERNAL_HANDLE;

	/* The buffer over the other side's memory. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.pNext = &external;
	info.size = bytes;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(device, &info, NULL, buffer);
	if (result != VK_SUCCESS)
		return result;

	/* The imported memory is exactly the exported one, so it must hold the buffer. */
	vkGetBufferMemoryRequirements(device, *buffer, &requirements);
	if (requirements.size > bytes || (requirements.memoryTypeBits & (1U << type)) == 0U) {
		vkDestroyBuffer(device, *buffer, NULL);
		*buffer = VK_NULL_HANDLE;
		return VK_ERROR_INVALID_EXTERNAL_HANDLE;
	}

	/* A successful import takes the fd it is given, so it gets a duplicate. */
	own = dup(fd);
	if (own < 0) {
		vkDestroyBuffer(device, *buffer, NULL);
		*buffer = VK_NULL_HANDLE;
		return VK_ERROR_INVALID_EXTERNAL_HANDLE;
	}

	/* The import of the allocation. */
	memset(&import, 0, sizeof(import));
	import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	import.fd = own;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &import;
	allocate.allocationSize = bytes;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(device, &allocate, NULL, memory);
	if (result != VK_SUCCESS) {
		close(own);
		vkDestroyBuffer(device, *buffer, NULL);
		*buffer = VK_NULL_HANDLE;
		return result;
	}

	/* The buffer names the imported memory. */
	result = vkBindBufferMemory(device, *buffer, *memory, 0);
	if (result != VK_SUCCESS) {
		vkDestroyBuffer(device, *buffer, NULL);
		vkFreeMemory(device, *memory, NULL);
		*buffer = VK_NULL_HANDLE;
		*memory = VK_NULL_HANDLE;
		return result;
	}

	/* Succeeded: the buffer is the other side's memory. */
	return VK_SUCCESS;
}

/*
 * Destroys the pass (NULL is ignored).  The caller has waited for every
 * submission that used it.
 */
void
kwl_nv12_close(
	struct kwl_nv12 *nv12)
{
	/* A pass that was never made has nothing. */
	if (nv12 == NULL)
		return;

	/* The vertex buffer. */
	if (nv12->vertices != VK_NULL_HANDLE)
		vkDestroyBuffer(nv12->device, nv12->vertices, NULL);

	/* The memory of the vertices. */
	if (nv12->vertex_memory != VK_NULL_HANDLE)
		vkFreeMemory(nv12->device, nv12->vertex_memory, NULL);

	/* The pipeline and what it reads through; the sets go with their pool. */
	if (nv12->pipeline != VK_NULL_HANDLE)
		vkDestroyPipeline(nv12->device, nv12->pipeline, NULL);

	/* The layout of the pipeline. */
	if (nv12->layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(nv12->device, nv12->layout, NULL);

	/* The sets go with the pool. */
	if (nv12->pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(nv12->device, nv12->pool, NULL);

	/* The layout of the sets. */
	if (nv12->set_layout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(nv12->device, nv12->set_layout, NULL);

	/* The sampler. */
	if (nv12->sampler != VK_NULL_HANDLE)
		vkDestroySampler(nv12->device, nv12->sampler, NULL);

	/* The packed picture and the pass into it. */
	if (nv12->framebuffer != VK_NULL_HANDLE)
		vkDestroyFramebuffer(nv12->device, nv12->framebuffer, NULL);

	/* The render pass. */
	if (nv12->pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(nv12->device, nv12->pass, NULL);

	/* The view of the packed picture. */
	if (nv12->packed_view != VK_NULL_HANDLE)
		vkDestroyImageView(nv12->device, nv12->packed_view, NULL);

	/* The packed picture. */
	if (nv12->packed != VK_NULL_HANDLE)
		vkDestroyImage(nv12->device, nv12->packed, NULL);

	/* The memory of it. */
	if (nv12->packed_memory != VK_NULL_HANDLE)
		vkFreeMemory(nv12->device, nv12->packed_memory, NULL);

	/* The state itself. */
	free(nv12);
}

/* Finds a memory type the bits allow with the wanted properties, 1 when there is one. */
static int
nv12_memory_type(
	VkPhysicalDevice physical,
	uint32_t bits,
	VkMemoryPropertyFlags wanted,
	uint32_t *type)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	/* The first type the resource allows that has every wanted property. */
	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;

		/* A type without the wanted properties is passed over. */
		if ((properties.memoryTypes[index].propertyFlags & wanted) != wanted)
			continue;

		/* The first type that serves. */
		*type = index;
		return 1;
	}

	/* No type has them. */
	return 0;
}

/* Allocates memory for a resource's requirements with the wanted properties. */
static VkResult
nv12_allocate(
	struct kwl_nv12 *nv12,
	const VkMemoryRequirements *requirements,
	VkMemoryPropertyFlags wanted,
	VkDeviceMemory *memory)
{
	VkMemoryAllocateInfo allocate;
	uint32_t type;
	VkResult result;
	int found;

	/* The type the resource allows, with the properties the caller needs. */
	found = nv12_memory_type(nv12->physical, requirements->memoryTypeBits, wanted, &type);
	if (!found)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* The allocation. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements->size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(nv12->device, &allocate, NULL, memory);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the caller binds it. */
	return VK_SUCCESS;
}

/* Makes the packed picture, its memory and its view. */
static VkResult
nv12_packed_create(
	struct kwl_nv12 *nv12)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;
	VkResult result;

	/* Drawn into, then copied out. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = VK_FORMAT_R8G8B8A8_UNORM;
	info.extent.width = nv12->packed_width;
	info.extent.height = nv12->packed_height;
	info.extent.depth = 1U;
	info.mipLevels = 1U;
	info.arrayLayers = 1U;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(nv12->device, &info, NULL, &nv12->packed);
	if (result != VK_SUCCESS)
		return result;

	/* Its memory, on the device. */
	vkGetImageMemoryRequirements(nv12->device, nv12->packed, &requirements);
	result = nv12_allocate(nv12, &requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &nv12->packed_memory);
	if (result != VK_SUCCESS)
		return result;

	/* Gives the image its memory. */
	result = vkBindImageMemory(nv12->device, nv12->packed, nv12->packed_memory, 0);
	if (result != VK_SUCCESS)
		return result;

	/* The view the framebuffer draws through. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = nv12->packed;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_R8G8B8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(nv12->device, &view, NULL, &nv12->packed_view);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the packed picture exists. */
	return VK_SUCCESS;
}

/* Makes the render pass that leaves the packed picture ready to be copied from. */
static VkResult
nv12_pass_create(
	struct kwl_nv12 *nv12)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo info;
	VkResult result;

	/* Every texel is written, so nothing is loaded; the copy reads it after. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* The last picture's copy is done before the draw, and the draw before this copy. */
	memset(dependencies, 0, sizeof(dependencies));
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0U;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].srcSubpass = 0U;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

	/* The pass of the one attachment. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 1U;
	info.pAttachments = &attachment;
	info.subpassCount = 1U;
	info.pSubpasses = &subpass;
	info.dependencyCount = 2U;
	info.pDependencies = dependencies;
	result = vkCreateRenderPass(nv12->device, &info, NULL, &nv12->pass);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the pass exists. */
	return VK_SUCCESS;
}

/* Makes the framebuffer of the packed picture. */
static VkResult
nv12_framebuffer_create(
	struct kwl_nv12 *nv12)
{
	VkFramebufferCreateInfo info;
	VkResult result;

	/* The packed picture alone. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	info.renderPass = nv12->pass;
	info.attachmentCount = 1U;
	info.pAttachments = &nv12->packed_view;
	info.width = nv12->packed_width;
	info.height = nv12->packed_height;
	info.layers = 1U;
	result = vkCreateFramebuffer(nv12->device, &info, NULL, &nv12->framebuffer);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the pass has somewhere to draw. */
	return VK_SUCCESS;
}

/* Makes the sampler, the set layout, the pool of the sets and the pipeline layout. */
static VkResult
nv12_layouts_create(
	struct kwl_nv12 *nv12)
{
	VkSamplerCreateInfo sampler;
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_info;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	VkPushConstantRange range;
	VkPipelineLayoutCreateInfo layout;
	VkResult result;

	/* Linear, so one sample between four pixels averages them. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_LINEAR;
	sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	result = vkCreateSampler(nv12->device, &sampler, NULL, &nv12->sampler);
	if (result != VK_SUCCESS)
		return result;

	/* The one picture the fragment shader reads. */
	memset(&binding, 0, sizeof(binding));
	binding.binding = 0U;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 1U;
	set_info.pBindings = &binding;
	result = vkCreateDescriptorSetLayout(nv12->device, &set_info, NULL, &nv12->set_layout);
	if (result != VK_SUCCESS)
		return result;

	/* Room for one set of each source. */
	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = KWL_NV12_SOURCES;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = KWL_NV12_SOURCES;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(nv12->device, &pool, NULL, &nv12->pool);
	if (result != VK_SUCCESS)
		return result;

	/* The set and the sizes. */
	memset(&range, 0, sizeof(range));
	range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	range.size = sizeof(struct nv12_constants);
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &nv12->set_layout;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &range;
	result = vkCreatePipelineLayout(nv12->device, &layout, NULL, &nv12->layout);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the draw has its bindings. */
	return VK_SUCCESS;
}

/* Makes the pipeline that draws the packed picture, without blending. */
static VkResult
nv12_pipeline_create(
	struct kwl_nv12 *nv12)
{
	VkShaderModuleCreateInfo module;
	VkShaderModule vertex;
	VkShaderModule fragment;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attribute;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo viewports;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState blend_attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkGraphicsPipelineCreateInfo info;
	VkResult result;

	/* The shaders, needed only while the pipeline is made. */
	memset(&module, 0, sizeof(module));
	module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module.codeSize = sizeof(kwl_nv12_out_vert);
	module.pCode = kwl_nv12_out_vert;
	result = vkCreateShaderModule(nv12->device, &module, NULL, &vertex);
	if (result != VK_SUCCESS)
		return result;

	/* The fragment shader, from the same description. */
	module.codeSize = sizeof(kwl_nv12_out_frag);
	module.pCode = kwl_nv12_out_frag;
	result = vkCreateShaderModule(nv12->device, &module, NULL, &fragment);
	if (result != VK_SUCCESS) {
		vkDestroyShaderModule(nv12->device, vertex, NULL);
		return result;
	}

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;
	stages[1].pName = "main";

	/* The quad's corners. */
	memset(&binding, 0, sizeof(binding));
	binding.binding = 0U;
	binding.stride = NV12_VERTEX_BYTES;
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	memset(&attribute, 0, sizeof(attribute));
	attribute.location = 0U;
	attribute.binding = 0U;
	attribute.format = VK_FORMAT_R32G32_SFLOAT;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 1U;
	input.pVertexAttributeDescriptions = &attribute;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	/* The size is the pass's for life, so the viewport is part of the pipeline. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)nv12->packed_width;
	viewport.height = (float)nv12->packed_height;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = nv12->packed_width;
	scissor.extent.height = nv12->packed_height;
	memset(&viewports, 0, sizeof(viewports));
	viewports.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewports.viewportCount = 1U;
	viewports.pViewports = &viewport;
	viewports.scissorCount = 1U;
	viewports.pScissors = &scissor;

	/* Filled triangles, one sample, the fragment written as it is. */
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&blend_attachment, 0, sizeof(blend_attachment));
	blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
					  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &blend_attachment;

	/* The pipeline in the pass of the packed picture. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.stageCount = 2U;
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewports;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pColorBlendState = &blend;
	info.layout = nv12->layout;
	info.renderPass = nv12->pass;
	result = vkCreateGraphicsPipelines(nv12->device, VK_NULL_HANDLE, 1U, &info, NULL, &nv12->pipeline);

	/* The modules are needed no more. */
	vkDestroyShaderModule(nv12->device, fragment, NULL);
	vkDestroyShaderModule(nv12->device, vertex, NULL);
	if (result != VK_SUCCESS) {
		nv12->pipeline = VK_NULL_HANDLE;
		return result;
	}

	/* Succeeded: the pipeline exists. */
	return VK_SUCCESS;
}

/* Makes the buffer of the quad's six corners, from (0, 0) to (1, 1). */
static VkResult
nv12_vertices_create(
	struct kwl_nv12 *nv12)
{
	static const float corners[NV12_VERTICES][2] = {
		{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f },
		{ 0.0f, 1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }
	};
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	void *mapped;
	VkResult result;

	/* A small buffer the host fills once. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = sizeof(corners);
	info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(nv12->device, &info, NULL, &nv12->vertices);
	if (result != VK_SUCCESS)
		return result;

	/* Its memory, visible to the host without a flush. */
	vkGetBufferMemoryRequirements(nv12->device, nv12->vertices, &requirements);
	result = nv12_allocate(nv12, &requirements,
			       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			       &nv12->vertex_memory);
	if (result != VK_SUCCESS)
		return result;

	/* Gives the buffer its memory. */
	result = vkBindBufferMemory(nv12->device, nv12->vertices, nv12->vertex_memory, 0);
	if (result != VK_SUCCESS)
		return result;

	/* The corners. */
	result = vkMapMemory(nv12->device, nv12->vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped);
	if (result != VK_SUCCESS)
		return result;

	/* Writes the three corners into it. */
	memcpy(mapped, corners, sizeof(corners));
	vkUnmapMemory(nv12->device, nv12->vertex_memory);

	/* Succeeded: the quad is ready. */
	return VK_SUCCESS;
}

/* Records one barrier of the whole of a buffer. */
static void
nv12_record_barrier(
	VkCommandBuffer command,
	VkBuffer buffer,
	uint32_t from,
	uint32_t to,
	VkAccessFlags before,
	VkAccessFlags after,
	VkPipelineStageFlags stage,
	VkPipelineStageFlags next)
{
	VkBufferMemoryBarrier barrier;

	/* The buffer's ownership and visibility change together. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	barrier.srcAccessMask = before;
	barrier.dstAccessMask = after;
	barrier.srcQueueFamilyIndex = from;
	barrier.dstQueueFamilyIndex = to;
	barrier.buffer = buffer;
	barrier.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(command, stage, next, 0, 0, NULL, 1U, &barrier, 0, NULL);
}
