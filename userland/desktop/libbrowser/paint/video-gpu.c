/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The videos of the GPU renderer drawn from the planes of their pictures
 * (video-gpu.h).
 *
 * Each layer's textures are two linear host-written images, R8 for luma and
 * R8G8 for chroma, in one memory: one allocation a picture, which a Raspberry
 * Pi needs contiguous and counts.  The pipelines read the target's size, the
 * quad and the colour matrix from push constants and the unit square's
 * corners from the renderer's vertex buffer, and blend as the items' pipeline
 * does.  The rounded one is made only for the first video a rounded clip
 * cuts.  A failure for want of memory is tried again after a second; any
 * other turns the planes off for this renderer (or only for rounded videos),
 * and the video is then drawn as an image.
 */

#include "paint/video-gpu.h"
#include "paint/diagnose.h"
#include "paint/layer.h"
#include "paint/texture.h"
#include "paint/video-shaders.h"

#include "base/stats.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the push constants: seven vectors of four floats (shaders/video/). */
#define VIDEO_PUSH_FLOATS		28U
#define VIDEO_PUSH_BYTES		(VIDEO_PUSH_FLOATS * 4U)

/* How long after a failure for want of memory the next try waits, in microseconds. */
#define VIDEO_RETRY_US			1000000

/*
 * The GPUs the planes are drawn by: the ones seen on hardware (Intel, NVIDIA,
 * AMD and the Raspberry Pi's Broadcom), and the tests' CPU device.
 */
#define VIDEO_VENDOR_INTEL		0x8086U
#define VIDEO_VENDOR_NVIDIA		0x10deU
#define VIDEO_VENDOR_AMD		0x1002U
#define VIDEO_VENDOR_BROADCOM		0x14e4U

/* The formats of the two planes: luma and chroma pairs. */
static const VkFormat video_formats[2] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM };

static int video_take(struct paint_gpu *gpu, uint32_t layer, const struct paint_video_planes *planes, int round, size_t *entry);
static struct paint_videos *video_videos(struct paint_gpu *gpu);
static int video_ready(struct paint_gpu *gpu, struct paint_videos *videos, int round);
static int video_fits(const struct paint_videos *videos, const struct paint_video_planes *planes);
static int video_place(struct paint_gpu *gpu, struct paint_videos *videos, uint32_t layer, size_t *index);
static int video_make(struct paint_gpu *gpu, struct paint_videos *videos, struct paint_gpu_video *video, uint32_t width, uint32_t height);
static int video_open(struct paint_gpu *gpu, struct paint_videos *videos);
static int video_able(struct paint_gpu *gpu, uint32_t *edge);
static VkResult video_objects(struct paint_gpu *gpu, struct paint_videos *videos);
static void video_unmake(struct paint_gpu *gpu, struct paint_videos *videos);
static int video_pipeline(struct paint_gpu *gpu, struct paint_videos *videos, int round);
static VkResult video_pipeline_make(struct paint_gpu *gpu, struct paint_videos *videos, int round, VkPipeline *pipeline);
static VkResult video_create(struct paint_gpu *gpu, struct paint_videos *videos, struct paint_gpu_video *video, uint32_t width, uint32_t height);
static VkResult video_images(struct paint_gpu *gpu, struct paint_gpu_video *video, uint32_t width, uint32_t height);
static VkResult video_bind_set(struct paint_gpu *gpu, struct paint_videos *videos, struct paint_gpu_video *video);
static void video_destroy(struct paint_gpu *gpu, struct paint_videos *videos, struct paint_gpu_video *video);
static void video_room(struct paint_gpu *gpu, struct paint_videos *videos);
static void video_copy(struct paint_gpu_video *video, const struct paint_video_planes *planes);
static void video_matrix(struct paint_gpu_video *video, int colour, int full_range);
static int video_lasting(VkResult error);
static void video_disable(struct paint_videos *videos);
static void video_refused(void);

/*
 * Empties the frame's quads: a staging starts over.
 */
void
video_gpu_stage_begin(
	struct paint_gpu *gpu)
{
	/* No video was met yet. */
	if (gpu->videos == NULL)
		return;

	wb_vector_clear(&gpu->videos->quads);
}

/*
 * Takes the textures of a video layer for the frame, with the layer's picture
 * in them: 1 and *entry, or 0 when the picture is to be drawn as an image (the
 * device cannot, memory ran short, the picture is larger than a texture may
 * be, or the table is full).  round says a rounded clip cuts the video.  What
 * fails here is not the renderer's failure: the name of its last Vulkan call
 * is kept.
 */
int
video_gpu_take(
	struct paint_gpu *gpu,
	uint32_t layer,
	const struct paint_video_planes *planes,
	int round,
	size_t *entry)
{
	const char *operation;
	int taken;

	/* Keeps the renderer's last operation over whatever the videos call. */
	operation = gpu->operation;
	taken = video_take(gpu, layer, planes, round, entry);
	gpu->operation = operation;

	/* Succeeded: whether the planes draw the video. */
	return taken;
}

/*
 * Adds a video to the frame's quads and gives its number: 0, or ENOMEM.
 */
int
video_gpu_quad(
	struct paint_gpu *gpu,
	const struct paint_video_quad *quad,
	size_t *index)
{
	int error;

	/* Only a taken video has a quad, so there is a table to hold it. */
	*index = 0U;
	if (gpu->videos == NULL)
		return 0;

	/* The quad joins the frame's. */
	error = wb_vector_push(&gpu->videos->quads, quad);
	if (error != 0)
		return error;
	*index = gpu->videos->quads.count - 1U;

	/* Succeeded: the quad is kept. */
	return 0;
}

/*
 * Reports the number of the picture a quad's textures hold (0: no such quad).
 */
uint64_t
video_gpu_serial(
	const struct paint_gpu *gpu,
	size_t quad)
{
	const struct paint_video_quad *kept;

	/* No video, no quad. */
	if (gpu->videos == NULL || quad >= gpu->videos->quads.count)
		return 0U;

	/* The number of its entry's picture. */
	kept = wb_vector_at(&gpu->videos->quads, quad);

	/* Succeeded: the number. */
	return gpu->videos->table[kept->entry].serial;
}

/*
 * Starts the next frame's staging, after the last frame's fence: the
 * textures of layers nobody drew for a while, nor in the last
 * TEXTURE_IDLE_FRAMES frames, go.
 */
void
video_gpu_frame_begin(
	struct paint_gpu *gpu)
{
	struct paint_videos *videos;
	struct paint_gpu_video *video;
	int64_t now;
	size_t index;

	/* No video was met yet. */
	videos = gpu->videos;
	if (videos == NULL)
		return;

	/* Each layer's textures. */
	now = wb_stats_now_us();
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++) {
		video = &videos->table[index];

		/* Kept: an empty place, or a layer the last frames drew. */
		if (!video->live || video->used + TEXTURE_IDLE_FRAMES >= gpu->frame)
			continue;

		/* And one drawn not long ago. */
		if (now - video->stamp > TEXTURE_IDLE_US)
			video_destroy(gpu, videos, video);
	}
}

/*
 * Collects the images still in the layout they were made in, at most room of
 * them and both of a layer or neither, and returns how many.
 */
size_t
video_gpu_fresh(
	const struct paint_gpu *gpu,
	VkImage *images,
	size_t room)
{
	const struct paint_gpu_video *video;
	size_t count;
	size_t index;

	/* No video was met yet. */
	if (gpu->videos == NULL)
		return 0;

	/* The two images of each new layer. */
	count = 0;
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++) {
		video = &gpu->videos->table[index];
		if (!video->live || !video->fresh)
			continue;
		if (room - count < 2U)
			break;
		images[count] = video->images[0];
		images[count + 1U] = video->images[1];
		count += 2U;
	}

	/* Succeeded: how many were listed. */
	return count;
}

/*
 * Tells that the images video_gpu_fresh listed left their first layout.
 */
void
video_gpu_settled(
	struct paint_gpu *gpu)
{
	size_t index;

	/* No video was met yet. */
	if (gpu->videos == NULL)
		return;

	/* Each layer's images. */
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++)
		gpu->videos->table[index].fresh = 0;
}

/*
 * Records the barrier that makes the host's writes of new pictures visible to
 * the fragment shader.
 */
void
video_gpu_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	VkImageMemoryBarrier barriers[2U * PAINT_GPU_VIDEOS_MAX];
	struct paint_gpu_video *video;
	uint32_t pending;
	size_t index;
	size_t plane;

	/* No video was met yet. */
	if (gpu->videos == NULL)
		return;

	/* A barrier for each plane written since the last frame. */
	pending = 0U;
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++) {
		video = &gpu->videos->table[index];
		if (!video->live || !video->written)
			continue;
		for (plane = 0; plane < 2U; plane++) {
			memset(&barriers[pending], 0, sizeof(barriers[pending]));
			barriers[pending].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barriers[pending].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
			barriers[pending].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barriers[pending].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			barriers[pending].newLayout = VK_IMAGE_LAYOUT_GENERAL;
			barriers[pending].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[pending].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[pending].image = video->images[plane];
			barriers[pending].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barriers[pending].subresourceRange.levelCount = 1U;
			barriers[pending].subresourceRange.layerCount = 1U;
			pending++;
		}
		video->written = 0;
	}

	/* All of them in one call. */
	if (pending != 0U)
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, pending, barriers);
}

/*
 * Records the drawing of one quad into a pass of the renderer's, in a target
 * of extent: the caller binds its own pipeline again after.
 */
void
video_gpu_draw(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t quad,
	VkExtent2D extent)
{
	const struct paint_video_quad *kept;
	const struct paint_gpu_video *video;
	struct paint_videos *videos;
	VkDeviceSize offset;
	float push[VIDEO_PUSH_FLOATS];

	/* No such quad. */
	videos = gpu->videos;
	if (videos == NULL || quad >= videos->quads.count)
		return;

	/* Its layer's textures and the pipeline for it, which taking it made. */
	kept = wb_vector_at(&videos->quads, quad);
	video = &videos->table[kept->entry];
	if (!video->live || videos->pipelines[kept->round] == VK_NULL_HANDLE)
		return;

	/* The target's size and the luma plane's. */
	memset(push, 0, sizeof(push));
	push[0] = (float)extent.width;
	push[1] = (float)extent.height;
	push[2] = (float)video->width;
	push[3] = (float)video->height;

	/* Where the video is, where its texels are and the rounded clip. */
	memcpy(&push[4], kept->rect, sizeof(kept->rect));
	memcpy(&push[8], kept->source, sizeof(kept->source));
	memcpy(&push[12], kept->clip, sizeof(kept->clip));
	memcpy(&push[16], kept->radius, sizeof(kept->radius));

	/* The luma's scale and offset with the opacity, then the chroma coefficients. */
	push[20] = video->luma[0];
	push[21] = video->luma[1];
	push[22] = kept->opacity;
	memcpy(&push[24], video->chroma, sizeof(video->chroma));

	/* Whether the picture's rows are read down the target's columns (the luma row's spare value). */
	if (kept->swapped)
		push[23] = 1.0f;

	/* Draws the unit square's six corners, which the shader places. */
	offset = 0U;
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, videos->pipelines[kept->round]);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, videos->layout, 0U, 1U, &video->set, 0U, NULL);
	vkCmdBindVertexBuffers(commands, 0U, 1U, &gpu->instances, &offset);
	vkCmdPushConstants(commands, videos->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, VIDEO_PUSH_BYTES, push);
	vkCmdDraw(commands, GPU_CORNERS, 1U, 0U, 0U);
	paint_diagnose_draw(gpu, 1);
}

/*
 * Destroys every object the videos made, while the textures' table is still
 * there; the device is idle.
 */
void
video_gpu_close(
	struct paint_gpu *gpu)
{
	struct paint_videos *videos;
	size_t index;

	/* No video was met. */
	videos = gpu->videos;
	if (videos == NULL)
		return;

	/* The layers' textures. */
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++)
		video_destroy(gpu, videos, &videos->table[index]);

	/* The pipelines, then what they were made with. */
	for (index = 0; index < 2U; index++) {
		if (videos->pipelines[index] != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, videos->pipelines[index], NULL);
	}
	video_unmake(gpu, videos);

	/* The host's table. */
	wb_vector_release(&videos->quads);
	free(videos);
	gpu->videos = NULL;
}

/* Takes a layer's textures for the frame with its picture in them (video_gpu_take without keeping the renderer's operation). */
static int
video_take(
	struct paint_gpu *gpu,
	uint32_t layer,
	const struct paint_video_planes *planes,
	int round,
	size_t *entry)
{
	struct paint_videos *videos;
	struct paint_gpu_video *video;
	size_t index;
	int ready;
	int fits;
	int placed;
	int made;

	/* The videos' table, and the objects and pipeline this video needs. */
	videos = video_videos(gpu);
	if (videos == NULL)
		return 0;
	ready = video_ready(gpu, videos, round);
	if (!ready)
		return 0;

	/* A picture a texture can hold. */
	fits = video_fits(videos, planes);
	if (!fits) {
		video_refused();
		return 0;
	}

	/* The layer's place, if it has one. */
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++) {
		if (videos->table[index].layer == layer)
			break;
	}

	/* The picture it holds already is drawn again, in a frame staged again too. */
	if (index < PAINT_GPU_VIDEOS_MAX) {
		video = &videos->table[index];
		if (video->live && video->serial == planes->serial) {
			video->used = gpu->frame;
			video->stamp = wb_stats_now_us();
			*entry = index;
			return 1;
		}

		/* A layer the frame drew with another picture keeps it: what the frame reads is not written. */
		if (video->live && video->used == gpu->frame) {
			video_refused();
			return 0;
		}

		/* Another size: the old textures go before the new ones are made, so both are never held. */
		if (video->live && (video->width != planes->width || video->height != planes->height)) {
			video_destroy(gpu, videos, video);
			video->layer = layer;
		}
	} else {
		placed = video_place(gpu, videos, layer, &index);
		if (!placed) {
			video_refused();
			return 0;
		}
		video = &videos->table[index];
	}

	/* Makes the textures the layer lacks. */
	if (!video->live) {
		made = video_make(gpu, videos, video, planes->width, planes->height);
		if (!made) {
			video_refused();
			return 0;
		}
	}

	/* The new picture, its colours and the frame it is drawn in. */
	video_copy(video, planes);
	video_matrix(video, planes->colour, planes->full_range);
	video->serial = planes->serial;
	video->used = gpu->frame;
	video->stamp = wb_stats_now_us();
	video->written = 1;
	wb_stats_add(WB_STAT_GPU_VIDEO_PICTURES_COUNT, 1);
	*entry = index;

	/* Succeeded: the planes draw the video. */
	return 1;
}

/* Gives the renderer's videos, made at the first video (NULL: out of memory, tried again at the next). */
static struct paint_videos *
video_videos(
	struct paint_gpu *gpu)
{
	struct paint_videos *videos;

	/* Made already. */
	if (gpu->videos != NULL)
		return gpu->videos;

	/* The table and the frame's quads. */
	videos = calloc(1U, sizeof(*videos));
	if (videos == NULL)
		return NULL;
	wb_vector_init(&videos->quads, sizeof(struct paint_video_quad));
	gpu->videos = videos;

	/* Succeeded: the videos of this renderer. */
	return videos;
}

/* Reports whether a video, cut by a rounded clip or not, can be drawn now, making what it lacks. */
static int
video_ready(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	int round)
{
	int64_t now;
	int opened;
	int made;

	/* Turned off for this renderer, for good. */
	if (videos->disabled)
		return 0;
	if (round && videos->round_broken)
		return 0;

	/* Waiting after a failure for want of memory. */
	now = wb_stats_now_us();
	if (now < videos->retry_us)
		return 0;

	/* The objects the layers share. */
	if (!videos->open) {
		opened = video_open(gpu, videos);
		if (!opened)
			return 0;
	}

	/* The pipeline without a rounded clip, which every video needs first. */
	if (videos->pipelines[0] == VK_NULL_HANDLE) {
		made = video_pipeline(gpu, videos, 0);
		if (!made)
			return 0;
	}

	/* And the rounded one for a video a rounded clip cuts. */
	if (round && videos->pipelines[1] == VK_NULL_HANDLE) {
		made = video_pipeline(gpu, videos, 1);
		if (!made)
			return 0;
	}

	/* Succeeded: the video can be drawn. */
	return 1;
}

/* Reports whether textures can hold a picture: a size within the device's, and rows at least as long as its chroma pairs. */
static int
video_fits(
	const struct paint_videos *videos,
	const struct paint_video_planes *planes)
{
	size_t row;

	/* A picture of some size. */
	if (planes->width == 0U || planes->height == 0U)
		return 0;

	/* Within the textures' largest side. */
	if (planes->width > videos->edge || planes->height > videos->edge)
		return 0;

	/* A chroma row of an odd width holds one byte more than the luma's. */
	row = (size_t)planes->width + (planes->width & 1U);
	if (planes->pitch < row)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Gives a layer a place: an empty one, one whose textures are gone, or the
 * one used longest ago that the frame has not drawn (its textures go).  0 when
 * the frame draws them all.
 */
static int
video_place(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	uint32_t layer,
	size_t *index)
{
	struct paint_gpu_video *video;
	size_t found;
	size_t at;

	/* An empty place. */
	found = PAINT_GPU_VIDEOS_MAX;
	for (at = 0; at < PAINT_GPU_VIDEOS_MAX; at++) {
		if (videos->table[at].layer == 0U) {
			found = at;
			break;
		}
	}

	/* Or one that holds no textures. */
	for (at = 0; found == PAINT_GPU_VIDEOS_MAX && at < PAINT_GPU_VIDEOS_MAX; at++) {
		if (!videos->table[at].live)
			found = at;
	}

	/* Or the layer drawn longest ago, but not one this frame draws. */
	if (found == PAINT_GPU_VIDEOS_MAX) {
		for (at = 0; at < PAINT_GPU_VIDEOS_MAX; at++) {
			video = &videos->table[at];
			if (video->used >= gpu->frame)
				continue;
			if (found == PAINT_GPU_VIDEOS_MAX || video->used < videos->table[found].used)
				found = at;
		}
		if (found == PAINT_GPU_VIDEOS_MAX)
			return 0;
	}

	/* The place is the layer's now, empty. */
	video = &videos->table[found];
	video_destroy(gpu, videos, video);
	video->layer = layer;
	*index = found;

	/* Succeeded: the layer has a place. */
	return 1;
}

/*
 * Makes a layer's textures: when memory runs short, room is made by giving up
 * idle textures and it is tried once more, and after that the layer waits a
 * second.  A layer that ran short again after that makes no room until it has
 * its textures, so that a machine short of memory does not lose the images'
 * textures every second.
 */
static int
video_make(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	struct paint_gpu_video *video,
	uint32_t width,
	uint32_t height)
{
	uint32_t layer;
	int64_t now;
	int lasting;
	int starved;
	VkResult error;

	/* Waiting after a failure. */
	now = wb_stats_now_us();
	if (now < video->retry_us)
		return 0;

	/* The first try. */
	layer = video->layer;
	starved = video->starved;
	error = video_create(gpu, videos, video, width, height);
	if (error == VK_SUCCESS) {
		video->starved = 0;
		return 1;
	}

	/* What was made goes; short of memory for the first time, idle textures give up theirs and it is tried again. */
	lasting = video_lasting(error);
	video_destroy(gpu, videos, video);
	video->layer = layer;
	if (!lasting && !starved) {
		video_room(gpu, videos);
		error = video_create(gpu, videos, video, width, height);
		if (error == VK_SUCCESS)
			return 1;
		lasting = video_lasting(error);
		video_destroy(gpu, videos, video);
		video->layer = layer;
	}

	/* Not now: the layer is drawn as an image, and tried again after a second. */
	video->starved = !lasting;
	video->retry_us = now + VIDEO_RETRY_US;

	/* The textures are not made. */
	return 0;
}

/* Makes the objects the layers share, once: the device checked first; 0 when the planes cannot be drawn (now or ever). */
static int
video_open(
	struct paint_gpu *gpu,
	struct paint_videos *videos)
{
	int able;
	int lasting;
	VkResult error;

	/* A device without what the textures need draws videos as images for good. */
	able = video_able(gpu, &videos->edge);
	if (!able) {
		video_disable(videos);
		return 0;
	}

	/* The sampler, the set layout, the pool and the pipeline layout. */
	error = video_objects(gpu, videos);
	if (error != VK_SUCCESS) {
		video_unmake(gpu, videos);
		lasting = video_lasting(error);
		if (lasting)
			video_disable(videos);
		else
			videos->retry_us = wb_stats_now_us() + VIDEO_RETRY_US;
		return 0;
	}

	/* This renderer draws the planes. */
	videos->open = 1;
	wb_stats_set(WB_STAT_GPU_VIDEO_DISABLED, 0);

	/* Succeeded: the shared objects are made. */
	return 1;
}

/*
 * Reports whether the device draws the planes: a GPU seen to do it, push
 * constants large enough, and linear images of both formats it samples with a
 * linear filter.  Gives the largest side a picture may have.
 */
static int
video_able(
	struct paint_gpu *gpu,
	uint32_t *edge)
{
	VkPhysicalDeviceProperties device;
	VkFormatProperties format;
	VkImageFormatProperties image;
	VkFormatFeatureFlags wanted;
	size_t plane;
	int known;
	VkResult error;

	/* A GPU the planes were seen to work on. */
	vkGetPhysicalDeviceProperties(gpu->physical, &device);
	known = 0;
	if (device.vendorID == VIDEO_VENDOR_INTEL || device.vendorID == VIDEO_VENDOR_NVIDIA)
		known = 1;
	else if (device.vendorID == VIDEO_VENDOR_AMD || device.vendorID == VIDEO_VENDOR_BROADCOM)
		known = 1;
	else if (device.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
		known = 1;
	if (!known)
		return 0;

	/* The push constants the shaders read. */
	if (device.limits.maxPushConstantsSize < VIDEO_PUSH_BYTES)
		return 0;

	/* Both planes' formats, in linear images sampled with a linear filter. */
	wanted = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	*edge = PAINT_GPU_TEXTURE_EDGE;
	for (plane = 0; plane < 2U; plane++) {
		vkGetPhysicalDeviceFormatProperties(gpu->physical, video_formats[plane], &format);
		if ((format.linearTilingFeatures & wanted) != wanted)
			return 0;
		error = vkGetPhysicalDeviceImageFormatProperties(gpu->physical, video_formats[plane], VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, &image);
		if (error != VK_SUCCESS)
			return 0;
		if (image.maxExtent.width < *edge)
			*edge = image.maxExtent.width;
		if (image.maxExtent.height < *edge)
			*edge = image.maxExtent.height;
	}

	/* Succeeded: the device draws the planes. */
	return 1;
}

/* Makes the sampler, the set layout (luma and chroma), the descriptor pool and the pipeline layout; what failed is left unmade. */
static VkResult
video_objects(
	struct paint_gpu *gpu,
	struct paint_videos *videos)
{
	VkSamplerCreateInfo sampler;
	VkDescriptorSetLayoutBinding bindings[2];
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkDescriptorPoolSize size;
	VkDescriptorPoolCreateInfo pool;
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	uint32_t binding;
	VkResult error;

	/* A sampler that mixes the four texels around a place, held within the image. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_LINEAR;
	sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	gpu->operation = "vkCreateSampler";
	error = vkCreateSampler(gpu->device, &sampler, NULL, &videos->sampler);
	if (error != VK_SUCCESS) {
		videos->sampler = VK_NULL_HANDLE;
		return error;
	}

	/* The set: the luma plane at binding 0, the chroma plane at 1. */
	memset(bindings, 0, sizeof(bindings));
	for (binding = 0U; binding < 2U; binding++) {
		bindings[binding].binding = binding;
		bindings[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		bindings[binding].descriptorCount = 1U;
		bindings[binding].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 2U;
	set_layout.pBindings = bindings;
	gpu->operation = "vkCreateDescriptorSetLayout";
	error = vkCreateDescriptorSetLayout(gpu->device, &set_layout, NULL, &videos->set_layout);
	if (error != VK_SUCCESS) {
		videos->set_layout = VK_NULL_HANDLE;
		return error;
	}

	/* A pool with a set for every layer, given back one by one. */
	size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	size.descriptorCount = 2U * PAINT_GPU_VIDEOS_MAX;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets = PAINT_GPU_VIDEOS_MAX;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &size;
	gpu->operation = "vkCreateDescriptorPool";
	error = vkCreateDescriptorPool(gpu->device, &pool, NULL, &videos->pool);
	if (error != VK_SUCCESS) {
		videos->pool = VK_NULL_HANDLE;
		return error;
	}

	/* The pipelines' layout: the set and the push constants both stages read. */
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.offset = 0U;
	push.size = VIDEO_PUSH_BYTES;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &videos->set_layout;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &push;
	gpu->operation = "vkCreatePipelineLayout";
	error = vkCreatePipelineLayout(gpu->device, &layout, NULL, &videos->layout);
	if (error != VK_SUCCESS) {
		videos->layout = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: what the layers share. */
	return VK_SUCCESS;
}

/* Destroys the objects the layers share (not the pipelines or the textures), and marks them unmade. */
static void
video_unmake(
	struct paint_gpu *gpu,
	struct paint_videos *videos)
{
	/* The layout before the set layout it names, and the pool its sets came from. */
	if (videos->layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(gpu->device, videos->layout, NULL);
	if (videos->pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(gpu->device, videos->pool, NULL);
	if (videos->set_layout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(gpu->device, videos->set_layout, NULL);
	if (videos->sampler != VK_NULL_HANDLE)
		vkDestroySampler(gpu->device, videos->sampler, NULL);

	/* None of them is there now. */
	videos->layout = VK_NULL_HANDLE;
	videos->pool = VK_NULL_HANDLE;
	videos->set_layout = VK_NULL_HANDLE;
	videos->sampler = VK_NULL_HANDLE;
	videos->open = 0;
}

/* Makes the pipeline without (round 0) or with a rounded clip, counting it and its time; 0 when it cannot be (now or ever). */
static int
video_pipeline(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	int round)
{
	int64_t started;
	int lasting;
	VkResult error;

	/* Makes it, and counts the time whether it was made or not. */
	started = wb_stats_now_us();
	error = video_pipeline_make(gpu, videos, round, &videos->pipelines[round]);
	wb_stats_add(WB_STAT_GPU_PIPELINE_US, wb_stats_now_us() - started);
	if (error == VK_SUCCESS) {
		wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
		return 1;
	}

	/* For want of memory it is tried again later; otherwise what needs it is drawn as images for good. */
	lasting = video_lasting(error);
	if (!lasting)
		videos->retry_us = wb_stats_now_us() + VIDEO_RETRY_US;
	else if (round)
		videos->round_broken = 1;
	else
		video_disable(videos);

	/* No pipeline. */
	return 0;
}

/*
 * Makes one video pipeline: the unit square's corner per vertex, the video
 * shaders, and the blend of the items' pipeline (premultiplied over the
 * target), in the renderer's pass (and so in every pass that agrees with it).
 */
static VkResult
video_pipeline_make(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	int round,
	VkPipeline *pipeline)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	const uint32_t *fragment_code;
	size_t fragment_size;
	VkShaderModule vertex;
	VkShaderModule fragment;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription binding;
	VkVertexInputAttributeDescription corner;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic_state;
	VkGraphicsPipelineCreateInfo create;
	VkResult error;

	/* No pipeline until one is made. */
	*pipeline = VK_NULL_HANDLE;
	fragment_code = paint_video_frag;
	fragment_size = sizeof(paint_video_frag);
	if (round) {
		fragment_code = paint_video_round_frag;
		fragment_size = sizeof(paint_video_round_frag);
	}

	/* The vertex shader module. */
	error = paint_gpu_module(gpu, paint_video_vert, sizeof(paint_video_vert), &vertex);
	if (error != VK_SUCCESS)
		return error;

	/* The fragment module; the vertex module goes when it cannot be made. */
	error = paint_gpu_module(gpu, fragment_code, fragment_size, &fragment);
	if (error != VK_SUCCESS) {
		vkDestroyShaderModule(gpu->device, vertex, NULL);
		return error;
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

	/* One binding: a corner of the unit square (four floats) a vertex, at location 0. */
	binding.binding = 0U;
	binding.stride = 4U * (uint32_t)sizeof(float);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	corner.location = 0U;
	corner.binding = 0U;
	corner.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	corner.offset = 0U;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 1U;
	input.pVertexAttributeDescriptions = &corner;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	/* The viewport and scissor follow the target, set each frame. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* The color leaves the shader premultiplied: over the target; the target stays opaque. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.blendEnable = VK_TRUE;
	attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.colorBlendOp = VK_BLEND_OP_ADD;
	attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	attachment.alphaBlendOp = VK_BLEND_OP_ADD;
	attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &attachment;
	memset(&dynamic_state, 0, sizeof(dynamic_state));
	dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic_state.dynamicStateCount = 2U;
	dynamic_state.pDynamicStates = dynamic;

	/* The pipeline. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = 2U;
	create.pStages = stages;
	create.pVertexInputState = &input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState = &viewport;
	create.pRasterizationState = &raster;
	create.pMultisampleState = &multisample;
	create.pColorBlendState = &blend;
	create.pDynamicState = &dynamic_state;
	create.layout = videos->layout;
	create.renderPass = gpu->pass;
	gpu->operation = "vkCreateGraphicsPipelines";
	error = vkCreateGraphicsPipelines(gpu->device, VK_NULL_HANDLE, 1U, &create, NULL, pipeline);

	/* The modules are not needed once the pipeline is made. */
	vkDestroyShaderModule(gpu->device, vertex, NULL);
	vkDestroyShaderModule(gpu->device, fragment, NULL);
	if (error != VK_SUCCESS) {
		*pipeline = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: the pipeline. */
	return VK_SUCCESS;
}

/*
 * Makes a layer's textures of a picture's size: the two images in one memory,
 * mapped for good, their views and their descriptor set.  On failure what was
 * made is left in the place, for video_destroy.
 */
static VkResult
video_create(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	struct paint_gpu_video *video,
	uint32_t width,
	uint32_t height)
{
	VkResult error;

	/* The images and their memory. */
	error = video_images(gpu, video, width, height);
	if (error != VK_SUCCESS)
		return error;

	/* The views and the set the shaders sample them through. */
	error = video_bind_set(gpu, videos, video);
	if (error != VK_SUCCESS)
		return error;

	/* The layer holds no picture yet. */
	video->width = width;
	video->height = height;
	video->serial = 0U;
	video->fresh = 1;
	video->written = 0;
	video->live = 1;

	/* Succeeded: the textures. */
	return VK_SUCCESS;
}

/*
 * Makes the luma and chroma images, linear so that the host writes their rows,
 * in one host-visible memory, maps it and finds where each plane's rows are.
 */
static VkResult
video_images(
	struct paint_gpu *gpu,
	struct paint_gpu_video *video,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements[2];
	VkMemoryRequirements whole;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkDeviceMemory memory;
	VkDeviceSize offsets[2];
	void *map;
	size_t plane;
	VkResult error;

	/* The two images: the chroma one holds a pair for each two columns and rows, the odd ones included. */
	for (plane = 0; plane < 2U; plane++) {
		memset(&image, 0, sizeof(image));
		image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		image.imageType = VK_IMAGE_TYPE_2D;
		image.format = video_formats[plane];
		image.extent.width = width;
		image.extent.height = height;
		if (plane == 1U) {
			image.extent.width = (width + 1U) / 2U;
			image.extent.height = (height + 1U) / 2U;
		}
		image.extent.depth = 1U;
		image.mipLevels = 1U;
		image.arrayLayers = 1U;
		image.samples = VK_SAMPLE_COUNT_1_BIT;
		image.tiling = VK_IMAGE_TILING_LINEAR;
		image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
		image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		image.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
		gpu->operation = "vkCreateImage";
		error = vkCreateImage(gpu->device, &image, NULL, &video->images[plane]);
		if (error != VK_SUCCESS) {
			video->images[plane] = VK_NULL_HANDLE;
			return error;
		}
		vkGetImageMemoryRequirements(gpu->device, video->images[plane], &requirements[plane]);
	}

	/* One memory for both, the chroma after the luma at its alignment, of a type both take. */
	offsets[0] = 0U;
	offsets[1] = (requirements[0].size + requirements[1].alignment - 1U) / requirements[1].alignment * requirements[1].alignment;
	whole = requirements[0];
	whole.size = offsets[1] + requirements[1].size;
	whole.memoryTypeBits = requirements[0].memoryTypeBits & requirements[1].memoryTypeBits;
	if (whole.memoryTypeBits == 0U) {
		gpu->operation = "choosing a memory type";
		return VK_ERROR_FEATURE_NOT_PRESENT;
	}
	memory = VK_NULL_HANDLE;
	error = paint_gpu_memory(gpu->physical, gpu->device, &whole, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &memory, &gpu->operation);
	if (error != VK_SUCCESS)
		return error;
	video->memory = memory;
	video->memory_bytes = (size_t)whole.size;

	/* Binds each image at its place. */
	for (plane = 0; plane < 2U; plane++) {
		gpu->operation = "vkBindImageMemory";
		error = vkBindImageMemory(gpu->device, video->images[plane], video->memory, offsets[plane]);
		if (error != VK_SUCCESS)
			return error;
	}

	/* Maps it for the host's writes, for good. */
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, video->memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (error != VK_SUCCESS)
		return error;

	/* Where each plane's rows start and how far apart they are. */
	for (plane = 0; plane < 2U; plane++) {
		memset(&subresource, 0, sizeof(subresource));
		subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		vkGetImageSubresourceLayout(gpu->device, video->images[plane], &subresource, &layout);
		video->maps[plane] = (unsigned char *)map + offsets[plane] + layout.offset;
		video->pitches[plane] = (size_t)layout.rowPitch;
	}

	/* Succeeded: the images, mapped. */
	return VK_SUCCESS;
}

/* Makes the views of a layer's images and its set, which names them in the general layout they are kept in. */
static VkResult
video_bind_set(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	struct paint_gpu_video *video)
{
	VkImageViewCreateInfo view;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo images[2];
	VkWriteDescriptorSet writes[2];
	uint32_t plane;
	VkResult error;

	/* The views the shader samples. */
	for (plane = 0U; plane < 2U; plane++) {
		memset(&view, 0, sizeof(view));
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = video->images[plane];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = video_formats[plane];
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1U;
		view.subresourceRange.layerCount = 1U;
		gpu->operation = "vkCreateImageView";
		error = vkCreateImageView(gpu->device, &view, NULL, &video->views[plane]);
		if (error != VK_SUCCESS) {
			video->views[plane] = VK_NULL_HANDLE;
			return error;
		}
	}

	/* The set. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = videos->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &videos->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &video->set);
	if (error != VK_SUCCESS) {
		video->set = VK_NULL_HANDLE;
		return error;
	}

	/* Its two bindings. */
	memset(images, 0, sizeof(images));
	memset(writes, 0, sizeof(writes));
	for (plane = 0U; plane < 2U; plane++) {
		images[plane].sampler = videos->sampler;
		images[plane].imageView = video->views[plane];
		images[plane].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		writes[plane].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[plane].dstSet = video->set;
		writes[plane].dstBinding = plane;
		writes[plane].descriptorCount = 1U;
		writes[plane].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[plane].pImageInfo = &images[plane];
	}
	vkUpdateDescriptorSets(gpu->device, 2U, writes, 0U, NULL);

	/* Succeeded: the set names the planes. */
	return VK_SUCCESS;
}

/* Destroys the objects a place made and empties it, its layer and wait too; no work may read them. */
static void
video_destroy(
	struct paint_gpu *gpu,
	struct paint_videos *videos,
	struct paint_gpu_video *video)
{
	size_t plane;

	/* The set, then the views, then the images they are of. */
	if (video->set != VK_NULL_HANDLE)
		(void)vkFreeDescriptorSets(gpu->device, videos->pool, 1U, &video->set);
	for (plane = 0; plane < 2U; plane++) {
		if (video->views[plane] != VK_NULL_HANDLE)
			vkDestroyImageView(gpu->device, video->views[plane], NULL);
		if (video->images[plane] != VK_NULL_HANDLE)
			vkDestroyImage(gpu->device, video->images[plane], NULL);
	}

	/* The memory is given back to the process's count. */
	if (video->memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, video->memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)video->memory_bytes);
	}

	/* The place holds nothing now. */
	memset(video, 0, sizeof(*video));
}

/*
 * Gives up textures no frame of the last two read, so that a new video finds
 * memory: other layers', and images' textures (a video that does not get its
 * own is drawn as an image, which asks for more).
 */
static void
video_room(
	struct paint_gpu *gpu,
	struct paint_videos *videos)
{
	const struct paint_gpu_texture *texture;
	struct paint_gpu_video *video;
	size_t index;

	/* The other layers that were not drawn lately. */
	for (index = 0; index < PAINT_GPU_VIDEOS_MAX; index++) {
		video = &videos->table[index];
		if (video->live && video->used + 1U < gpu->frame)
			video_destroy(gpu, videos, video);
	}

	/* No textures of images. */
	if (gpu->textures == NULL)
		return;

	/* The images' textures that were not drawn lately (the canvases' are theirs to give up). */
	for (index = 0; index < gpu->textures->table.count; index++) {
		texture = wb_vector_at(&gpu->textures->table, index);
		if (texture->live && texture->canvas == NULL && texture->shared == 0U && texture->used + 1U < gpu->frame)
			texture_drop(gpu, index);
	}
}

/* Copies a picture's planes into a layer's images, row by row (the images' rows may be farther apart). */
static void
video_copy(
	struct paint_gpu_video *video,
	const struct paint_video_planes *planes)
{
	uint32_t row;
	uint32_t rows;
	size_t bytes;

	/* The luma rows. */
	for (row = 0U; row < video->height; row++)
		memcpy(video->maps[0] + (size_t)row * video->pitches[0], planes->luma + (size_t)row * planes->pitch, video->width);

	/* The chroma rows: one for each two luma rows, of a pair for each two columns. */
	rows = (video->height + 1U) / 2U;
	bytes = (size_t)((video->width + 1U) / 2U) * 2U;
	for (row = 0U; row < rows; row++)
		memcpy(video->maps[1] + (size_t)row * video->pitches[1], planes->chroma + (size_t)row * planes->pitch, bytes);
}

/*
 * Sets the luma's scale and offset and the chroma coefficients of a picture's
 * colour space and range (the same formulas as the CPU's conversion).
 */
static void
video_matrix(
	struct paint_gpu_video *video,
	int colour,
	int full_range)
{
	double red;
	double blue;
	double green;
	double chroma;
	double scale;
	double offset;

	/* The weights of red and blue in the luma: BT.601, unless 709 or 2020. */
	red = 0.299;
	blue = 0.114;
	if (colour == PAINT_VIDEO_709) {
		red = 0.2126;
		blue = 0.0722;
	} else if (colour == PAINT_VIDEO_2020) {
		red = 0.2627;
		blue = 0.0593;
	}
	green = 1.0 - red - blue;

	/* Limited range stretches luma from 16..235 and chroma from 16..240; full range is as it is. */
	scale = 255.0 / 219.0;
	offset = 16.0 / 255.0;
	chroma = 255.0 / 224.0;
	if (full_range) {
		scale = 1.0;
		offset = 0.0;
		chroma = 1.0;
	}

	/* What the shaders multiply by. */
	video->luma[0] = (float)scale;
	video->luma[1] = (float)offset;
	video->chroma[0] = (float)(2.0 * (1.0 - red) * chroma);
	video->chroma[1] = (float)(-2.0 * blue * (1.0 - blue) / green * chroma);
	video->chroma[2] = (float)(-2.0 * red * (1.0 - red) / green * chroma);
	video->chroma[3] = (float)(2.0 * (1.0 - blue) * chroma);
}

/* Reports whether a failure is for good: not a want of memory, a lost device (made again at once) or a full pool. */
static int
video_lasting(
	VkResult error)
{
	/* Each failure that passes. */
	if (error == VK_ERROR_OUT_OF_HOST_MEMORY || error == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return 0;
	if (error == VK_ERROR_DEVICE_LOST)
		return 0;
	if (error == VK_ERROR_FRAGMENTED_POOL || error == VK_ERROR_OUT_OF_POOL_MEMORY)
		return 0;

	/* Succeeded: it stays. */
	return 1;
}

/* Turns the planes off for this renderer, and says so in the counters. */
static void
video_disable(
	struct paint_videos *videos)
{
	videos->disabled = 1;
	wb_stats_set(WB_STAT_GPU_VIDEO_DISABLED, 1);
}

/* Counts a picture that had planes and is drawn as an image instead. */
static void
video_refused(void)
{
	wb_stats_add(WB_STAT_GPU_VIDEO_REFUSED_COUNT, 1);
}
