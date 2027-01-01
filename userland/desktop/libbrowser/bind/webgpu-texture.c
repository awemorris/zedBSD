/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of WebGPU and their views as a page sees them: createTexture,
 * the getters, destroy and createView.
 *
 * A texture's getters answer what the page asked for when it was made, also
 * for a texture the device found invalid and for a destroyed one.  The
 * device's layer holds a view's texture, so a page may let the texture go and
 * use the view still.  The layer checks everything but what the content's
 * side of WebGPU refuses with a TypeError: a value that does not convert, a
 * size of no or more than three elements, a format that needs a feature the
 * device lacks, and a swizzle that is not four of r, g, b, a, 0 and 1.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"
#include "webgpu/texture.h"
#include "webgpu/texture-object.h"

#include "vm/gc.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The characters of a swizzle, and the length of one. */
#define GPU_SWIZZLE_LETTERS	"rgba01"
#define GPU_SWIZZLE_LENGTH	4U

/* GPUTextureDescriptor. */
struct gpu_texture_request {
	struct gpu_object_descriptor object;	/* first, as GPUObjectDescriptorBase */
	uint32_t dimension;			/* enum webgpu_dimension */
	uint32_t format;			/* enum webgpu_format */
	uint32_t levels;
	uint32_t samples;
	struct webgpu_extent size;
	uint32_t bound_as;			/* enum webgpu_view_dimension; DEFAULT when left out */
	uint32_t usage;
	struct gpu_sequence view_formats;	/* uint32_t: enum webgpu_format */
};

/* GPUTextureViewDescriptor. */
struct gpu_view_request {
	struct gpu_object_descriptor object;	/* first */
	uint32_t layers;			/* arrayLayerCount */
	uint8_t layers_given;
	uint32_t aspect;			/* enum webgpu_aspect */
	uint32_t base_layer;
	uint32_t base_level;
	uint32_t dimension;			/* enum webgpu_view_dimension */
	uint32_t format;			/* enum webgpu_format; NONE when left out */
	uint32_t levels;			/* mipLevelCount */
	uint8_t levels_given;
	struct gpu_text swizzle;
	uint8_t swizzle_given;
	uint32_t usage;
};

/* GPUTextureDimension. */
static const struct gpu_name gpu_dimensions[] = {
	{ "1d", WEBGPU_DIMENSION_1D },
	{ "2d", WEBGPU_DIMENSION_2D },
	{ "3d", WEBGPU_DIMENSION_3D },
	{ NULL, 0U }
};

/* GPUTextureViewDimension. */
static const struct gpu_name gpu_texture_view_dimensions[] = {
	{ "1d", WEBGPU_VIEW_1D },
	{ "2d", WEBGPU_VIEW_2D },
	{ "2d-array", WEBGPU_VIEW_2D_ARRAY },
	{ "cube", WEBGPU_VIEW_CUBE },
	{ "cube-array", WEBGPU_VIEW_CUBE_ARRAY },
	{ "3d", WEBGPU_VIEW_3D },
	{ NULL, 0U }
};

/* GPUTextureAspect. */
static const struct gpu_name gpu_aspects[] = {
	{ "all", WEBGPU_ASPECT_ALL },
	{ "stencil-only", WEBGPU_ASPECT_STENCIL_ONLY },
	{ "depth-only", WEBGPU_ASPECT_DEPTH_ONLY },
	{ NULL, 0U }
};

/* The members of a dictionary that has none of its own. */
static const struct gpu_member gpu_format_members[] = {
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* The size of an element of viewFormats, a uint32_t. */
static const struct gpu_dictionary gpu_format_size = { "GPUTextureFormat", gpu_format_members, sizeof(uint32_t), NULL };

/* One element of viewFormats. */
static const struct gpu_member gpu_format_element = { NULL, GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, &gpu_format_size, NULL, gpu_read_format };

/* The members of GPUTextureDescriptor, in the order they are read. */
static const struct gpu_member gpu_texture_members[] = {
	{ "dimension", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_texture_request, dimension), 0, WEBGPU_DIMENSION_2D, gpu_dimensions, NULL, NULL, NULL },
	{ "format", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_texture_request, format), 0, 0U, NULL, NULL, NULL, gpu_read_format },
	{ "mipLevelCount", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_texture_request, levels), 0, 1U, NULL, NULL, NULL, NULL },
	{ "sampleCount", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_texture_request, samples), 0, 1U, NULL, NULL, NULL, NULL },
	{ "size", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_texture_request, size), 0, 0U, NULL, NULL, NULL, gpu_read_extent },
	{ "textureBindingViewDimension", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_texture_request, bound_as), 0, WEBGPU_VIEW_DEFAULT, gpu_texture_view_dimensions, NULL, NULL, NULL },
	{ "usage", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_texture_request, usage), 0, 0U, NULL, NULL, NULL, NULL },
	{ "viewFormats", GPU_MEMBER_SEQUENCE, 0, 0, offsetof(struct gpu_texture_request, view_formats), 0, 0U, NULL, NULL, &gpu_format_element, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUTextureDescriptor. */
static const struct gpu_dictionary gpu_texture_dictionary = { "GPUTextureDescriptor", gpu_texture_members, sizeof(struct gpu_texture_request), &gpu_object_dictionary };

/* The members of GPUTextureViewDescriptor, in the order they are read. */
static const struct gpu_member gpu_view_members[] = {
	{ "arrayLayerCount", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_view_request, layers), offsetof(struct gpu_view_request, layers_given), WEBGPU_WHOLE, NULL, NULL, NULL, NULL },
	{ "aspect", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_view_request, aspect), 0, WEBGPU_ASPECT_ALL, gpu_aspects, NULL, NULL, NULL },
	{ "baseArrayLayer", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_view_request, base_layer), 0, 0U, NULL, NULL, NULL, NULL },
	{ "baseMipLevel", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_view_request, base_level), 0, 0U, NULL, NULL, NULL, NULL },
	{ "dimension", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_view_request, dimension), 0, WEBGPU_VIEW_DEFAULT, gpu_texture_view_dimensions, NULL, NULL, NULL },
	{ "format", GPU_MEMBER_CUSTOM, 0, 0, offsetof(struct gpu_view_request, format), 0, 0U, NULL, NULL, NULL, gpu_read_format },
	{ "mipLevelCount", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_view_request, levels), offsetof(struct gpu_view_request, levels_given), WEBGPU_WHOLE, NULL, NULL, NULL, NULL },
	{ "swizzle", GPU_MEMBER_TEXT, 0, 0, offsetof(struct gpu_view_request, swizzle), offsetof(struct gpu_view_request, swizzle_given), 0U, NULL, NULL, NULL, NULL },
	{ "usage", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_view_request, usage), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUTextureViewDescriptor. */
static const struct gpu_dictionary gpu_view_dictionary = { "GPUTextureViewDescriptor", gpu_view_members, sizeof(struct gpu_view_request), &gpu_object_dictionary };

static int gpu_texture_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_view_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value texture, const struct gpu_view_request *request, vm_value *result);
static int gpu_format_require(struct gpu_reading *reading, const struct gpu_body *device, uint32_t format, const char *dictionary, const char *member);
static int gpu_swizzle_check(struct gpu_reading *reading, const struct gpu_view_request *request, int *swizzled);
static enum webgpu_view_dimension gpu_binding_dimension(const struct gpu_body *device, const struct gpu_texture_request *request);
static const char *gpu_name_of(const struct gpu_name *names, uint32_t value);

/*
 * GPUDevice.createTexture().  A texture the device finds invalid is an object
 * too, whose errors go to the device's scopes.
 */
int
gpu_create_texture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_texture_request request;
	int status;

	/* The descriptor, then the object. */
	status = gpu_create(realm, this_value, args, count, "createTexture", &gpu_texture_dictionary, &request, gpu_texture_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the texture. */
	return 0;
}

/*
 * GPUTexture.createView().
 */
int
gpu_create_view(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_view_request request;
	struct gpu_reading reading;
	const struct gpu_body *body;
	vm_value asked;
	vm_value self;
	size_t mark;
	int status;

	/* Only a texture has views. */
	body = gpu_body_of(this_value, GPU_OBJECT_TEXTURE);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the texture over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before anything of the GPU is looked at, then the view. */
	gpu_reading_begin(&reading, realm, "createView");
	status = gpu_reading_dictionary(&reading, &gpu_view_dictionary, asked, &request);
	if (status == 0)
		status = gpu_view_make(realm, &reading, self, &request, result);
	gpu_reading_end(&reading);

	/* Reports the view or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUTexture.destroy(), which may be called any number of times.
 */
int
gpu_texture_destroy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_texture_destroy command;
	const struct gpu_body *body;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a texture is destroyed. */
	body = gpu_body_of(this_value, GPU_OBJECT_TEXTURE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;

	/* A husk has nothing to destroy. */
	if (body->record == NULL || body->handle == NULL || body->record->run == NULL)
		return 0;

	/* The device's thread frees the memory. */
	memset(&command, 0, sizeof(command));
	command.texture = (struct webgpu_texture *)(void *)body->handle;
	(void)webgpu_client_put(body->record->client, WEBGPU_OP_TEXTURE_DESTROY, &command, sizeof(command), NULL, 0U);
	gpu_queued(body->record);

	/* Succeeded: the destroy is queued. */
	return 0;
}

/*
 * The attributes of GPUTexture but its label.
 */
int
gpu_texture_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct gpu_texture_own *own;
	const char *name;
	const char *text;
	double number;
	size_t length;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a texture has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_TEXTURE);
	if (body == NULL || body->own == NULL)
		return bind_throw_illegal(realm);
	own = body->own;
	status = gpu_callee_member(realm, &name);
	if (status != 0)
		return status;

	/* The names of the values that are strings. */
	text = NULL;
	differs = strcmp(name, "dimension");
	if (differs == 0)
		text = gpu_name_of(gpu_dimensions, (uint32_t)own->shape.dimension);
	differs = strcmp(name, "format");
	if (differs == 0)
		text = webgpu_format_info(own->shape.format)->name;
	differs = strcmp(name, "textureBindingViewDimension");
	if (differs == 0) {
		/* A core device binds a texture in any dimension, and answers undefined. */
		if (own->bound_as == WEBGPU_VIEW_DEFAULT) {
			*result = VM_VALUE_UNDEFINED;
			return 0;
		}
		text = gpu_name_of(gpu_texture_view_dimensions, (uint32_t)own->bound_as);
	}
	if (text != NULL) {
		length = strlen(text);
		status = gpu_text_string(realm, text, length, result);
		if (status != 0)
			return status;
		return 0;
	}

	/* The numbers the page asked for. */
	number = (double)own->shape.usage;
	differs = strcmp(name, "width");
	if (differs == 0)
		number = (double)own->shape.size.width;
	differs = strcmp(name, "height");
	if (differs == 0)
		number = (double)own->shape.size.height;
	differs = strcmp(name, "depthOrArrayLayers");
	if (differs == 0)
		number = (double)own->shape.size.layers;
	differs = strcmp(name, "mipLevelCount");
	if (differs == 0)
		number = (double)own->shape.levels;
	differs = strcmp(name, "sampleCount");
	if (differs == 0)
		number = (double)own->shape.samples;
	*result = vm_value_number(number);

	/* Succeeded: the number. */
	return 0;
}

/*
 * Makes the page's object of a texture of a device, with the C values of its
 * getters; a NULL handle makes a husk.  The handle is taken, also when this
 * fails.  0, ENOMEM or VM_THROWN.
 */
int
gpu_texture_object(
	struct vm_realm *realm,
	vm_value device,
	struct webgpu_object *handle,
	const struct gpu_texture_own *own,
	vm_value label,
	struct gpu_body **made,
	vm_value *result)
{
	struct gpu_texture_own *copy;
	struct gpu_body *body;
	int status;

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_TEXTURE, handle, label, &body, result);
	if (status != 0)
		return status;

	/* Its own copy of the values, without the list of view formats, which the layer keeps. */
	copy = malloc(sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	*copy = *own;
	copy->shape.view_formats = NULL;
	copy->shape.view_format_count = 0U;
	body->own = copy;
	*made = body;

	/* Succeeded: the texture's object. */
	return 0;
}

/* Makes a texture of the descriptor read. */
static int
gpu_texture_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_texture_request *asked;
	const struct gpu_body *parent;
	struct webgpu_command_texture command;
	struct webgpu_tail tails[2];
	struct gpu_texture_own own;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	enum webgpu_format *formats;
	const uint32_t *numbers;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	uint32_t index;
	vm_value label;
	size_t mark;
	int status;

	asked = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, asked->object.label.bytes, asked->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The formats are checked against the device's features, then copied as the layer reads them. */
	live = gpu_live_device(device);
	numbers = asked->view_formats.items;
	formats = NULL;
	if (live != NULL) {
		status = gpu_format_require(reading, live, asked->format, "GPUTextureDescriptor", "format");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	for (index = 0U; live != NULL && index < asked->view_formats.count; index++) {
		status = gpu_format_require(reading, live, numbers[index], "GPUTextureDescriptor", "viewFormats");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	if (live != NULL && asked->view_formats.count != 0U) {
		formats = gpu_reading_memory(reading, (size_t)asked->view_formats.count * sizeof(*formats));
		if (formats == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		for (index = 0U; index < asked->view_formats.count; index++)
			formats[index] = (enum webgpu_format)numbers[index];
	}

	/* What the page's object answers. */
	parent = gpu_body_of(device, GPU_OBJECT_DEVICE);
	memset(&own, 0, sizeof(own));
	own.shape.size = asked->size;
	own.shape.levels = asked->levels;
	own.shape.samples = asked->samples;
	own.shape.usage = asked->usage;
	own.shape.dimension = (enum webgpu_dimension)asked->dimension;
	own.shape.format = (enum webgpu_format)asked->format;
	own.bound_as = gpu_binding_dimension(parent, asked);

	/* The command, with the view formats and the label as its tails. */
	handle = NULL;
	if (live != NULL) {
		handle = webgpu_object_make(WEBGPU_KIND_TEXTURE);
		if (handle == NULL)
			webgpu_client_fail(live->record->client);
	}
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.device = (struct webgpu_device *)(void *)live->handle;
		command.texture = (struct webgpu_texture *)(void *)handle;
		command.descriptor.shape = own.shape;
		command.descriptor.shape.view_format_count = asked->view_formats.count;
		command.descriptor.bound_as = (enum webgpu_view_dimension)asked->bound_as;
		tails[0].bytes = formats;
		tails[0].size = (size_t)asked->view_formats.count * sizeof(*formats);
		tails[0].place = (uint32_t)offsetof(struct webgpu_command_texture, descriptor.shape.view_formats);
		webgpu_client_label_tail(&tails[1], asked->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_texture, descriptor.label));
		webgpu_client_put(live->record->client, WEBGPU_OP_TEXTURE, &command, sizeof(command), tails, 2U);
		gpu_queued(live->record);
	}

	/* The object, of the device. */
	status = gpu_texture_object(realm, device, handle, &own, label, &made, result);

	/* Reports the texture or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a view of a texture of the descriptor read. */
static int
gpu_view_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value texture,
	const struct gpu_view_request *request,
	vm_value *result)
{
	const struct gpu_body *body;
	struct webgpu_command_view command;
	struct webgpu_tail tail;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	vm_value device;
	vm_value label;
	size_t mark;
	int swizzled;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &texture);
	device = VM_VALUE_UNDEFINED;
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &device);
	vm_pin_local(realm->heap, &label);
	body = gpu_body_of(texture, GPU_OBJECT_TEXTURE);
	device = body->device;

	/* The content's checks: the format's feature and the swizzle. */
	live = gpu_live_device(device);
	if (live != NULL && request->format != WEBGPU_FORMAT_NONE) {
		status = gpu_format_require(reading, live, request->format, "GPUTextureViewDescriptor", "format");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	status = gpu_swizzle_check(reading, request, &swizzled);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = gpu_text_string(realm, request->object.label.bytes, request->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The command; a husk texture makes a husk view. */
	live = gpu_live_device(device);
	handle = NULL;
	if (live != NULL && body->record != NULL && body->handle != NULL) {
		handle = webgpu_object_make(WEBGPU_KIND_VIEW);
		if (handle == NULL)
			webgpu_client_fail(live->record->client);
	}
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.texture = (struct webgpu_texture *)(void *)body->handle;
		command.view = (struct webgpu_view *)(void *)handle;
		command.descriptor.shape.format = (enum webgpu_format)request->format;
		command.descriptor.shape.dimension = (enum webgpu_view_dimension)request->dimension;
		command.descriptor.shape.aspect = (enum webgpu_aspect)request->aspect;
		command.descriptor.shape.usage = request->usage;
		command.descriptor.shape.base_level = request->base_level;
		command.descriptor.shape.levels = request->levels;
		command.descriptor.shape.base_layer = request->base_layer;
		command.descriptor.shape.layers = request->layers;
		command.descriptor.swizzled = (uint8_t)swizzled;

		/* A count the page gave that is the layer's word for none is too large all the same. */
		if (request->levels_given && request->levels == WEBGPU_WHOLE)
			command.descriptor.shape.levels = WEBGPU_WHOLE - 1U;
		if (request->layers_given && request->layers == WEBGPU_WHOLE)
			command.descriptor.shape.layers = WEBGPU_WHOLE - 1U;
		webgpu_client_label_tail(&tail, request->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_view, descriptor.label));
		webgpu_client_put(live->record->client, WEBGPU_OP_VIEW, &command, sizeof(command), &tail, 1U);
		gpu_queued(live->record);
	}

	/* The object, of the texture's device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_VIEW, handle, label, &made, result);

	/* Reports the view or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* A format that needs a feature the device does not have is a TypeError. */
static int
gpu_format_require(
	struct gpu_reading *reading,
	const struct gpu_body *device,
	uint32_t format,
	const char *dictionary,
	const char *member)
{
	const struct gpu_device *own;
	int allowed;
	int status;

	/* The features the device was made with. */
	own = device->own;
	allowed = webgpu_format_allowed((enum webgpu_format)format, own->capabilities.features);
	if (allowed)
		return 0;

	/* The message names the member that holds the format. */
	reading->dictionary = dictionary;
	reading->member = member;
	status = gpu_reading_refuse(reading, "needs a feature the device does not have");
	reading->dictionary = NULL;
	reading->member = NULL;
	return status;
}

/*
 * Checks a swizzle: four of r, g, b, a, 0 and 1, or else a TypeError.
 * *swizzled tells whether it is other than "rgba".
 */
static int
gpu_swizzle_check(
	struct gpu_reading *reading,
	const struct gpu_view_request *request,
	int *swizzled)
{
	const void *letter;
	size_t index;
	int bad;
	int differs;
	int status;

	*swizzled = 0;
	if (!request->swizzle_given)
		return 0;

	/* Four letters of the set. */
	bad = request->swizzle.length != GPU_SWIZZLE_LENGTH;
	for (index = 0U; !bad && index < GPU_SWIZZLE_LENGTH; index++) {
		letter = memchr(GPU_SWIZZLE_LETTERS, request->swizzle.bytes[index], sizeof(GPU_SWIZZLE_LETTERS) - 1U);
		if (letter == NULL)
			bad = 1;
	}
	if (bad) {
		reading->dictionary = "GPUTextureViewDescriptor";
		reading->member = "swizzle";
		status = gpu_reading_refuse(reading, "is not four of r, g, b, a, 0 and 1");
		reading->dictionary = NULL;
		reading->member = NULL;
		return status;
	}

	/* The channels as they are is no swizzle. */
	differs = memcmp(request->swizzle.bytes, "rgba", GPU_SWIZZLE_LENGTH);
	*swizzled = differs != 0;

	/* Succeeded: the swizzle is one. */
	return 0;
}

/*
 * The dimension textureBindingViewDimension answers: none for a core device,
 * and for a compatibility device the page's or the one the shape gives.
 */
static enum webgpu_view_dimension
gpu_binding_dimension(
	const struct gpu_body *device,
	const struct gpu_texture_request *request)
{
	const struct gpu_device *own;

	/* A core device has no such restriction. */
	if (device == NULL || device->own == NULL)
		return WEBGPU_VIEW_DEFAULT;
	own = device->own;
	if ((own->capabilities.features & WEBGPU_FEATURE_CORE) != 0U)
		return WEBGPU_VIEW_DEFAULT;

	/* The page's choice, else what the texture's dimension gives. */
	if (request->bound_as != WEBGPU_VIEW_DEFAULT)
		return (enum webgpu_view_dimension)request->bound_as;
	if (request->dimension == WEBGPU_DIMENSION_1D)
		return WEBGPU_VIEW_1D;
	if (request->dimension == WEBGPU_DIMENSION_3D)
		return WEBGPU_VIEW_3D;
	if (request->size.layers != 1U)
		return WEBGPU_VIEW_2D_ARRAY;

	/* A single 2d image. */
	return WEBGPU_VIEW_2D;
}

/* The name of a value of an enumeration the reading gave. */
static const char *
gpu_name_of(
	const struct gpu_name *names,
	uint32_t value)
{
	size_t index;

	for (index = 0U; names[index].name != NULL; index++) {
		if (names[index].value == value)
			return names[index].name;
	}

	/* A value that no name has is not one a page gave. */
	return "";
}
