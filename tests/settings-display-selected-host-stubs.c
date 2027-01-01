/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Two displays side by side for Settings' host renderer: the desktop's own
 * with its scales, its resolutions and its angles, and another beside it.
 * These take the place of the weak stand-ins of settings-host-stubs.c
 * (tests/settings-display-selected-host-test.sh).
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The two displays' size. */
#define STUB_WIDTH	1920U
#define STUB_HEIGHT	1200U

/* The desktop tells its displays. */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;

	/* What the page draws its cards by. */
	return KL_SYSTEM_HAS_DISPLAYS;
}

/* The displays, the anchor of the desktop first. */
size_t
kl_system_displays_get(
	const struct kl_system *system,
	struct kl_display *displays,
	size_t capacity)
{
	(void)system;

	/* Room for both is asked. */
	if (capacity < 2U)
		return 0U;

	/* The machine's own panel, which the desktop is on. */
	(void)snprintf(displays[0].key, sizeof(displays[0].key), "panel");
	(void)snprintf(displays[0].label, sizeof(displays[0].label), "Built-in");
	displays[0].width = STUB_WIDTH;
	displays[0].height = STUB_HEIGHT;
	displays[0].refresh_mhz = 60000U;
	displays[0].flags = KL_DISPLAY_INTERNAL | KL_DISPLAY_ANCHOR | KL_DISPLAY_SHOWN;

	/* Another at its right. */
	(void)snprintf(displays[1].key, sizeof(displays[1].key), "other");
	(void)snprintf(displays[1].label, sizeof(displays[1].label), "Other");
	displays[1].x = (int32_t)STUB_WIDTH;
	displays[1].width = STUB_WIDTH;
	displays[1].height = STUB_HEIGHT;
	displays[1].refresh_mhz = 60000U;
	displays[1].flags = KL_DISPLAY_SHOWN;

	/* Both. */
	return 2U;
}

/* The displays side by side. */
unsigned
kl_system_displays_mode(
	const struct kl_system *system)
{
	(void)system;

	/* The extended desktop. */
	return KL_DISPLAYS_EXTENDED;
}

/* The scales of a display: 125 % now, which is the recommended one too. */
int
kl_system_displays_scale(
	const struct kl_system *system,
	const char *key,
	struct kl_display_scale *scale)
{
	(void)system;
	(void)key;

	/* 100, 125 and 150 %. */
	scale->offered[0] = KL_SCALE_BASE;
	scale->offered[1] = KL_SCALE_BASE * 5U / 4U;
	scale->offered[2] = KL_SCALE_BASE * 3U / 2U;
	scale->offered_count = 3U;
	scale->current = scale->offered[1];
	scale->chosen = scale->offered[1];
	scale->recommended = scale->offered[1];
	scale->width = STUB_WIDTH * 4U / 5U;
	scale->height = STUB_HEIGHT * 4U / 5U;
	return 0;
}

/* The modes of a display: the one shown now and a smaller one. */
size_t
kl_system_displays_modes(
	const struct kl_system *system,
	const char *key,
	struct kl_display_mode *modes,
	size_t capacity)
{
	(void)system;
	(void)key;

	/* Room for both is asked. */
	if (capacity < 2U)
		return 0U;

	/* The display's own, shown now. */
	modes[0].width = STUB_WIDTH;
	modes[0].height = STUB_HEIGHT;
	modes[0].refresh_mhz = 60000U;
	modes[0].flags = KL_DISPLAY_MODE_NATIVE | KL_DISPLAY_MODE_CURRENT;

	/* A smaller one. */
	modes[1].width = 1280U;
	modes[1].height = 800U;
	modes[1].refresh_mhz = 60000U;
	modes[1].flags = 0U;
	return 2U;
}

/* No trial of a resolution is under way, and one can be chosen. */
int
kl_system_displays_resolution(
	const struct kl_system *system,
	const char *key,
	unsigned *state,
	uint32_t *remaining_ms,
	unsigned *why)
{
	(void)system;
	(void)key;

	/* At rest. */
	*state = KL_DISPLAY_RESOLUTION_NONE;
	*remaining_ms = 0U;
	*why = 0U;
	return 0;
}

/* A display is not turned. */
int
kl_system_displays_rotation(
	const struct kl_system *system,
	const char *key,
	unsigned *rotation)
{
	(void)system;
	(void)key;

	/* As its panel is. */
	*rotation = KL_DISPLAY_ROTATE_0;
	return 0;
}

/* A display may be turned to every angle. */
int
kl_system_displays_rotations(
	const struct kl_system *system,
	const char *key,
	unsigned *mask,
	unsigned *why)
{
	(void)system;
	(void)key;

	/* All four. */
	*mask = KL_DISPLAY_ROTATION_0 | KL_DISPLAY_ROTATION_90 | KL_DISPLAY_ROTATION_180 | KL_DISPLAY_ROTATION_270;
	*why = 0U;
	return 0;
}
