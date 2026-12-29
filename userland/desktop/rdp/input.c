/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The evdev-to-PS/2 Set 1 scancode translation for the Remote Desktop
 * client's keyboard.
 */

#include "rdp-client.h"

#include "userland/desktop/librdp/rdp.h"

#include <stddef.h>

/*
 * Maps an evdev keycode to a PS/2 Set 1 scancode and RDP Fast-Path flags.
 */
int
rdp_evdev_to_scancode(
	uint32_t evdev_code,
	uint16_t *scancode,
	uint16_t *flags)
{
	static const struct {
		uint32_t evdev;
		uint16_t scan;
		uint16_t ext;
	} key_map[] = {
		/* The Japanese keyboard's own keys; 85 must not pass as its own number. */
		{ 85U, 0x29U, 0U },	/* Zenkaku/Hankaku */
		{ 89U, 0x73U, 0U },	/* Ro */
		{ 92U, 0x79U, 0U },	/* Henkan */
		{ 93U, 0x70U, 0U },	/* Katakana/Hiragana */
		{ 94U, 0x7BU, 0U },	/* Muhenkan */
		{ 124U, 0x7DU, 0U },	/* Yen */
		{ 96U, 0x1CU, RDP_KBD_FLAG_EXTENDED },
		{ 97U, 0x1DU, RDP_KBD_FLAG_EXTENDED },
		{ 98U, 0x35U, RDP_KBD_FLAG_EXTENDED },
		{ 100U, 0x38U, RDP_KBD_FLAG_EXTENDED },
		{ 102U, 0x47U, RDP_KBD_FLAG_EXTENDED },
		{ 103U, 0x48U, RDP_KBD_FLAG_EXTENDED },
		{ 104U, 0x49U, RDP_KBD_FLAG_EXTENDED },
		{ 105U, 0x4BU, RDP_KBD_FLAG_EXTENDED },
		{ 106U, 0x4DU, RDP_KBD_FLAG_EXTENDED },
		{ 107U, 0x4FU, RDP_KBD_FLAG_EXTENDED },
		{ 108U, 0x50U, RDP_KBD_FLAG_EXTENDED },
		{ 109U, 0x51U, RDP_KBD_FLAG_EXTENDED },
		{ 110U, 0x52U, RDP_KBD_FLAG_EXTENDED },
		{ 111U, 0x53U, RDP_KBD_FLAG_EXTENDED },
		{ 125U, 0x5BU, RDP_KBD_FLAG_EXTENDED },
		{ 126U, 0x5CU, RDP_KBD_FLAG_EXTENDED },
		{ 127U, 0x5DU, RDP_KBD_FLAG_EXTENDED }
	};
	size_t i;
	*flags = 0U;

	/* Searches the keys whose scancode is not their evdev number. */
	for (i = 0U; i < sizeof(key_map) / sizeof(key_map[0]); i++) {
		if (key_map[i].evdev == evdev_code) {
			*scancode = key_map[i].scan;
			*flags = key_map[i].ext;
			return 1;
		}
	}

	/* The main block's scancodes are the evdev numbers. */
	if (evdev_code >= 1U && evdev_code <= 88U) {
		*scancode = (uint16_t)evdev_code;
		return 1;
	}

	/* Unmapped evdev keycode. */
	return 0;
}
