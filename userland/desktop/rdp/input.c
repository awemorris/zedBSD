/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop client's keyboard: the evdev-to-PS/2 Set 1 scancode
 * translation, and what is sent in place of the keys the desktop keeps for
 * itself (the Windows key, Alt+Tab, Alt+Space and Ctrl+Alt+Del on the other
 * computer).
 */

#include "rdp-client.h"

#include "userland/desktop/librdp/rdp.h"

#include <stddef.h>
#include <string.h>

/*
 * Maps an evdev keycode to a PS/2 Set 1 scancode and RDP Fast-Path flags.
 */
int
rdp_evdev_to_scancode(
	uint32_t evdev_code,
	uint16_t *scancode,
	uint16_t *flags)
{
	/* The keys whose scancode is not their evdev number: the key, the scancode and its flag. */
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

	/* Only an extended key carries a flag. */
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

/*
 * Gives the key events sent in place of a key pressed with the left Alt,
 * one of the keys the desktop keeps for itself.
 *
 * The events go to the server in order, while the keys the user holds stay
 * held there (except where the steps release them).  Returns how many events
 * steps holds, or 0 when the key is sent as it is.
 */
unsigned
rdp_key_substitute(
	uint32_t evdev_code,
	int ctrl,
	int alt,
	int shift,
	struct rdp_key_step steps[RDP_KEY_STEPS_MAX])
{
	/* The keys replaced, what must be held with each, and the events sent in its place. */
	static const struct {
		uint32_t evdev;
		int with_ctrl;		/* 1 when Ctrl must be held, 0 when it must not. */
		int without_shift;	/* 1 when Shift must not be held. */
		unsigned count;
		struct rdp_key_step steps[RDP_KEY_STEPS_MAX];
	} replaced[] = {
		/* Alt+Home: the Windows key; a Ctrl in between keeps the lone Alt from opening a window's menu. */
		{ 102U, 0, 1, 5U,
			{ { 0x1DU, 0U }, { 0x38U, RDP_KBD_FLAG_RELEASE }, { 0x1DU, RDP_KBD_FLAG_RELEASE },
			  { 0x5BU, RDP_KBD_FLAG_EXTENDED }, { 0x5BU, RDP_KBD_FLAG_EXTENDED | RDP_KBD_FLAG_RELEASE } } },
		/* Alt+PageUp: Alt+Tab. */
		{ 104U, 0, 0, 2U,
			{ { 0x0FU, 0U }, { 0x0FU, RDP_KBD_FLAG_RELEASE } } },
		/* Alt+PageDown: Alt+Shift+Tab. */
		{ 109U, 0, 0, 4U,
			{ { 0x2AU, 0U }, { 0x0FU, 0U }, { 0x0FU, RDP_KBD_FLAG_RELEASE }, { 0x2AU, RDP_KBD_FLAG_RELEASE } } },
		/* Alt+Delete: Alt+Space, the window's menu. */
		{ 111U, 0, 0, 2U,
			{ { 0x39U, 0U }, { 0x39U, RDP_KBD_FLAG_RELEASE } } },
		/* Ctrl+Alt+End: Ctrl+Alt+Del. */
		{ 107U, 1, 0, 2U,
			{ { 0x53U, RDP_KBD_FLAG_EXTENDED }, { 0x53U, RDP_KBD_FLAG_EXTENDED | RDP_KBD_FLAG_RELEASE } } }
	};
	size_t i;

	/* Every replaced key is one held with the left Alt. */
	if (!alt)
		return 0U;

	/* Searches the key among the replaced ones, then checks the other keys held. */
	for (i = 0U; i < sizeof(replaced) / sizeof(replaced[0]); i++) {
		if (replaced[i].evdev != evdev_code)
			continue;

		/* Ctrl must be as the key asks. */
		if (replaced[i].with_ctrl && !ctrl)
			return 0U;

		/* A key that asks for no Ctrl is sent as it is with Ctrl. */
		if (!replaced[i].with_ctrl && ctrl)
			return 0U;

		/* Shift keeps Alt+Shift+Home as it is. */
		if (replaced[i].without_shift && shift)
			return 0U;

		/* Succeeded: the steps stand for the key. */
		memcpy(steps, replaced[i].steps, replaced[i].count * sizeof(steps[0]));
		return replaced[i].count;
	}

	/* The key is not one of them. */
	return 0U;
}
