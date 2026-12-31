/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of a run and their views: a WebGPU texture is an optimally
 * tiled VkImage with its memory, a view a VkImageView of it.
 *
 * The layout an image is in follows from how it was last used (usage.c), so
 * run_texture_layout is the one place that tells it.  A texture read by a
 * shader is read in one layout all its life, run_texture_read_layout, so that
 * a descriptor set written once stays right: GENERAL when a shader may also
 * store into it, the depth and stencil read-only layout for one of those
 * formats, else the shader read-only one.
 *
 * The contents are zero before the first use (run-barrier.c).  A view in a
 * format the image's usage does not suit asks for less of it, which needs
 * VK_KHR_maintenance2; without it such a view is refused.
 */

#include "webgpu/run-internal.h"

#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What a use of a texture asks of a VkImage. */
struct run_image_usage {
	uint32_t webgpu;
	VkImageUsageFlags vulkan;
};

/* The uses but the attachment's; every image can be copied into, for its zeros.  The table is constant. */
static const struct run_image_usage run_image_usages[] = {
	{WEBGPU_TEXTURE_COPY_SRC, VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
	{WEBGPU_TEXTURE_COPY_DST, VK_IMAGE_USAGE_TRANSFER_DST_BIT},
	{WEBGPU_TEXTURE_TEXTURE_BINDING, VK_IMAGE_USAGE_SAMPLED_BIT},
	{WEBGPU_TEXTURE_STORAGE_BINDING, VK_IMAGE_USAGE_STORAGE_BIT}
};

/* What a format of a view can be used for, by the format's features. */
struct run_format_usage {
	VkFormatFeatureFlags feature;
	VkImageUsageFlags usage;
};

/* The uses that depend on the format; the table is constant. */
static const struct run_format_usage run_format_usages[] = {
	{VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT, VK_IMAGE_USAGE_SAMPLED_BIT},
	{VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, VK_IMAGE_USAGE_STORAGE_BIT},
	{VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT},
	{VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT}
};

static VkImageAspectFlags run_image_aspects(VkFormat format);
static VkImageUsageFlags run_image_usage(uint32_t usage, VkImageAspectFlags aspects);
static void run_image_fill(const struct webgpu_run *run, const struct webgpu_texture *texture, VkFormat format, VkImageCreateInfo *create);
static int run_image_fits(const struct webgpu_run *run, const VkImageCreateInfo *create);
static int run_image_create(struct webgpu_run *run, struct webgpu_run_texture *kept, const VkImageCreateInfo *create);
static void run_texture_free(struct webgpu_run *run, struct webgpu_run_texture *kept);
static void run_texture_unlink(struct webgpu_run *run, struct webgpu_run_texture *kept);
static void run_handle_unlink(struct webgpu_run *run, struct webgpu_run_handle *kept);
static VkImageAspectFlags run_view_aspects(const struct webgpu_view *view, const struct webgpu_run_texture *image);
static VkImageViewType run_view_type(enum webgpu_view_dimension dimension);
static VkImageUsageFlags run_format_usage(const struct webgpu_run *run, VkFormat format);
static int run_view_narrow(const struct webgpu_run *run, const struct webgpu_view *view, const struct webgpu_run_texture *image, VkFormat format, VkImageUsageFlags *usage, const char **why);

/*
 * Makes a texture's VkImage and its memory.  0, ENOMEM, ENOTSUP with *why for
 * a size or format the GPU cannot make, or EIO.
 */
int
webgpu_run_texture_make(
	struct webgpu_run *run,
	struct webgpu_texture *texture,
	const char **why)
{
	const struct webgpu_texture_shape *shape;
	struct webgpu_run_texture *kept;
	VkImageCreateInfo create;
	VkFormat format;
	int fits;
	int error;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* The image the shape asks for, which the GPU has to take. */
	shape = &texture->shape;
	format = webgpu_run_format(run, shape->format);
	if (format == VK_FORMAT_UNDEFINED) {
		*why = "the GPU cannot hold the texture's format";
		return ENOTSUP;
	}
	run_image_fill(run, texture, format, &create);
	fits = run_image_fits(run, &create);
	if (!fits) {
		*why = "the GPU cannot make a texture of this size and format";
		return ENOTSUP;
	}

	/* The record of the texture. */
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	kept->object = &texture->object;
	kept->format = format;
	kept->aspects = run_image_aspects(format);
	kept->usage = create.usage;

	/* A part of depth and stencil together keeps its layout here. */
	if (kept->aspects == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
		kept->parts = calloc((size_t)texture->track.shape.levels * texture->track.shape.layers, sizeof(*kept->parts));
		if (kept->parts == NULL) {
			free(kept);
			return ENOMEM;
		}
	}

	/* The image and its memory. */
	error = run_image_create(run, kept, &create);
	if (error != 0) {
		*why = "the GPU cannot make the texture";
		vkDestroyImage(run->device, kept->image, NULL);
		webgpu_memory_give(run, &kept->memory);
		free(kept->parts);
		free(kept);
		return error;
	}

	/* Puts it on the run's list and keeps it in the object. */
	kept->next = run->textures;
	if (run->textures != NULL)
		run->textures->previous = kept;
	run->textures = kept;
	texture->object.native = kept;

	/* Succeeded: the image is the run's. */
	return 0;
}

/* Frees what a texture has on the GPU, once the batches that use it are over. */
void
webgpu_run_texture_release(
	struct webgpu_run *run,
	struct webgpu_object *object)
{
	struct webgpu_run_texture *kept;

	/* One whose make failed, or released before, has nothing. */
	kept = object->native;
	if (kept == NULL)
		return;

	/* The GPU may still use them. */
	webgpu_run_retire(run, WEBGPU_RETIRED_IMAGE, (uint64_t)kept->image, &kept->memory);
	run_texture_unlink(run, kept);
}

/* Makes a view's VkImageView.  0, ENOMEM, ENOTSUP with *why, or EIO. */
int
webgpu_run_view_make(
	struct webgpu_run *run,
	struct webgpu_view *view,
	const char **why)
{
	const struct webgpu_run_texture *image;
	VkImageViewCreateInfo create;
	VkImageViewUsageCreateInfo narrow;
	VkImageUsageFlags usage;
	VkImageView made;
	VkFormat format;
	VkResult result;
	int error;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;
	image = view->texture->object.native;
	assert(image != NULL);

	/* A depth or stencil view is in the image's format; a color one in the view's. */
	format = image->format;
	if (image->aspects == VK_IMAGE_ASPECT_COLOR_BIT)
		format = webgpu_run_format(run, view->shape.format);
	if (format == VK_FORMAT_UNDEFINED) {
		*why = "the GPU cannot hold the view's format";
		return ENOTSUP;
	}

	/* The part of the image it sees. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	create.image = image->image;
	create.viewType = run_view_type(view->shape.dimension);
	create.format = format;
	create.subresourceRange.aspectMask = run_view_aspects(view, image);
	create.subresourceRange.baseMipLevel = view->shape.base_level;
	create.subresourceRange.levelCount = view->shape.levels;
	create.subresourceRange.baseArrayLayer = view->shape.base_layer;
	create.subresourceRange.layerCount = view->shape.layers;
	if (view->shape.dimension == WEBGPU_VIEW_3D) {
		create.subresourceRange.baseArrayLayer = 0U;
		create.subresourceRange.layerCount = 1U;
	}

	/* Less of the image's usage, when its format does not suit all of it. */
	error = run_view_narrow(run, view, image, format, &usage, why);
	if (error != 0)
		return error;
	if (usage != 0U) {
		memset(&narrow, 0, sizeof(narrow));
		narrow.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
		narrow.usage = usage;
		create.pNext = &narrow;
	}

	/* The view itself. */
	result = vkCreateImageView(run->device, &create, NULL, &made);
	if (result != VK_SUCCESS) {
		*why = "the GPU cannot make the view";
		return webgpu_run_result(run, result);
	}

	/* The run keeps it with the object. */
	error = webgpu_run_handle_keep(run, &view->object, WEBGPU_RETIRED_VIEW, (uint64_t)made);
	if (error != 0) {
		vkDestroyImageView(run->device, made, NULL);
		return error;
	}

	/* Succeeded: the view is the run's. */
	return 0;
}

/* Keeps a view's or a sampler's Vulkan handle on the run's list and in its object: 0 or ENOMEM. */
int
webgpu_run_handle_keep(
	struct webgpu_run *run,
	struct webgpu_object *object,
	enum webgpu_retired kind,
	uint64_t handle)
{
	struct webgpu_run_handle *kept;

	/* The record of the handle. */
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	kept->object = object;
	kept->kind = kind;
	kept->handle = handle;

	/* On the list and in the object. */
	kept->next = run->handles;
	if (run->handles != NULL)
		run->handles->previous = kept;
	run->handles = kept;
	object->native = kept;

	/* Succeeded: the run keeps it. */
	return 0;
}

/* The Vulkan handle of a view or a sampler made on the run. */
uint64_t
webgpu_run_handle_of(
	const struct webgpu_object *object)
{
	const struct webgpu_run_handle *kept;

	kept = object->native;
	assert(kept != NULL);

	/* The handle the descriptors name. */
	return kept->handle;
}

/* Frees a view's or a sampler's handle, once the batches that use it are over. */
void
webgpu_run_handle_release(
	struct webgpu_run *run,
	struct webgpu_object *object)
{
	struct webgpu_run_handle *kept;

	/* One whose make failed has nothing. */
	kept = object->native;
	if (kept == NULL)
		return;

	/* The GPU may still use it. */
	webgpu_run_retire(run, kept->kind, kept->handle, NULL);
	run_handle_unlink(run, kept);
}

/*
 * Destroys the views, samplers and textures whose objects were never
 * released, and the sampler of the run's own; nothing is in flight any more.
 */
void
webgpu_run_textures_close(
	struct webgpu_run *run)
{
	struct webgpu_run_handle *handle;

	/* The views and samplers first, which may look into the images. */
	while (run->handles != NULL) {
		handle = run->handles;
		if (handle->kind == WEBGPU_RETIRED_VIEW)
			vkDestroyImageView(run->device, (VkImageView)handle->handle, NULL);
		else
			vkDestroySampler(run->device, (VkSampler)handle->handle, NULL);
		run_handle_unlink(run, handle);
	}

	/* Then the images and their memory. */
	while (run->textures != NULL)
		run_texture_free(run, run->textures);

	/* The sampler of the textures used without one. */
	vkDestroySampler(run->device, run->plain, NULL);
	run->plain = VK_NULL_HANDLE;
}

/* The layout a shader reads a texture in, the same all its life. */
VkImageLayout
run_texture_read_layout(
	const struct webgpu_texture *texture)
{
	const struct webgpu_run_texture *kept;

	/* One a shader may store into stays in the layout that serves both. */
	if ((texture->shape.usage & WEBGPU_TEXTURE_STORAGE_BINDING) != 0U)
		return VK_IMAGE_LAYOUT_GENERAL;

	/*
	 * The read-only layout of depth and stencil needs an image that may be
	 * attached, so it is judged by the usage the image was made with (a
	 * usage added to an image for copies or clears changes this with it).
	 */
	kept = texture->object.native;
	if (kept != NULL && (kept->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U)
		return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

	/* A color texture, or a depth or stencil one only sampled, read only. */
	return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* The layout a texture's part is in after the uses one scope made of it. */
VkImageLayout
run_texture_layout(
	const struct webgpu_texture *texture,
	uint16_t uses)
{
	const struct webgpu_format_info *info;
	VkImageLayout layout;

	/* The copies and the attachment have their own layouts; the reads and storage share one. */
	switch (uses) {
	case WEBGPU_USE_NONE:
		return VK_IMAGE_LAYOUT_UNDEFINED;
	case WEBGPU_USE_COPY_SRC:
		return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	case WEBGPU_USE_COPY_DST:
		return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	case WEBGPU_USE_ATTACHMENT:
		info = webgpu_format_info(texture->shape.format);
		if (info->block_bytes == 0U)
			return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	default:
		break;
	}

	/* Read by a shader. */
	layout = run_texture_read_layout(texture);
	return layout;
}

/* The aspects a VkImage of a format has. */
static VkImageAspectFlags
run_image_aspects(
	VkFormat format)
{
	/* The depth and stencil formats have theirs; the others are color. */
	switch (format) {
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_X8_D24_UNORM_PACK32:
	case VK_FORMAT_D32_SFLOAT:
		return VK_IMAGE_ASPECT_DEPTH_BIT;
	case VK_FORMAT_S8_UINT:
		return VK_IMAGE_ASPECT_STENCIL_BIT;
	case VK_FORMAT_D16_UNORM_S8_UINT:
	case VK_FORMAT_D24_UNORM_S8_UINT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	default:
		break;
	}

	/* A color format. */
	return VK_IMAGE_ASPECT_COLOR_BIT;
}

/*
 * The layout one level and layer of a texture is in for the WEBGPU_ASPECT bits
 * given, after the last command entered: the run's own for an image of depth
 * and stencil, else the one the track's uses ask for (a union of reads keeps
 * the read layout).
 */
VkImageLayout
webgpu_run_part_layout(
	const struct webgpu_texture *texture,
	uint32_t level,
	uint32_t layer,
	uint32_t aspects)
{
	const struct webgpu_run_texture *kept;
	const struct webgpu_run_part *part;
	VkImageLayout layout;
	uint32_t aspect;
	uint16_t uses;

	/* An image of depth and stencil has one layout for both, which the barriers keep. */
	kept = texture->object.native;
	if (kept->parts != NULL) {
		part = &kept->parts[level * texture->track.shape.layers + layer];
		return part->layout;
	}

	/* The stencil of a two aspect track is its second. */
	aspect = 0U;
	if (texture->track.shape.aspects == 2U && aspects == WEBGPU_ASPECT_STENCIL)
		aspect = 1U;
	uses = webgpu_track_use(&texture->track, level, layer, aspect);
	layout = run_texture_layout(texture, uses);
	return layout;
}

/* The VkImage usage that WebGPU's usage bits ask for. */
static VkImageUsageFlags
run_image_usage(
	uint32_t usage,
	VkImageAspectFlags aspects)
{
	VkImageUsageFlags vulkan;
	size_t index;

	/* One bit for each use. */
	vulkan = 0U;
	for (index = 0U; index < sizeof(run_image_usages) / sizeof(run_image_usages[0]); index++) {
		if ((usage & run_image_usages[index].webgpu) != 0U)
			vulkan |= run_image_usages[index].vulkan;
	}

	/* Drawn into as color, or as depth and stencil. */
	if ((usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) == 0U)
		return vulkan;
	if (aspects == VK_IMAGE_ASPECT_COLOR_BIT)
		vulkan |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	else
		vulkan |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

	/* The uses of the image. */
	return vulkan;
}

/* The VkImage a texture's shape asks for, in the format chosen for it. */
static void
run_image_fill(
	const struct webgpu_run *run,
	const struct webgpu_texture *texture,
	VkFormat format,
	VkImageCreateInfo *create)
{
	const struct webgpu_texture_shape *shape;
	VkFormat viewed;
	uint32_t index;

	shape = &texture->shape;
	memset(create, 0, sizeof(*create));
	create->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create->format = format;
	create->tiling = VK_IMAGE_TILING_OPTIMAL;
	create->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	create->mipLevels = shape->levels;
	create->samples = VK_SAMPLE_COUNT_1_BIT;
	if (shape->samples != 1U)
		create->samples = VK_SAMPLE_COUNT_4_BIT;

	/* A 2d texture's third size is its layers, a 3d one's its depth. */
	create->extent.width = shape->size.width;
	create->extent.height = shape->size.height;
	create->extent.depth = 1U;
	create->arrayLayers = 1U;
	create->imageType = VK_IMAGE_TYPE_2D;
	if (shape->dimension == WEBGPU_DIMENSION_1D)
		create->imageType = VK_IMAGE_TYPE_1D;
	if (shape->dimension == WEBGPU_DIMENSION_3D) {
		create->imageType = VK_IMAGE_TYPE_3D;
		create->extent.depth = shape->size.layers;
	} else {
		create->arrayLayers = shape->size.layers;
	}

	/* The uses, and a copy into it for its zeros. */
	create->usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	create->usage |= run_image_usage(shape->usage, run_image_aspects(format));

	/* Viewed in another format. */
	for (index = 0U; index < shape->view_format_count; index++) {
		viewed = webgpu_run_format(run, shape->view_formats[index]);
		if (viewed != format)
			create->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
	}

	/* Six layers or more of a square can be viewed as cubes. */
	if (shape->dimension == WEBGPU_DIMENSION_2D && shape->samples == 1U &&
	    shape->size.width == shape->size.height && shape->size.layers >= 6U)
		create->flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

	/* A 3d texture drawn into is drawn slice by slice, where the GPU can. */
	if (shape->dimension == WEBGPU_DIMENSION_3D && (shape->usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) != 0U && run->sliced_views != 0U)
		create->flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
}

/* Tells whether the GPU makes such an image. */
static int
run_image_fits(
	const struct webgpu_run *run,
	const VkImageCreateInfo *create)
{
	VkImageFormatProperties most;
	VkResult result;

	/* What the GPU says of such an image. */
	result = vkGetPhysicalDeviceImageFormatProperties(run->physical, create->format, create->imageType, create->tiling,
							  create->usage, create->flags, &most);
	if (result != VK_SUCCESS)
		return 0;

	/* Each size within its limit, and the samples offered. */
	if (create->extent.width > most.maxExtent.width || create->extent.height > most.maxExtent.height ||
	    create->extent.depth > most.maxExtent.depth)
		return 0;
	if (create->mipLevels > most.maxMipLevels || create->arrayLayers > most.maxArrayLayers)
		return 0;
	if ((most.sampleCounts & create->samples) == 0U)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/* Makes a texture's VkImage with its memory; the caller frees what a failure leaves. */
static int
run_image_create(
	struct webgpu_run *run,
	struct webgpu_run_texture *kept,
	const VkImageCreateInfo *create)
{
	VkMemoryRequirements requirements;
	VkResult result;
	int error;

	/* The image. */
	result = vkCreateImage(run->device, create, NULL, &kept->image);
	if (result != VK_SUCCESS) {
		kept->image = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* The GPU's own memory. */
	vkGetImageMemoryRequirements(run->device, kept->image, &requirements);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_IMAGE, &kept->memory);
	if (error != 0)
		return error;
	result = vkBindImageMemory(run->device, kept->image, kept->memory.memory, kept->memory.offset);
	if (result != VK_SUCCESS)
		return webgpu_run_result(run, result);

	/* Succeeded: the image and its memory. */
	return 0;
}

/* Destroys a texture's image at once and takes it off the list. */
static void
run_texture_free(
	struct webgpu_run *run,
	struct webgpu_run_texture *kept)
{
	/* The image and its memory; nothing uses them. */
	vkDestroyImage(run->device, kept->image, NULL);
	webgpu_memory_give(run, &kept->memory);
	run_texture_unlink(run, kept);
}

/* Takes a texture's record off the run's list and out of its object, and frees it. */
static void
run_texture_unlink(
	struct webgpu_run *run,
	struct webgpu_run_texture *kept)
{
	/* Off the list. */
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->textures = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;

	kept->object->native = NULL;
	free(kept->parts);
	free(kept);
}

/* Takes a handle's record off the run's list and out of its object, and frees it. */
static void
run_handle_unlink(
	struct webgpu_run *run,
	struct webgpu_run_handle *kept)
{
	/* Off the list. */
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->handles = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;

	kept->object->native = NULL;
	free(kept);
}

/* The aspects a view sees of its image. */
static VkImageAspectFlags
run_view_aspects(
	const struct webgpu_view *view,
	const struct webgpu_run_texture *image)
{
	const struct webgpu_format_info *info;
	VkImageAspectFlags aspects;

	/* A color image has one. */
	if (image->aspects == VK_IMAGE_ASPECT_COLOR_BIT)
		return VK_IMAGE_ASPECT_COLOR_BIT;

	/* One of the two named. */
	if (view->shape.aspect == WEBGPU_ASPECT_DEPTH_ONLY)
		return VK_IMAGE_ASPECT_DEPTH_BIT;
	if (view->shape.aspect == WEBGPU_ASPECT_STENCIL_ONLY)
		return VK_IMAGE_ASPECT_STENCIL_BIT;

	/* Those of the texture's format; a stencil-only one has no depth even where the image does. */
	info = webgpu_format_info(view->texture->shape.format);
	aspects = 0U;
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U)
		aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if ((info->aspects & WEBGPU_ASPECT_STENCIL) != 0U)
		aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;

	/* The texture's own. */
	return aspects;
}

/* The VkImageViewType of a view's dimension. */
static VkImageViewType
run_view_type(
	enum webgpu_view_dimension dimension)
{
	/* A resolved view has no default. */
	switch (dimension) {
	case WEBGPU_VIEW_1D:
		return VK_IMAGE_VIEW_TYPE_1D;
	case WEBGPU_VIEW_2D_ARRAY:
		return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	case WEBGPU_VIEW_CUBE:
		return VK_IMAGE_VIEW_TYPE_CUBE;
	case WEBGPU_VIEW_CUBE_ARRAY:
		return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
	case WEBGPU_VIEW_3D:
		return VK_IMAGE_VIEW_TYPE_3D;
	default:
		break;
	}

	/* A 2d view. */
	return VK_IMAGE_VIEW_TYPE_2D;
}

/* The uses a format allows of an optimally tiled image. */
static VkImageUsageFlags
run_format_usage(
	const struct webgpu_run *run,
	VkFormat format)
{
	VkFormatProperties properties;
	VkImageUsageFlags usage;
	size_t index;

	/* The copies are allowed of every format in Vulkan 1.0. */
	vkGetPhysicalDeviceFormatProperties(run->physical, format, &properties);
	usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	for (index = 0U; index < sizeof(run_format_usages) / sizeof(run_format_usages[0]); index++) {
		if ((properties.optimalTilingFeatures & run_format_usages[index].feature) != 0U)
			usage |= run_format_usages[index].usage;
	}

	/* The uses of the format. */
	return usage;
}

/*
 * Gives the usage a view has to ask for: 0 when its format suits all of the
 * image's, else its own uses that the format allows, which needs
 * VK_KHR_maintenance2.
 */
static int
run_view_narrow(
	const struct webgpu_run *run,
	const struct webgpu_view *view,
	const struct webgpu_run_texture *image,
	VkFormat format,
	VkImageUsageFlags *usage,
	const char **why)
{
	VkImageUsageFlags allowed;
	VkImageUsageFlags asked;

	*usage = 0U;

	/* The image's own format suits its uses. */
	if (format == image->format)
		return 0;
	allowed = run_format_usage(run, format);
	if ((image->usage & ~allowed) == 0U)
		return 0;

	/* Without the extension the view cannot be made. */
	if (run->narrow_views == 0U) {
		*why = "this GPU cannot view the texture in this format";
		return ENOTSUP;
	}

	/* What the view is for, of what both allow. */
	asked = run_image_usage(view->shape.usage, image->aspects);
	asked &= image->usage & allowed;
	if (asked == 0U)
		asked = VK_IMAGE_USAGE_TRANSFER_DST_BIT;

	/* Succeeded: the view asks for less. */
	*usage = asked;
	return 0;
}
