/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules for reading a drawn picture in place (see
 * host-read-rules.h).
 */

#include "host-read-rules.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The flags a type must have for the processor to read and write an image in it in place. */
#define HOST_READ_NEEDED	(KWL_MEMORY_DEVICE_LOCAL | KWL_MEMORY_HOST_VISIBLE | KWL_MEMORY_HOST_COHERENT)

/*
 * Picks the memory type an image the processor reads or writes in place
 * lives in.
 */
int
kwl_host_read_type_pick(
	const uint32_t *type_flags,
	uint32_t count,
	uint32_t heap_count,
	uint32_t type_bits,
	uint32_t *index)
{
	uint32_t type;

	/* Refuses arguments that cannot be looked at. */
	if (type_flags == NULL || index == NULL)
		return EINVAL;
	if (count == 0U || count > KWL_MEMORY_TYPES_MAX)
		return EINVAL;
	if (heap_count == 0U || heap_count > KWL_MEMORY_HEAPS_MAX)
		return EINVAL;

	/* Looks for the lowest type the image accepts and the processor can use in place. */
	for (type = 0U;
	     type < count;
	     type++) {
		/* The image does not accept this type. */
		if ((type_bits & (1U << type)) == 0U)
			continue;

		/* The processor must see the memory, and the GPU's writes must reach it without a flush. */
		if ((type_flags[type] & HOST_READ_NEEDED) != HOST_READ_NEEDED)
			continue;

		/* A cached type is read at memory speed. */
		if ((type_flags[type] & KWL_MEMORY_HOST_CACHED) != 0U) {
			*index = type;
			return 0;
		}

		/* An uncached type is acceptable only where the device has one heap, which is the host's own memory. */
		if (heap_count == 1U) {
			*index = type;
			return 0;
		}
	}

	/* No type qualifies. */
	return ENOTSUP;
}

/*
 * Decides the readback mode.
 */
unsigned
kwl_readback_mode_pick(
	int bridge,
	const char *env,
	int picked,
	int linear_ok,
	const char **reason,
	int *bad_env)
{
	int env_copy;

	/* Reads the variable: unset, empty and "auto" mean auto, "copy" forces the copy, anything else is reported and counts as auto. */
	env_copy = 0;
	*bad_env = 0;
	if (env == NULL || env[0] == '\0') {
		/* Auto. */
	} else if (strcmp(env, "auto") == 0) {
		/* Auto. */
	} else if (strcmp(env, "copy") == 0) {
		env_copy = 1;
	} else {
		*bad_env = 1;
	}

	/* Only the bridge's form reads in place. */
	if (!bridge) {
		*reason = "not-bridge";
		return KWL_READBACK_COPY;
	}

	/* The variable asks for the copy. */
	if (env_copy) {
		*reason = "env";
		return KWL_READBACK_COPY;
	}

	/* No memory type lets the processor read the image in place. */
	if (!picked) {
		*reason = "no-type";
		return KWL_READBACK_COPY;
	}

	/* The device cannot make the linear image that is asked for. */
	if (!linear_ok) {
		*reason = "no-linear";
		return KWL_READBACK_COPY;
	}

	/* The picture is read in place. */
	*reason = "chosen";
	return KWL_READBACK_MAP;
}

/*
 * Copies the rows of a mapped image into packed rows.
 */
int
kwl_rows_pack(
	uint8_t *dst,
	const uint8_t *src,
	uint32_t width,
	uint32_t height,
	size_t pitch)
{
	size_t row_bytes;
	size_t row;

	/* Refuses a missing buffer. */
	if (dst == NULL || src == NULL)
		return EINVAL;

	/* An empty picture has nothing to copy. */
	if (width == 0U || height == 0U)
		return 0;

	/* Refuses rows that overlap. */
	row_bytes = (size_t)width * 4U;
	if (pitch < row_bytes)
		return EINVAL;

	/* Copies one row at a time, dropping the padding after each. */
	for (row = 0U;
	     row < (size_t)height;
	     row++)
		memcpy(dst + row * row_bytes, src + row * pitch, row_bytes);

	/* The rows are packed. */
	return 0;
}
