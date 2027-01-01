/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of WebGPU that a table of dictionaries cannot describe alone: a
 * size, an origin and a color, each either a sequence or a dictionary, and
 * the name of a texture format.  Each function is a custom row of a
 * dictionary or an argument of a native.
 *
 * An object with an iterator is a sequence, and any other object, undefined
 * and null are the dictionary.  The number of a sequence's elements is
 * checked once they are all converted, as WebIDL converts before the
 * content's own check.
 */

#include "bind/webgpu-internal.h"

#include "webgpu/texture.h"

#include "vm/gc.h"

#include <errno.h>
#include <string.h>

/* The members of GPUExtent3DDict, in the order they are read. */
static const struct gpu_member gpu_extent_members[] = {
	{ "depthOrArrayLayers", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, layers), 0, 1U, NULL, NULL, NULL, NULL },
	{ "height", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, height), 0, 1U, NULL, NULL, NULL, NULL },
	{ "width", GPU_MEMBER_U32, 1, 0, offsetof(struct webgpu_extent, width), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUExtent3DDict. */
static const struct gpu_dictionary gpu_extent_dictionary = { "GPUExtent3DDict", gpu_extent_members, sizeof(struct webgpu_extent), NULL };

/* The members of GPUOrigin3DDict. */
static const struct gpu_member gpu_origin_members[] = {
	{ "x", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, width), 0, 0U, NULL, NULL, NULL, NULL },
	{ "y", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, height), 0, 0U, NULL, NULL, NULL, NULL },
	{ "z", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, layers), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUOrigin3DDict. */
static const struct gpu_dictionary gpu_origin_dictionary = { "GPUOrigin3DDict", gpu_origin_members, sizeof(struct webgpu_extent), NULL };

/* The members of GPUOrigin2DDict. */
static const struct gpu_member gpu_origin2_members[] = {
	{ "x", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, width), 0, 0U, NULL, NULL, NULL, NULL },
	{ "y", GPU_MEMBER_U32, 0, 0, offsetof(struct webgpu_extent, height), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUOrigin2DDict. */
static const struct gpu_dictionary gpu_origin2_dictionary = { "GPUOrigin2DDict", gpu_origin2_members, sizeof(struct webgpu_extent), NULL };

/* The members of GPUColorDict, placed in the order r, g, b, a. */
static const struct gpu_member gpu_color_members[] = {
	{ "a", GPU_MEMBER_DOUBLE, 1, 0, 3U * sizeof(double), 0, 0U, NULL, NULL, NULL, NULL },
	{ "b", GPU_MEMBER_DOUBLE, 1, 0, 2U * sizeof(double), 0, 0U, NULL, NULL, NULL, NULL },
	{ "g", GPU_MEMBER_DOUBLE, 1, 0, sizeof(double), 0, 0U, NULL, NULL, NULL, NULL },
	{ "r", GPU_MEMBER_DOUBLE, 1, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUColorDict. */
static const struct gpu_dictionary gpu_color_dictionary = { "GPUColorDict", gpu_color_members, 4U * sizeof(double), NULL };

/* One element of a sequence of coordinates or of sizes. */
static const struct gpu_member gpu_coordinate_element = { NULL, GPU_MEMBER_U32, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };

/* One element of a sequence of color channels. */
static const struct gpu_member gpu_channel_element = { NULL, GPU_MEMBER_DOUBLE, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };

static int gpu_read_union(struct gpu_reading *reading, vm_value value, const struct gpu_member *element, const struct gpu_dictionary *dictionary, void *place, struct gpu_sequence *sequence, int *listed);

/*
 * Reads GPUExtent3D: one to three sizes, the missing ones 1, or a
 * dictionary with its width.  place is a struct webgpu_extent.
 */
int
gpu_read_extent(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct webgpu_extent *extent;
	struct gpu_sequence sequence;
	const uint32_t *sizes;
	int listed;
	int status;

	extent = place;
	status = gpu_read_union(reading, value, &gpu_coordinate_element, &gpu_extent_dictionary, place, &sequence, &listed);
	if (status != 0)
		return status;
	if (!listed)
		return 0;

	/* The sizes of a sequence, width first. */
	if (sequence.count < 1U || sequence.count > 3U) {
		status = gpu_reading_refuse(reading, "does not have 1 to 3 elements");
		return status;
	}
	sizes = sequence.items;
	extent->width = sizes[0];
	extent->height = 1U;
	extent->layers = 1U;
	if (sequence.count > 1U)
		extent->height = sizes[1];
	if (sequence.count > 2U)
		extent->layers = sizes[2];

	/* Succeeded: the extent is filled. */
	return 0;
}

/*
 * Reads GPUOrigin3D: up to three coordinates or a dictionary; what is left
 * out is 0.  place is a struct webgpu_extent of x, y and z.
 */
int
gpu_read_origin(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct webgpu_extent *origin;
	struct gpu_sequence sequence;
	const uint32_t *coordinates;
	int listed;
	int status;

	origin = place;
	status = gpu_read_union(reading, value, &gpu_coordinate_element, &gpu_origin_dictionary, place, &sequence, &listed);
	if (status != 0)
		return status;
	if (!listed)
		return 0;

	/* The coordinates of a sequence, x first. */
	if (sequence.count > 3U) {
		status = gpu_reading_refuse(reading, "has more than 3 elements");
		return status;
	}
	memset(origin, 0, sizeof(*origin));
	coordinates = sequence.items;
	if (sequence.count > 0U)
		origin->width = coordinates[0];
	if (sequence.count > 1U)
		origin->height = coordinates[1];
	if (sequence.count > 2U)
		origin->layers = coordinates[2];

	/* Succeeded: the origin is filled. */
	return 0;
}

/*
 * Reads GPUOrigin2D: up to two coordinates or a dictionary; what is left out
 * is 0.  place is a struct webgpu_extent, whose layers stay 0.
 */
int
gpu_read_origin2(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct webgpu_extent *origin;
	struct gpu_sequence sequence;
	const uint32_t *coordinates;
	int listed;
	int status;

	origin = place;
	status = gpu_read_union(reading, value, &gpu_coordinate_element, &gpu_origin2_dictionary, place, &sequence, &listed);
	if (status != 0)
		return status;
	if (!listed)
		return 0;

	/* The coordinates of a sequence, x first. */
	if (sequence.count > 2U) {
		status = gpu_reading_refuse(reading, "has more than 2 elements");
		return status;
	}
	memset(origin, 0, sizeof(*origin));
	coordinates = sequence.items;
	if (sequence.count > 0U)
		origin->width = coordinates[0];
	if (sequence.count > 1U)
		origin->height = coordinates[1];

	/* Succeeded: the origin is filled. */
	return 0;
}

/*
 * Reads GPUColor: a sequence of exactly four channels, or r, g, b and a.
 * place is a double[4].
 */
int
gpu_read_color(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct gpu_sequence sequence;
	int listed;
	int status;

	status = gpu_read_union(reading, value, &gpu_channel_element, &gpu_color_dictionary, place, &sequence, &listed);
	if (status != 0)
		return status;
	if (!listed)
		return 0;

	/* Exactly four channels. */
	if (sequence.count != 4U) {
		status = gpu_reading_refuse(reading, "does not have 4 elements");
		return status;
	}
	memcpy(place, sequence.items, 4U * sizeof(double));

	/* Succeeded: the color is filled. */
	return 0;
}

/*
 * Reads a GPUTextureFormat by the layer's names into a uint32_t.  A name the
 * layer does not know is of a feature no device here has, which is a
 * TypeError as an unknown one is.
 */
int
gpu_read_format(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct vm_string *string;
	struct wb_buffer bytes;
	enum webgpu_format format;
	uint32_t number;
	size_t mark;
	int status;

	/* The string, as UTF-8. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_argument(reading->realm->heap, &value);
	status = vm_to_string(reading->realm, value, &string);
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(string, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return vm_pin_return(reading->realm->heap, mark, status);
	}

	/* The format of the name. */
	format = webgpu_format_find((const char *)bytes.data, bytes.length);
	wb_buffer_release(&bytes);
	if (format == WEBGPU_FORMAT_NONE) {
		status = gpu_reading_refuse(reading, "is not a texture format this device has");
		return vm_pin_return(reading->realm->heap, mark, status);
	}
	number = (uint32_t)format;
	memcpy(place, &number, sizeof(number));

	/* Succeeded: the format. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/*
 * Reads (sequence<element> or dictionary): into *sequence with *listed set
 * for a value with an iterator, and into place by the dictionary otherwise.
 */
static int
gpu_read_union(
	struct gpu_reading *reading,
	vm_value value,
	const struct gpu_member *element,
	const struct gpu_dictionary *dictionary,
	void *place,
	struct gpu_sequence *sequence,
	int *listed)
{
	struct gpu_member row;
	struct vm_realm *realm;
	vm_value method;
	size_t mark;
	int is_object;
	int status;

	*listed = 0;

	/* A string or a number is neither a sequence nor a dictionary. */
	is_object = vm_value_is_object(value);
	if (!is_object && value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
		status = gpu_reading_refuse(reading, "is not an object");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	realm = reading->realm;
	mark = vm_pin_enter(realm->heap);
	method = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &method);

	/* An object with an iterator is a sequence, which the sequence's reader then reads. */
	if (is_object) {
		status = vm_get_method(realm, value, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (method != VM_VALUE_UNDEFINED)
			*listed = 1;
	}

	if (*listed) {
		memset(&row, 0, sizeof(row));
		row.name = reading->member;
		row.type = GPU_MEMBER_SEQUENCE;
		row.element = element;
		memset(sequence, 0, sizeof(*sequence));
		status = gpu_reading_value(reading, &row, value, sequence);
	} else {
		status = gpu_reading_dictionary(reading, dictionary, value, place);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: one of the two is read. */
	return vm_pin_return(realm->heap, mark, 0);
}
