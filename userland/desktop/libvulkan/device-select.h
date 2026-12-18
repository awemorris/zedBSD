/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rule that narrows the devices an instance lists to the ones a
 * name asks for (the environment variable ZEDBSD_VULKAN_DEVICE).  Nothing
 * here touches Vulkan, so a host test can run it.
 */

#ifndef VULKAN_DEVICE_SELECT_H
#define VULKAN_DEVICE_SELECT_H

#include <stdint.h>

/* The environment variable whose value narrows the devices an instance lists. */
#define VULKAN_DEVICE_SELECT_ENV	"ZEDBSD_VULKAN_DEVICE"

/* Tells whether a device name contains a wanted text, ignoring the case of ASCII letters (0 for an empty or absent wish). */
int vulkan_device_name_matches(const char *device_name, const char *wanted);

/*
 * Marks which of count devices stay in an instance: keep[i] is 1 for each
 * device whose name contains the wanted text.  When none does, every device
 * stays and *fallback is set to 1 (an instance must not lose all its
 * devices to a wish that names none).  Returns how many stay.
 */
uint32_t vulkan_device_select(const char *const *names, uint32_t count, const char *wanted, uint8_t *keep, int *fallback);

#endif
