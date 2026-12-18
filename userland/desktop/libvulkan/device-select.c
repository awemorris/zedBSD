/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rule that narrows the devices an instance lists to the ones a
 * name asks for.
 */

#include <string.h>

#include "device-select.h"

static unsigned char select_lower(unsigned char letter);

/*
 * Tells whether a device name contains a wanted text, ignoring the case of
 * ASCII letters.
 */
int
vulkan_device_name_matches(
	const char *device_name,
	const char *wanted)
{
	size_t name_length;
	size_t wanted_length;
	size_t start;
	size_t at;
	int same;

	/* An absent name or an empty wish names no device. */
	if (device_name == NULL)
		return 0;
	if (wanted == NULL)
		return 0;
	if (wanted[0] == '\0')
		return 0;

	/* A wish longer than the name cannot be inside it. */
	name_length = strlen(device_name);
	wanted_length = strlen(wanted);
	if (wanted_length > name_length)
		return 0;

	/* Tries every position of the name as the start of the wish. */
	for (start = 0U; start + wanted_length <= name_length; start++) {
		same = 1;
		for (at = 0U; at < wanted_length; at++) {
			if (select_lower((unsigned char)device_name[start + at]) != select_lower((unsigned char)wanted[at])) {
				same = 0;
				break;
			}
		}

		/* The whole wish sits at this position. */
		if (same)
			return 1;
	}

	/* No position holds it. */
	return 0;
}

/*
 * Marks the devices whose names contain the wanted text, or all of them
 * when none does.
 */
uint32_t
vulkan_device_select(
	const char *const *names,
	uint32_t count,
	const char *wanted,
	uint8_t *keep,
	int *fallback)
{
	uint32_t index;
	uint32_t kept;

	/* Marks each device that the text names. */
	kept = 0U;
	for (index = 0U; index < count; index++) {
		keep[index] = 0U;
		if (vulkan_device_name_matches(names[index], wanted)) {
			keep[index] = 1U;
			kept++;
		}
	}

	/* A text that names no device leaves the list whole. */
	*fallback = 0;
	if (kept == 0U) {
		for (index = 0U; index < count; index++)
			keep[index] = 1U;
		kept = count;
		*fallback = 1;
	}

	/* How many stay. */
	return kept;
}

/* Folds an ASCII capital letter to its small letter and leaves every other byte as it is. */
static unsigned char
select_lower(
	unsigned char letter)
{
	/* Only A to Z move. */
	if (letter >= 'A' && letter <= 'Z')
		return (unsigned char)(letter - 'A' + 'a');
	return letter;
}
