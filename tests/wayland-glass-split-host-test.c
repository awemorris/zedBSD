/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a shape drawn in parts looks like the shape drawn
 * whole (userland/desktop/wayland/glass.c): its inside by itself and its
 * edges around it cover every pixel once, whatever the shape's size.
 *
 * Each case draws one shape twice over the same picture with the
 * compositor's own shaders and blending, on whatever Vulkan device the host
 * has (the software one does), and compares the two results pixel by pixel:
 * once as a frame draws it, in parts when it is large enough, and once as the
 * backdrop's passes and a moved layer draw it, always whole.  A pixel may
 * differ by one step of a byte.  The cases are glass, dark glass, images,
 * solid colours, shadows and outlines, see-through and opaque, faded as a
 * whole and not, in both appearances, at three scales, on whole pixels and
 * between them, with insides smaller and larger than every limit the drawing
 * has.  The pixels handed to the GPU are counted too: a part drawn twice is
 * found even where the second drawing leaves the colour as it was.
 *
 * tests/wayland-glass-split-host-test.sh builds and runs it.
 */

#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/glass.h"
#include "userland/desktop/wayland/shaders.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The size of the picture the shapes are drawn into (wayland-glass-gaps-host-test.c, which includes this file, has its own). */
#if !defined(TEST_WIDTH)
#define TEST_WIDTH	512U
#define TEST_HEIGHT	400U
#endif

/* The side of the picture under the shapes and of the one they show. */
#define TEST_SIDE	64U

/* The most a channel may differ between a shape in parts and whole, in steps of a byte. */
#define TEST_STEP	1

/* An image the test draws into or samples, and its memory. */
struct test_image {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkDescriptorSet set;
};

/* A buffer the test reads and writes through its mapping. */
struct test_buffer {
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *bytes;
};

/* One kind of shape tried: its mode, and what the kind adds to it. */
struct test_kind {
	const char *name;
	float mode;
	unsigned dark_glass;
	float opaque;
	float soft;
	float edge;
};

/* One size of box tried, with its corners' radius. */
struct test_size {
	float width;
	float height;
	float radius;
};

/* The Vulkan objects of the whole run, made by open_device and left to the process's end. */
static struct {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool commands;
	VkCommandBuffer command;
	VkDescriptorPool sets;
	VkDescriptorSetLayout set_layout;
	VkSampler sampler;
	VkFramebuffer framebuffer;
	struct test_image target;
	struct test_image ground;
	struct test_image picture;
	struct test_buffer corners;
	struct test_buffer readback;
} vulkan;

/* The compositor's records the drawing reads, and the list it writes. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_list list;

/* The pixels handed to the GPU since draw_shape began (kwl_compose_count_pixels). */
static uint64_t counted_pixels;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void need(int holds, const char *what);
static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted);
static void buffer_create(struct test_buffer *buffer, VkDeviceSize size, VkBufferUsageFlags usage);
static void image_create(struct test_image *image, uint32_t width, uint32_t height, VkImageUsageFlags usage);
static void image_fill(struct test_image *image, unsigned seed, int see_through);
static void image_upload(struct test_image *image, uint32_t width, uint32_t height, const uint8_t *texels);
static void image_set(struct test_image *image);
static void open_device(void);
static void open_pass(void);
static void open_pipelines(void);
static VkPipeline pipeline_create(const uint32_t *words, size_t bytes, int blended);
static void command_begin(void);
static void command_submit(void);
static uint64_t draw_shape(const struct glass_shape *shape, int whole, uint8_t *pixels);
static uint64_t outward(const float *quad);
static void check_shape(const struct glass_shape *shape, const char *name);
static void try_box(const struct test_kind *kind, const struct test_size *size, unsigned scale, float offset);

/* Stands in for the count of the pixels a draw covers: adds them, its edges taken outward to whole pixels. */
uint64_t
kwl_compose_count_pixels(
	struct kwl_server *counted,
	float x,
	float y,
	float width,
	float height,
	int blended)
{
	float quad[4];
	uint64_t pixels;

	(void)counted;
	(void)blended;

	/* The pixels of the draw's rectangle. */
	quad[0] = x;
	quad[1] = y;
	quad[2] = width;
	quad[3] = height;
	pixels = outward(quad);
	counted_pixels += pixels;
	return pixels;
}

/* Stands in for the log's count of draws, which the test does not read. */
void
kwl_compose_count_draw(
	struct kwl_server *counted,
	VkPipeline pipeline,
	VkDescriptorSet set,
	unsigned shape)
{
	(void)counted;
	(void)pipeline;
	(void)set;
	(void)shape;
}

/* Stands in for the log's count of a kind's pixels, which the test does not read. */
void
kwl_compose_count_kind(
	struct kwl_server *counted,
	unsigned kind,
	uint64_t pixels)
{
	(void)counted;
	(void)kind;
	(void)pixels;
}

/* Stands in for the joined quads: none ever waits. */
void
kwl_batch_flush(
	struct kwl_server *batched,
	struct kwl_list *command)
{
	(void)batched;
	(void)command;
}

/* Stands in for the glass's maps: there are none, so the glass is worked out. */
int
kwl_glass_map_set(
	struct kwl_server *mapped,
	const float *constants,
	VkDescriptorSet set,
	VkDescriptorSet *map_set)
{
	(void)mapped;
	(void)constants;
	(void)set;
	(void)map_set;
	return 0;
}

/* Stands in for the shadows' pictures: there are none, so a shadow is worked out. */
int
kwl_glass_shadow_set(
	struct kwl_server *shadowed,
	const float *box,
	float radius,
	float soft,
	const float *color,
	float *origin,
	float *size,
	VkDescriptorSet *set)
{
	(void)shadowed;
	(void)box;
	(void)radius;
	(void)soft;
	(void)color;
	(void)origin;
	(void)size;
	(void)set;
	return 0;
}

int
main(void)
{
	static const struct test_kind kinds[] = {
		{ "solid", MODE_SOLID, 0U, 0.0f, 0.0f, 0.0f },
		{ "image with alpha", MODE_IMAGE, 0U, 0.0f, 0.0f, 0.0f },
		{ "opaque image", MODE_IMAGE, 0U, 1.0f, 0.0f, 0.0f },
		{ "flat glass", MODE_GLASS, 0U, 0.0f, 1.0f, 0.7f },
		{ "glass", MODE_GLASS, 0U, 0.0f, 0.0f, 0.7f },
		{ "dark glass", MODE_GLASS, 1U, 0.0f, 1.0f, 0.5f },
		{ "shadow", MODE_SHADOW, 0U, 0.0f, 20.0f, 0.0f },
		{ "outline", MODE_RING, 0U, 0.0f, 2.0f, 0.0f }
	};
	/* The insides, at 100 %: too small to draw apart, the button's 118x44, the ones on each side of 96x96, and large ones. */
	static const struct test_size sizes[] = {
		{ 60.0f, 44.0f, 14.0f },
		{ 180.0f, 80.0f, 14.0f },
		{ 120.0f, 120.0f, 16.0f },
		{ 128.0f, 128.0f, 15.0f },
		{ 129.0f, 129.0f, 15.0f },
		{ 150.0f, 100.0f, 0.0f },
		{ 170.0f, 130.0f, 12.0f }
	};
	static const unsigned scales[] = { KWL_SCALE_ONE, 150U, 240U };
	static const float offsets[] = { 0.0f, 0.4f };
	unsigned kind;
	unsigned size;
	unsigned scale;
	unsigned offset;

	/* The device, what is drawn into, and the compositor's pipelines. */
	open_device();
	open_pass();
	open_pipelines();

	/* The records of an output whose whole picture is drawn. */
	server.glass = 1U;
	server.compose = &compose;
	server.pixel_width = TEST_WIDTH;
	server.pixel_height = TEST_HEIGHT;
	compose.scissor_now.extent.width = TEST_WIDTH;
	compose.scissor_now.extent.height = TEST_HEIGHT;

	/* Every kind at every size, scale and place. */
	for (kind = 0U; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
		for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
			for (scale = 0U; scale < sizeof(scales) / sizeof(scales[0]); scale++) {
				for (offset = 0U; offset < sizeof(offsets) / sizeof(offsets[0]); offset++)
					try_box(&kinds[kind], &sizes[size], scales[scale], offsets[offset]);
			}
		}
	}

	/* What held. */
	printf("glass-split host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/* Ends the test when something it is built on cannot be had. */
static void
need(
	int holds,
	const char *what)
{
	if (holds)
		return;

	printf("FAIL: cannot make %s\n", what);
	exit(1);
}

/* Tries a kind of shape in a box of a size, in both appearances, at three alphas and two opacities. */
static void
try_box(
	const struct test_kind *kind,
	const struct test_size *size,
	unsigned scale,
	float offset)
{
	static const float alphas[] = { 0.35f, 0.85f, 1.0f };
	static const float opacities[] = { 1.0f, 0.6f };
	struct glass_shape shape;
	char name[200];
	unsigned alpha;
	unsigned opacity;
	unsigned dark;

	/* The output's size in logical units at the scale. */
	server.scale120 = scale;
	server.width = TEST_WIDTH * KWL_SCALE_ONE / scale;
	server.height = TEST_HEIGHT * KWL_SCALE_ONE / scale;

	/* A shape in the scene's colours: a light tint, whose channels differ. */
	glass_shape_init(&shape, 21.0f + offset, 23.0f + offset, size->width, size->height);
	if (kind->mode == MODE_SHADOW) {
		shape.quad[0] -= kind->soft;
		shape.quad[1] -= kind->soft;
		shape.quad[2] += 2.0f * kind->soft;
		shape.quad[3] += 2.0f * kind->soft;
	}
	shape.mode = kind->mode;
	shape.radius = size->radius;
	shape.soft = kind->soft;
	shape.opaque = kind->opaque;
	shape.edge = kind->edge;
	shape.dark_glass = kind->dark_glass;
	shape.color[0] = 1.0f;
	shape.color[1] = 0.97f;
	shape.color[2] = 0.92f;
	shape.set = vulkan.picture.set;

	/* Each alpha, opacity and appearance. */
	for (alpha = 0U; alpha < 3U; alpha++) {
		for (opacity = 0U; opacity < 2U; opacity++) {
			for (dark = 0U; dark < 2U; dark++) {
				shape.color[3] = alphas[alpha];
				shape.opacity = opacities[opacity];
				server.dark = (int)dark;
				(void)snprintf(name, sizeof(name), "%s %.0fx%.0f radius=%.0f scale=%u offset=%.1f alpha=%.2f opacity=%.1f dark=%u",
				    kind->name, (double)size->width, (double)size->height, (double)size->radius, scale, (double)offset,
				    (double)alphas[alpha], (double)opacities[opacity], dark);
				check_shape(&shape, name);
			}
		}
	}
}

/* Checks that a shape drawn as a frame draws it is the shape drawn whole, each pixel drawn once. */
static void
check_shape(
	const struct glass_shape *shape,
	const char *name)
{
	static uint8_t parts[TEST_WIDTH * TEST_HEIGHT * 4U];
	static uint8_t whole[TEST_WIDTH * TEST_HEIGHT * 4U];
	uint64_t part_pixels;
	uint64_t whole_pixels;
	unsigned index;
	unsigned worst_at;
	unsigned differing;
	int worst;
	int step;

	/* The shape in parts, then whole. */
	part_pixels = draw_shape(shape, 0, parts);
	whole_pixels = draw_shape(shape, 1, whole);

	/* The channel that differs most. */
	worst = 0;
	worst_at = 0U;
	differing = 0U;
	for (index = 0U; index < sizeof(parts); index++) {
		step = abs((int)parts[index] - (int)whole[index]);
		if (step > TEST_STEP)
			differing++;
		if (step > worst) {
			worst = step;
			worst_at = index;
		}
	}

	/* The same picture. */
	checks++;
	if (worst > TEST_STEP) {
		failures++;
		printf("FAIL: %s: %u channels differ, most by %d at %u,%u: parts %u whole %u\n", name, differing, worst,
		    worst_at / 4U % TEST_WIDTH, worst_at / 4U / TEST_WIDTH, parts[worst_at], whole[worst_at]);
	}

	/* No pixel twice; only an outline's empty middle is left out. */
	checks++;
	if (part_pixels > whole_pixels || (part_pixels < whole_pixels && shape->mode != MODE_RING)) {
		failures++;
		printf("FAIL: %s: %llu pixels drawn in parts, %llu whole\n", name, (unsigned long long)part_pixels, (unsigned long long)whole_pixels);
	}
}

/*
 * Draws a shape over the ground's picture and reads the result; whole draws
 * it as a layer in its own place does in a backdrop's pass, which never
 * takes a shape apart.  Returns the pixels handed to the GPU for the shape.
 */
static uint64_t
draw_shape(
	const struct glass_shape *shape,
	int whole,
	uint8_t *pixels)
{
	struct glass_shape ground;
	VkRenderPassBeginInfo begin;
	VkClearValue clear;
	VkViewport viewport;
	VkBufferImageCopy copy;
	VkDeviceSize start;
	uint64_t drawn;
	unsigned scale;
	int dark;

	/* A new list, in the pass, over the whole target. */
	kwl_list_reset(&list);
	kwl_compose_bind_forget(&compose);
	compose.clip_scissor_valid = 0U;
	memset(&clear, 0, sizeof(clear));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = compose.pass;
	begin.framebuffer = vulkan.framebuffer;
	begin.renderArea = compose.scissor_now;
	begin.clearValueCount = 1U;
	begin.pClearValues = &clear;
	kwl_list_begin_render_pass(&list, &begin, VK_SUBPASS_CONTENTS_INLINE);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)TEST_WIDTH;
	viewport.height = (float)TEST_HEIGHT;
	viewport.maxDepth = 1.0f;
	kwl_list_set_viewport(&list, 0U, 1U, &viewport);
	kwl_list_set_scissor(&list, 0U, 1U, &compose.scissor_now);
	start = 0U;
	kwl_list_bind_vertex_buffers(&list, 0U, 1U, &vulkan.corners.buffer, &start);

	/* The ground: a picture over everything, drawn whole at 100 %. */
	scale = server.scale120;
	dark = server.dark;
	server.scale120 = KWL_SCALE_ONE;
	server.dark = 0;
	compose.backdrop_recording = 1U;
	glass_shape_init(&ground, 0.0f, 0.0f, (float)TEST_WIDTH, (float)TEST_HEIGHT);
	ground.mode = MODE_IMAGE;
	ground.opaque = 1.0f;
	ground.set = vulkan.ground.set;
	glass_shape_draw(&server, &list, &ground);
	server.scale120 = scale;
	server.dark = dark;

	/* The shape, as a frame draws it or whole. */
	compose.backdrop_recording = whole != 0 ? 1U : 0U;
	server.layer_on = whole != 0 ? 1 : 0;
	server.layer_scale = 1.0f;
	server.layer_opacity = 1.0f;
	counted_pixels = 0U;
	glass_shape_draw(&server, &list, shape);
	drawn = counted_pixels;
	compose.backdrop_recording = 0U;
	server.layer_on = 0;
	kwl_list_end_render_pass(&list);
	need(list.failed == 0U, "the display list");

	/* The target's pixels, copied out. */
	command_begin();
	kwl_list_replay(&list, vulkan.command);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = TEST_WIDTH;
	copy.imageExtent.height = TEST_HEIGHT;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(vulkan.command, vulkan.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vulkan.readback.buffer, 1U, &copy);
	command_submit();
	memcpy(pixels, vulkan.readback.bytes, (size_t)TEST_WIDTH * TEST_HEIGHT * 4U);

	/* The pixels the shape took. */
	return drawn;
}

/* Counts the whole pixels a rectangle (x, y, width, height) reaches, inside the target. */
static uint64_t
outward(
	const float *quad)
{
	float left;
	float top;
	float right;
	float bottom;

	/* The edges taken outward, kept inside the target. */
	left = fmaxf(floorf(quad[0]), 0.0f);
	top = fmaxf(floorf(quad[1]), 0.0f);
	right = fminf(ceilf(quad[0] + quad[2]), (float)TEST_WIDTH);
	bottom = fminf(ceilf(quad[1] + quad[3]), (float)TEST_HEIGHT);
	if (right <= left || bottom <= top)
		return 0U;

	return (uint64_t)(right - left) * (uint64_t)(bottom - top);
}

/* Finds a type of memory a resource takes that has the properties wanted. */
static uint32_t
memory_type(
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t index;

	/* The first type that fits. */
	vkGetPhysicalDeviceMemoryProperties(vulkan.physical, &memory);
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;
		if ((memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}

	/* None. */
	need(0, "memory of the type wanted");
	return 0U;
}

/* Makes a buffer the test keeps mapped. */
static void
buffer_create(
	struct test_buffer *buffer,
	VkDeviceSize size,
	VkBufferUsageFlags usage)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocation;
	VkResult result;

	/* The buffer. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage;
	result = vkCreateBuffer(vulkan.device, &info, NULL, &buffer->buffer);
	need(result == VK_SUCCESS, "a buffer");

	/* Its memory, mapped for the whole run. */
	vkGetBufferMemoryRequirements(vulkan.device, buffer->buffer, &requirements);
	memset(&allocation, 0, sizeof(allocation));
	allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocation.allocationSize = requirements.size;
	allocation.memoryTypeIndex = memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	result = vkAllocateMemory(vulkan.device, &allocation, NULL, &buffer->memory);
	need(result == VK_SUCCESS, "a buffer's memory");
	result = vkBindBufferMemory(vulkan.device, buffer->buffer, buffer->memory, 0U);
	need(result == VK_SUCCESS, "a buffer's binding");
	result = vkMapMemory(vulkan.device, buffer->memory, 0U, VK_WHOLE_SIZE, 0U, &buffer->bytes);
	need(result == VK_SUCCESS, "a buffer's mapping");
}

/* Makes an image of the test's format and its view. */
static void
image_create(
	struct test_image *image,
	uint32_t width,
	uint32_t height,
	VkImageUsageFlags usage)
{
	VkImageCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocation;
	VkImageViewCreateInfo view;
	VkResult result;

	/* The image. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = VK_FORMAT_R8G8B8A8_UNORM;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1U;
	info.mipLevels = 1U;
	info.arrayLayers = 1U;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	result = vkCreateImage(vulkan.device, &info, NULL, &image->image);
	need(result == VK_SUCCESS, "an image");

	/* Its memory. */
	vkGetImageMemoryRequirements(vulkan.device, image->image, &requirements);
	memset(&allocation, 0, sizeof(allocation));
	allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocation.allocationSize = requirements.size;
	allocation.memoryTypeIndex = memory_type(requirements.memoryTypeBits, 0U);
	result = vkAllocateMemory(vulkan.device, &allocation, NULL, &image->memory);
	need(result == VK_SUCCESS, "an image's memory");
	result = vkBindImageMemory(vulkan.device, image->image, image->memory, 0U);
	need(result == VK_SUCCESS, "an image's binding");

	/* Its view. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_R8G8B8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(vulkan.device, &view, NULL, &image->view);
	need(result == VK_SUCCESS, "an image's view");
}

/* Fills a sampled image with a smooth picture of its own; see_through gives it an alpha, its colours premultiplied. */
static void
image_fill(
	struct test_image *image,
	unsigned seed,
	int see_through)
{
	static uint8_t texels[TEST_SIDE * TEST_SIDE * 4U];
	uint8_t *texel;
	double alpha;
	double value;
	unsigned x;
	unsigned y;
	unsigned channel;

	/* The texels: waves across and down, one phase for each channel. */
	for (y = 0U; y < TEST_SIDE; y++) {
		for (x = 0U; x < TEST_SIDE; x++) {
			texel = texels + ((size_t)y * TEST_SIDE + x) * 4U;
			alpha = 1.0;
			if (see_through)
				alpha = 0.5 + 0.4 * sin(0.13 * x + 0.21 * y);
			for (channel = 0U; channel < 3U; channel++) {
				value = 0.5 + 0.45 * sin(0.11 * (seed + 1U) * x + 0.17 * y + 2.1 * channel + seed);
				texel[channel] = (uint8_t)(value * alpha * 255.0 + 0.5);
			}
			texel[3] = (uint8_t)(alpha * 255.0 + 0.5);
		}
	}

	/* Into the image, which is then sampled. */
	image_upload(image, TEST_SIDE, TEST_SIDE, texels);
}

/* Copies texels (four bytes each, premultiplied) into a sampled image of a size; it may be done again. */
static void
image_upload(
	struct test_image *image,
	uint32_t width,
	uint32_t height,
	const uint8_t *texels)
{
	struct test_buffer staging;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy copy;

	/* The texels where the device copies them from. */
	buffer_create(&staging, (VkDeviceSize)width * height * 4U, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
	memcpy(staging.bytes, texels, (size_t)width * height * 4U);

	/* Copied into the image, which is then sampled. */
	command_begin();
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(vulkan.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(vulkan.command, staging.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	vkCmdPipelineBarrier(vulkan.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	command_submit();
}

/* Makes the descriptor set a shape samples an image by. */
static void
image_set(
	struct test_image *image)
{
	VkDescriptorSetAllocateInfo allocation;
	VkDescriptorImageInfo info;
	VkWriteDescriptorSet write;
	VkResult result;

	/* The set. */
	memset(&allocation, 0, sizeof(allocation));
	allocation.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocation.descriptorPool = vulkan.sets;
	allocation.descriptorSetCount = 1U;
	allocation.pSetLayouts = &vulkan.set_layout;
	result = vkAllocateDescriptorSets(vulkan.device, &allocation, &image->set);
	need(result == VK_SUCCESS, "a descriptor set");

	/* The image in it. */
	memset(&info, 0, sizeof(info));
	info.sampler = vulkan.sampler;
	info.imageView = image->view;
	info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = image->set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &info;
	vkUpdateDescriptorSets(vulkan.device, 1U, &write, 0U, NULL);
}

/* Opens the first device with a queue that draws, and the command buffer. */
static void
open_device(void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo buffer;
	VkPhysicalDeviceProperties properties;
	VkQueueFamilyProperties families[16];
	uint32_t count;
	float priority;
	VkResult result;

	/* The instance and its first device. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	result = vkCreateInstance(&instance, NULL, &vulkan.instance);
	need(result == VK_SUCCESS, "a Vulkan instance");
	count = 1U;
	result = vkEnumeratePhysicalDevices(vulkan.instance, &count, &vulkan.physical);
	need((result == VK_SUCCESS || result == VK_INCOMPLETE) && count == 1U, "a Vulkan device");
	vkGetPhysicalDeviceProperties(vulkan.physical, &properties);
	printf("device: %s\n", properties.deviceName);

	/* Its first family of queues that draw. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(vulkan.physical, &count, families);
	while (vulkan.family < count && (families[vulkan.family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U)
		vulkan.family++;
	need(vulkan.family < count, "a queue that draws");

	/* The device and the queue. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = vulkan.family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	result = vkCreateDevice(vulkan.physical, &device, NULL, &vulkan.device);
	need(result == VK_SUCCESS, "a device");
	vkGetDeviceQueue(vulkan.device, vulkan.family, 0U, &vulkan.queue);
	compose.device = vulkan.device;

	/* The one command buffer, recorded again for each use. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = vulkan.family;
	result = vkCreateCommandPool(vulkan.device, &pool, NULL, &vulkan.commands);
	need(result == VK_SUCCESS, "a command pool");
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	buffer.commandPool = vulkan.commands;
	buffer.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	buffer.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(vulkan.device, &buffer, &vulkan.command);
	need(result == VK_SUCCESS, "a command buffer");
}

/* Makes the target and its pass, the pictures and their sets, and the buffers. */
static void
open_pass(void)
{
	static const float corners[] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f };
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkFramebufferCreateInfo framebuffer;
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	VkSamplerCreateInfo sampler;
	VkResult result;

	/* The pass: cleared, drawn, and left to be copied out. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = 0U;
	dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	result = vkCreateRenderPass(vulkan.device, &pass, NULL, &compose.pass);
	need(result == VK_SUCCESS, "a render pass");

	/* The target. */
	image_create(&vulkan.target, TEST_WIDTH, TEST_HEIGHT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = compose.pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &vulkan.target.view;
	framebuffer.width = TEST_WIDTH;
	framebuffer.height = TEST_HEIGHT;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(vulkan.device, &framebuffer, NULL, &vulkan.framebuffer);
	need(result == VK_SUCCESS, "a framebuffer");

	/* The sampler and the sets' layout and pool. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_LINEAR;
	sampler.minFilter = VK_FILTER_LINEAR;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	result = vkCreateSampler(vulkan.device, &sampler, NULL, &vulkan.sampler);
	need(result == VK_SUCCESS, "a sampler");
	memset(&binding, 0, sizeof(binding));
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 1U;
	set_layout.pBindings = &binding;
	result = vkCreateDescriptorSetLayout(vulkan.device, &set_layout, NULL, &vulkan.set_layout);
	need(result == VK_SUCCESS, "a set layout");
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = 2U;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 2U;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(vulkan.device, &pool, NULL, &vulkan.sets);
	need(result == VK_SUCCESS, "a descriptor pool");

	/* The picture under the shapes, and the one they show. */
	image_create(&vulkan.ground, TEST_SIDE, TEST_SIDE, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	image_fill(&vulkan.ground, 0U, 0);
	image_set(&vulkan.ground);
	image_create(&vulkan.picture, TEST_SIDE, TEST_SIDE, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	image_fill(&vulkan.picture, 1U, 1);
	image_set(&vulkan.picture);

	/* The quad's two triangles, and the pixels read. */
	buffer_create(&vulkan.corners, sizeof(corners), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	memcpy(vulkan.corners.bytes, corners, sizeof(corners));
	buffer_create(&vulkan.readback, (VkDeviceSize)TEST_WIDTH * TEST_HEIGHT * 4U, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
}

/* Makes the panel's pipelines from the compositor's shaders, each blended as the compositor blends it. */
static void
open_pipelines(void)
{
	VkPushConstantRange range;
	VkPipelineLayoutCreateInfo layout;
	VkResult result;
	unsigned index;

	/* The layout. */
	range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	range.offset = 0U;
	range.size = KWL_PANEL_CONSTANTS * sizeof(float);
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &vulkan.set_layout;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &range;
	result = vkCreatePipelineLayout(vulkan.device, &layout, NULL, &compose.panel_layout);
	need(result == VK_SUCCESS, "a pipeline layout");

	/* The whole shapes', then the insides', blended and written as they are. */
	compose.panel_pipeline = pipeline_create(kwl_panel_frag, sizeof(kwl_panel_frag), 1);
	for (index = 0U; index < KWL_PANEL_MODES; index++)
		compose.panel_pipelines[index] = pipeline_create(kwl_panel_variants[index].words, kwl_panel_variants[index].bytes, 1);
	for (index = 0U; index < KWL_PANEL_INSIDES; index++) {
		compose.panel_inside_pipelines[index] = pipeline_create(kwl_panel_inside_variants[index].words, kwl_panel_inside_variants[index].bytes, 1);
		compose.panel_opaque_pipelines[index] = pipeline_create(kwl_panel_opaque_variants[index].words, kwl_panel_opaque_variants[index].bytes, 0);
	}
}

/* Makes one pipeline of the panel: blended premultiplied source over, or written as it is. */
static VkPipeline
pipeline_create(
	const uint32_t *words,
	size_t bytes,
	int blended)
{
	static const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkShaderModuleCreateInfo module;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription attribute;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo samples;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkGraphicsPipelineCreateInfo info;
	VkPipeline pipeline;
	VkResult result;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].pName = "main";
	memset(&module, 0, sizeof(module));
	module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module.codeSize = sizeof(kwl_panel_vert);
	module.pCode = kwl_panel_vert;
	result = vkCreateShaderModule(vulkan.device, &module, NULL, &stages[0].module);
	need(result == VK_SUCCESS, "the vertex shader");
	module.codeSize = bytes;
	module.pCode = words;
	result = vkCreateShaderModule(vulkan.device, &module, NULL, &stages[1].module);
	need(result == VK_SUCCESS, "a fragment shader");

	/* The corners, as a list of triangles. */
	memset(&binding, 0, sizeof(binding));
	binding.stride = 2U * sizeof(float);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	memset(&attribute, 0, sizeof(attribute));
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

	/* The viewport and the scissor come from the list. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 2U;
	dynamic.pDynamicStates = states;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	memset(&samples, 0, sizeof(samples));
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* The blend. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if (blended) {
		attachment.blendEnable = VK_TRUE;
		attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
		attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	}
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &attachment;

	/* The pipeline. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.stageCount = 2U;
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &samples;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = compose.panel_layout;
	info.renderPass = compose.pass;
	result = vkCreateGraphicsPipelines(vulkan.device, VK_NULL_HANDLE, 1U, &info, NULL, &pipeline);
	need(result == VK_SUCCESS, "a pipeline");
	return pipeline;
}

/* Begins the command buffer again. */
static void
command_begin(void)
{
	VkCommandBufferBeginInfo begin;
	VkResult result;

	/* One use each time. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(vulkan.command, &begin);
	need(result == VK_SUCCESS, "a command buffer's beginning");
}

/* Ends the command buffer, submits it and waits for it. */
static void
command_submit(void)
{
	VkSubmitInfo submit;
	VkResult result;

	/* Done when the queue is idle. */
	result = vkEndCommandBuffer(vulkan.command);
	need(result == VK_SUCCESS, "a command buffer's end");
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &vulkan.command;
	result = vkQueueSubmit(vulkan.queue, 1U, &submit, VK_NULL_HANDLE);
	need(result == VK_SUCCESS, "a submission");
	result = vkQueueWaitIdle(vulkan.queue);
	need(result == VK_SUCCESS, "the queue's end");
}
