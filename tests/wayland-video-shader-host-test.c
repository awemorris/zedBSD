/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the compositor's NV12 shaders show a picture where the
 * overlay's plane does (userland/desktop/wayland/shaders/quad-nv12.vert and
 * quad-nv12.frag, the words in shaders.h), run on the host's software Vulkan:
 *
 *   chroma  drawn one pixel a luma sample, each even column takes the
 *           chroma sample sited on it whole, and each odd column the middle
 *           of the two beside it (chroma sited on the left of each pair);
 *           the same for a part of the picture cut out of it (a viewport);
 *           with an odd width, whose UV plane is rounded up, the shift is a
 *           quarter of a pixel of that plane
 *   place   drawn scaled 1.25 times at a destination, each column of luma
 *           is the one a plane reads there: the source's column
 *           (x + 0.5 - left) * source / destination, filtered between the two
 *           nearest; pixels outside the destination are not touched
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    tests/wayland-video-shader-host-test.c -lvulkan -lm -o <out>
 * VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json <out>
 */

#include "userland/desktop/wayland/shaders.h"

#include <vulkan/vulkan.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stops the run when a Vulkan call fails: nothing after it can be checked. */
#define MUST(call) must((call), #call, __LINE__)

/* The device, and what every draw uses. */
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static VkSampler sampler;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool descriptor_pool;
static VkPipelineLayout layout;
static VkRenderPass render_pass;
static uint32_t family;

/* One image with its memory and view. */
struct picture {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
};

/* A buffer in memory the host reads and writes. */
struct block {
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *map;
};

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void must(VkResult result, const char *what, int line);
static void check(int condition, const char *name);
static void setup(void);
static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted);
static void make_picture(struct picture *picture, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage, VkImageTiling tiling, VkMemoryPropertyFlags properties);
static void make_block(struct block *block, VkDeviceSize size, VkBufferUsageFlags usage);
static void fill_picture(struct picture *picture, const uint8_t *bytes, uint32_t row, uint32_t rows);
static void draw(struct picture *luma, struct picture *chroma, uint32_t luma_width, uint32_t width, uint32_t height, const float *place, const float *uv, uint8_t *out);
static uint8_t expected_grey(double y);
static uint8_t expected_blue(double y, double u);
static void case_chroma(const char *what, uint32_t luma_width, uint32_t chroma_width, uint32_t cut, uint32_t columns);
static void case_place(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	setup();
	case_chroma("whole", 32U, 16U, 0U, 32U);
	case_chroma("cut", 64U, 32U, 10U, 32U);
	case_chroma("odd", 31U, 16U, 0U, 31U);
	case_place();

	/* Reports the tally. */
	printf("wayland-video-shader-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * Chroma stripes drawn one pixel a luma sample: the columns take the samples
 * as sited on the left.  The pixel drawn at column x reads the picture at
 * luma pixel cut + x + 0.5, which is chroma texel coordinate (that) *
 * chroma_width / luma_width, plus a quarter for the siting, less the half a
 * texel's centre lies in from its edge.  For a UV plane of half the width
 * this is (cut + x) / 2: sample i at column 2i, the middle of two between.
 */
static void
case_chroma(
	const char *what,
	uint32_t luma_width,
	uint32_t chroma_width,
	uint32_t cut,
	uint32_t columns)
{
	struct picture luma;
	struct picture chroma;
	static uint8_t y_bytes[64 * 8];
	static uint8_t uv_bytes[32 * 4 * 2];
	static uint8_t out[64 * 8 * 4];
	float place[4];
	float uv[4];
	double position;
	double weight;
	double u;
	uint8_t wanted;
	uint32_t i;
	uint32_t x;
	int first;
	int second;
	int difference;
	char name[96];

	/* A flat luma, and chroma columns of two colours. */
	memset(y_bytes, 126, sizeof(y_bytes));
	for (i = 0U; i < chroma_width * 4U; i++) {
		uv_bytes[i * 2U] = (i % chroma_width) % 2U == 0U ? 96U : 160U;
		uv_bytes[i * 2U + 1U] = 128U;
	}
	make_picture(&luma, VK_FORMAT_R8_UNORM, luma_width, 8U, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_LINEAR, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	make_picture(&chroma, VK_FORMAT_R8G8_UNORM, chroma_width, 4U, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_LINEAR, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	fill_picture(&luma, y_bytes, luma_width, 8U);
	fill_picture(&chroma, uv_bytes, chroma_width * 2U, 4U);

	/* The part of the picture from the cut, one pixel a luma sample. */
	place[0] = 0.0f;
	place[1] = 0.0f;
	place[2] = (float)columns;
	place[3] = 8.0f;
	uv[0] = (float)cut / (float)luma_width;
	uv[1] = 0.0f;
	uv[2] = (float)(cut + columns) / (float)luma_width;
	uv[3] = 1.0f;
	draw(&luma, &chroma, luma_width, columns, 8U, place, uv, out);

	/* Each column takes the two samples beside its place, the edge ones at the ends. */
	for (x = 0U; x < columns; x++) {
		position = ((double)(cut + x) + 0.5) * (double)chroma_width / (double)luma_width + 0.25 - 0.5;
		first = (int)floor(position);
		weight = position - (double)first;
		second = first + 1;
		if (first < 0)
			first = 0;
		if (second > (int)chroma_width - 1)
			second = (int)chroma_width - 1;
		u = (first % 2 == 0 ? 96.0 : 160.0) * (1.0 - weight) + (second % 2 == 0 ? 96.0 : 160.0) * weight;
		wanted = expected_blue(126.0, u);
		difference = abs((int)out[(4U * columns + x) * 4U + 2U] - (int)wanted);
		snprintf(name, sizeof(name), "chroma %s: column %u is %u, wanted %u", what, x, out[(4U * columns + x) * 4U + 2U], wanted);
		check(difference <= 3, name);
	}
}

/* Luma stripes drawn 1.25 times as large at (3,1): each pixel is the source column a plane reads there. */
static void
case_place(
	void)
{
	struct picture luma;
	struct picture chroma;
	static uint8_t y_bytes[64 * 16];
	static uint8_t uv_bytes[32 * 8 * 2];
	static uint8_t out[96 * 32 * 4];
	static const float uv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	float place[4];
	double source;
	double weight;
	double y;
	int column;
	int left;
	int right;
	unsigned x;
	unsigned index;
	int difference;
	int clear;
	uint8_t wanted;
	char name[64];

	/* Columns of luma four wide, chroma flat. */
	for (index = 0U; index < 64U * 16U; index++)
		y_bytes[index] = ((index % 64U) / 4U) % 2U == 0U ? 16U : 235U;
	memset(uv_bytes, 128, sizeof(uv_bytes));
	make_picture(&luma, VK_FORMAT_R8_UNORM, 64U, 16U, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_LINEAR, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	make_picture(&chroma, VK_FORMAT_R8G8_UNORM, 32U, 8U, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_LINEAR, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	fill_picture(&luma, y_bytes, 64U, 16U);
	fill_picture(&chroma, uv_bytes, 64U, 8U);
	place[0] = 3.0f;
	place[1] = 1.0f;
	place[2] = 80.0f;
	place[3] = 20.0f;
	draw(&luma, &chroma, 64U, 96U, 32U, place, uv, out);

	for (x = 0U; x < 96U; x++) {
		/* Outside the destination, the clear colour stays. */
		if (x < 3U || x >= 83U) {
			clear = out[(10U * 96U + x) * 4U] == 0U && out[(10U * 96U + x) * 4U + 3U] == 0U;
			snprintf(name, sizeof(name), "place: column %u outside", x);
			check(clear, name);
			continue;
		}

		/* The source column a plane reads at the pixel's middle, between the two texel centres. */
		source = ((double)x + 0.5 - 3.0) * 64.0 / 80.0 - 0.5;
		column = (int)floor(source);
		weight = source - (double)column;
		left = column < 0 ? 0 : column;
		right = column + 1 > 63 ? 63 : column + 1;
		y = (double)y_bytes[left] * (1.0 - weight) + (double)y_bytes[right] * weight;
		wanted = expected_grey(y);
		difference = abs((int)out[(10U * 96U + x) * 4U + 1U] - (int)wanted);
		snprintf(name, sizeof(name), "place: column %u is %u, wanted %u", x, out[(10U * 96U + x) * 4U + 1U], wanted);
		check(difference <= 3, name);
	}
}

/* BT.709 limited-range grey of a luma byte. */
static uint8_t
expected_grey(
	double y)
{
	double value;

	value = (y - 16.0) / 219.0;
	if (value < 0.0)
		value = 0.0;
	if (value > 1.0)
		value = 1.0;
	return (uint8_t)(value * 255.0 + 0.5);
}

/* BT.709 limited-range blue of a luma byte and a Cb byte (Cr neutral). */
static uint8_t
expected_blue(
	double y,
	double u)
{
	double value;

	value = (y - 16.0) / 219.0 + 1.8556 * (u - 127.5) / 224.0;
	if (value < 0.0)
		value = 0.0;
	if (value > 1.0)
		value = 1.0;
	return (uint8_t)(value * 255.0 + 0.5);
}

/* Counts a check, naming one that failed. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition != 0)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* Ends the run on a failed Vulkan call. */
static void
must(
	VkResult result,
	const char *what,
	int line)
{
	if (result == VK_SUCCESS)
		return;
	printf("wayland-video-shader-host-test: %s at line %d answered %d\n", what, line, (int)result);
	exit(1);
}

/* The instance, a software device, the sampler compose.c uses and the pipeline's layout and pass. */
static void
setup(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_info;
	VkDeviceQueueCreateInfo queue_info;
	VkDeviceCreateInfo device_info;
	VkCommandPoolCreateInfo pool_info;
	VkSamplerCreateInfo sampler_info;
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo set_info;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo descriptor_info;
	VkPushConstantRange range;
	VkPipelineLayoutCreateInfo layout_info;
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkRenderPassCreateInfo pass_info;
	VkInstance instance;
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
	MUST(vkCreateInstance(&instance_info, NULL, &instance));
	count = 1U;
	(void)vkEnumeratePhysicalDevices(instance, &count, &physical);
	if (count == 0U) {
		printf("wayland-video-shader-host-test: no Vulkan device\n");
		exit(1);
	}

	/* A queue that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U) {
			family = index;
			break;
		}
	}
	priority = 1.0f;
	memset(&queue_info, 0, sizeof(queue_info));
	queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_info.queueFamilyIndex = family;
	queue_info.queueCount = 1U;
	queue_info.pQueuePriorities = &priority;
	memset(&device_info, 0, sizeof(device_info));
	device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_info.queueCreateInfoCount = 1U;
	device_info.pQueueCreateInfos = &queue_info;
	MUST(vkCreateDevice(physical, &device_info, NULL, &device));
	vkGetDeviceQueue(device, family, 0U, &queue);

	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.queueFamilyIndex = family;
	MUST(vkCreateCommandPool(device, &pool_info, NULL, &pool));

	/* The linear, clamped sampler the compositor's NV12 sets take. */
	memset(&sampler_info, 0, sizeof(sampler_info));
	sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler_info.magFilter = VK_FILTER_LINEAR;
	sampler_info.minFilter = VK_FILTER_LINEAR;
	sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	MUST(vkCreateSampler(device, &sampler_info, NULL, &sampler));

	memset(bindings, 0, sizeof(bindings));
	for (index = 0U; index < 2U; index++) {
		bindings[index].binding = index;
		bindings[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		bindings[index].descriptorCount = 1U;
		bindings[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	memset(&set_info, 0, sizeof(set_info));
	set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_info.bindingCount = 2U;
	set_info.pBindings = bindings;
	MUST(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout));
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = 8U;
	memset(&descriptor_info, 0, sizeof(descriptor_info));
	descriptor_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	descriptor_info.maxSets = 4U;
	descriptor_info.poolSizeCount = 1U;
	descriptor_info.pPoolSizes = &size;
	MUST(vkCreateDescriptorPool(device, &descriptor_info, NULL, &descriptor_pool));
	range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	range.offset = 0U;
	range.size = 36U;
	memset(&layout_info, 0, sizeof(layout_info));
	layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout_info.setLayoutCount = 1U;
	layout_info.pSetLayouts = &set_layout;
	layout_info.pushConstantRangeCount = 1U;
	layout_info.pPushConstantRanges = &range;
	MUST(vkCreatePipelineLayout(device, &layout_info, NULL, &layout));

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&pass_info, 0, sizeof(pass_info));
	pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass_info.attachmentCount = 1U;
	pass_info.pAttachments = &attachment;
	pass_info.subpassCount = 1U;
	pass_info.pSubpasses = &subpass;
	MUST(vkCreateRenderPass(device, &pass_info, NULL, &render_pass));
}

/* The first memory type among bits with the wanted properties. */
static uint32_t
memory_type(
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}
	printf("wayland-video-shader-host-test: no memory type\n");
	exit(1);
}

/* An image of its own memory and a view of it. */
static void
make_picture(
	struct picture *picture,
	VkFormat format,
	uint32_t width,
	uint32_t height,
	VkImageUsageFlags usage,
	VkImageTiling tiling,
	VkMemoryPropertyFlags properties)
{
	VkImageCreateInfo image_info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view_info;

	memset(&image_info, 0, sizeof(image_info));
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	image_info.format = format;
	image_info.extent.width = width;
	image_info.extent.height = height;
	image_info.extent.depth = 1U;
	image_info.mipLevels = 1U;
	image_info.arrayLayers = 1U;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = tiling;
	image_info.usage = usage;
	image_info.initialLayout = tiling == VK_IMAGE_TILING_LINEAR ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED;
	MUST(vkCreateImage(device, &image_info, NULL, &picture->image));
	vkGetImageMemoryRequirements(device, picture->image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_type(requirements.memoryTypeBits, properties);
	MUST(vkAllocateMemory(device, &allocate, NULL, &picture->memory));
	MUST(vkBindImageMemory(device, picture->image, picture->memory, 0U));
	memset(&view_info, 0, sizeof(view_info));
	view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_info.image = picture->image;
	view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_info.format = format;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.subresourceRange.levelCount = 1U;
	view_info.subresourceRange.layerCount = 1U;
	MUST(vkCreateImageView(device, &view_info, NULL, &picture->view));
}

/* A host-visible buffer, mapped. */
static void
make_block(
	struct block *block,
	VkDeviceSize size,
	VkBufferUsageFlags usage)
{
	VkBufferCreateInfo buffer_info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;

	memset(&buffer_info, 0, sizeof(buffer_info));
	buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer_info.size = size;
	buffer_info.usage = usage;
	MUST(vkCreateBuffer(device, &buffer_info, NULL, &block->buffer));
	vkGetBufferMemoryRequirements(device, block->buffer, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	MUST(vkAllocateMemory(device, &allocate, NULL, &block->memory));
	MUST(vkBindBufferMemory(device, block->buffer, block->memory, 0U));
	MUST(vkMapMemory(device, block->memory, 0U, VK_WHOLE_SIZE, 0U, &block->map));
}

/* Writes rows of bytes into a linear image. */
static void
fill_picture(
	struct picture *picture,
	const uint8_t *bytes,
	uint32_t row,
	uint32_t rows)
{
	VkImageSubresource subresource;
	VkSubresourceLayout placement;
	uint8_t *map;
	uint32_t index;

	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkGetImageSubresourceLayout(device, picture->image, &subresource, &placement);
	MUST(vkMapMemory(device, picture->memory, 0U, VK_WHOLE_SIZE, 0U, (void **)&map));
	for (index = 0U; index < rows; index++)
		memcpy(map + placement.offset + placement.rowPitch * index, bytes + (size_t)row * index, row);
	vkUnmapMemory(device, picture->memory);
}

/*
 * Draws one quad of an NV12 picture into a target of width x height, placed
 * as compose.c places it, and copies the target's pixels out.
 */
static void
draw(
	struct picture *luma,
	struct picture *chroma,
	uint32_t luma_width,
	uint32_t width,
	uint32_t height,
	const float *place,
	const float *uv,
	uint8_t *out)
{
	static const float corners[12] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f };
	struct picture target;
	struct block vertices;
	struct block readback;
	struct picture *planes[2];
	VkShaderModule modules[2];
	VkShaderModuleCreateInfo module_info;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attribute;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo viewports;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo samples;
	VkPipelineColorBlendAttachmentState blend;
	VkPipelineColorBlendStateCreateInfo blending;
	VkGraphicsPipelineCreateInfo pipeline_info;
	VkPipeline pipeline;
	VkFramebufferCreateInfo frame_info;
	VkFramebuffer frame;
	VkDescriptorSetAllocateInfo set_allocate;
	VkDescriptorSet set;
	VkDescriptorImageInfo images[2];
	VkWriteDescriptorSet writes[2];
	VkCommandBufferAllocateInfo command_info;
	VkCommandBuffer command;
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier[2];
	VkRenderPassBeginInfo pass_begin;
	VkClearValue clear;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	VkDeviceSize offset;
	float constants[9];
	uint32_t index;

	planes[0] = luma;
	planes[1] = chroma;
	make_picture(&target, VK_FORMAT_R8G8B8A8_UNORM, width, height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_TILING_OPTIMAL, 0U);
	make_block(&vertices, sizeof(corners), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	memcpy(vertices.map, corners, sizeof(corners));
	make_block(&readback, (VkDeviceSize)width * height * 4U, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

	memset(&module_info, 0, sizeof(module_info));
	module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_info.codeSize = sizeof(kwl_quad_nv12_vert);
	module_info.pCode = kwl_quad_nv12_vert;
	MUST(vkCreateShaderModule(device, &module_info, NULL, &modules[0]));
	module_info.codeSize = sizeof(kwl_quad_nv12_frag);
	module_info.pCode = kwl_quad_nv12_frag;
	MUST(vkCreateShaderModule(device, &module_info, NULL, &modules[1]));
	memset(stages, 0, sizeof(stages));
	for (index = 0U; index < 2U; index++) {
		stages[index].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[index].stage = index == 0U ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[index].module = modules[index];
		stages[index].pName = "main";
	}
	binding.binding = 0U;
	binding.stride = 2U * sizeof(float);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	attribute.location = 0U;
	attribute.binding = 0U;
	attribute.format = VK_FORMAT_R32G32_SFLOAT;
	attribute.offset = 0U;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 1U;
	input.pVertexAttributeDescriptions = &attribute;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	viewport.x = 0.0f;
	viewport.y = 0.0f;
	viewport.width = (float)width;
	viewport.height = (float)height;
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent.width = width;
	scissor.extent.height = height;
	memset(&viewports, 0, sizeof(viewports));
	viewports.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewports.viewportCount = 1U;
	viewports.pViewports = &viewport;
	viewports.scissorCount = 1U;
	viewports.pScissors = &scissor;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	memset(&samples, 0, sizeof(samples));
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.colorWriteMask = 0xfU;
	memset(&blending, 0, sizeof(blending));
	blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blending.attachmentCount = 1U;
	blending.pAttachments = &blend;
	memset(&pipeline_info, 0, sizeof(pipeline_info));
	pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipeline_info.stageCount = 2U;
	pipeline_info.pStages = stages;
	pipeline_info.pVertexInputState = &input;
	pipeline_info.pInputAssemblyState = &assembly;
	pipeline_info.pViewportState = &viewports;
	pipeline_info.pRasterizationState = &raster;
	pipeline_info.pMultisampleState = &samples;
	pipeline_info.pColorBlendState = &blending;
	pipeline_info.layout = layout;
	pipeline_info.renderPass = render_pass;
	MUST(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1U, &pipeline_info, NULL, &pipeline));
	memset(&frame_info, 0, sizeof(frame_info));
	frame_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	frame_info.renderPass = render_pass;
	frame_info.attachmentCount = 1U;
	frame_info.pAttachments = &target.view;
	frame_info.width = width;
	frame_info.height = height;
	frame_info.layers = 1U;
	MUST(vkCreateFramebuffer(device, &frame_info, NULL, &frame));

	memset(&set_allocate, 0, sizeof(set_allocate));
	set_allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set_allocate.descriptorPool = descriptor_pool;
	set_allocate.descriptorSetCount = 1U;
	set_allocate.pSetLayouts = &set_layout;
	MUST(vkAllocateDescriptorSets(device, &set_allocate, &set));
	memset(writes, 0, sizeof(writes));
	for (index = 0U; index < 2U; index++) {
		images[index].sampler = sampler;
		images[index].imageView = planes[index]->view;
		images[index].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = set;
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1U;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[index].pImageInfo = &images[index];
	}
	vkUpdateDescriptorSets(device, 2U, writes, 0U, NULL);

	memset(&command_info, 0, sizeof(command_info));
	command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	command_info.commandPool = pool;
	command_info.commandBufferCount = 1U;
	MUST(vkAllocateCommandBuffers(device, &command_info, &command));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(barrier, 0, sizeof(barrier));
	for (index = 0U; index < 2U; index++) {
		barrier[index].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier[index].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
		barrier[index].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier[index].oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
		barrier[index].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier[index].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier[index].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier[index].image = planes[index]->image;
		barrier[index].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier[index].subresourceRange.levelCount = 1U;
		barrier[index].subresourceRange.layerCount = 1U;
	}
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 2U, barrier);
	memset(&clear, 0, sizeof(clear));
	memset(&pass_begin, 0, sizeof(pass_begin));
	pass_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass_begin.renderPass = render_pass;
	pass_begin.framebuffer = frame;
	pass_begin.renderArea = scissor;
	pass_begin.clearValueCount = 1U;
	pass_begin.pClearValues = &clear;
	vkCmdBeginRenderPass(command, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	offset = 0U;
	vkCmdBindVertexBuffers(command, 0U, 1U, &vertices.buffer, &offset);
	vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0U, 1U, &set, 0U, NULL);

	/* The corners in device coordinates and the part of the picture, as compose_quad_place_mode gives them. */
	constants[0] = 2.0f * place[0] / (float)width - 1.0f;
	constants[1] = 2.0f * place[1] / (float)height - 1.0f;
	constants[2] = 2.0f * (place[0] + place[2]) / (float)width - 1.0f;
	constants[3] = 2.0f * (place[1] + place[3]) / (float)height - 1.0f;
	memcpy(&constants[4], uv, 4U * sizeof(float));
	constants[8] = 0.25f / (float)((luma_width + 1U) / 2U);
	vkCmdPushConstants(command, layout, VK_SHADER_STAGE_VERTEX_BIT, 0U, sizeof(constants), constants);
	vkCmdDraw(command, 6U, 1U, 0U, 0U);
	vkCmdEndRenderPass(command);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(command, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1U, &copy);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(queue));
	memcpy(out, readback.map, (size_t)width * height * 4U);
}
